/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * GC9A01 round 240x240 IPS display driver for ESP32-C3 (ESP32-2424S012 board)
 *
 * Pin connections (ESP32-2424S012):
 *   MOSI = GPIO7    SCLK = GPIO6
 *   CS   = GPIO10   DC   = GPIO2
 *   BL   = GPIO3    (backlight, managed separately)
 *
 * Communication: SPI Mode 0 (CPOL=0, CPHA=0), bit-banged
 * Display: 240x240 round IPS, RGB565 (16-bit) pixel format
 */

#include <pbl/drivers/display.h>
#include <pbl/drivers/panel/gc9a01_esp32c3.h>
#include <pbl/drivers/display/gc9a01_esp32c3.h>
#include "kernel/fault_handling.h"
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>



/* ── SYSTIMER unit0 — 16 MHz free-running, XTAL-derived ──────────── */
/* ROM leaves unit0 counting before our entry point; safe to read at any time. */
#define SYSTIMER_UNIT0_OP  (*(volatile uint32_t *)0x60023004)
#define SYSTIMER_UNIT0_LO  (*(volatile uint32_t *)0x60023044)

/* Snapshot unit0 and return the 32-bit low word. */
static inline uint32_t prv_systimer_lo(void) {
  SYSTIMER_UNIT0_OP = (1u << 30);
  for (int _i = 0; _i < 1000 && !(SYSTIMER_UNIT0_OP & (1u << 29)); _i++) {}
  return SYSTIMER_UNIT0_LO;
}

/* ── GPIO registers ───────────────────────────────────────────────── */
#define GPIO_OUT_W1TS   (*(volatile uint32_t *)0x60004008)
#define GPIO_OUT_W1TC   (*(volatile uint32_t *)0x6000400C)
#define GPIO_ENABLE_W1TS (*(volatile uint32_t *)0x60004024)
/* GPIO_FUNCn_OUT_SEL_CFG: value 0x80 = simple GPIO output */
#define GPIO_FUNC_SEL(n) (*(volatile uint32_t *)(0x60004554 + (n)*4))

/* ── Pin assignments (ESP32-2424S012) ─────────────────────────────── */
#define PIN_MOSI  7
#define PIN_SCLK  6
#define PIN_CS    10
#define PIN_DC    2
/* NOTE: RST is tied to 3.3V on ESP32-2424S012 — no RST pin! */

#define SET(pin)   (GPIO_OUT_W1TS = (1u << (pin)))
#define CLR(pin)   (GPIO_OUT_W1TC = (1u << (pin)))

/* ── GC9A01 command codes ─────────────────────────────────────────── */
#define GC9A01_SWRESET  0x01
#define GC9A01_SLPOUT   0x11
#define GC9A01_INVON    0x21
#define GC9A01_DISPON   0x29
#define GC9A01_CASET    0x2A
#define GC9A01_RASET    0x2B
#define GC9A01_RAMWR    0x2C
#define GC9A01_COLMOD   0x3A  /* pixel format: 0x55 = RGB565 */
#define GC9A01_MADCTL   0x36

/* ── Bit-bang SPI (optimized — 2 GPIO writes per bit) ────────────── */

#define MOSI_BIT (1u << PIN_MOSI)
#define SCLK_BIT (1u << PIN_SCLK)

/* W1TS/W1TC version for commands (safe — doesn't touch other pins) */
#define SPI_BIT_SAFE(d, n) do { \
    if ((d) & (1u << (n))) GPIO_OUT_W1TS = MOSI_BIT; \
    else                   GPIO_OUT_W1TC = MOSI_BIT; \
    GPIO_OUT_W1TS = SCLK_BIT; \
    GPIO_OUT_W1TC = SCLK_BIT; \
  } while (0)

static inline __attribute__((always_inline)) void prv_spi_write_byte(uint8_t d) {
  SPI_BIT_SAFE(d, 7); SPI_BIT_SAFE(d, 6); SPI_BIT_SAFE(d, 5); SPI_BIT_SAFE(d, 4);
  SPI_BIT_SAFE(d, 3); SPI_BIT_SAFE(d, 2); SPI_BIT_SAFE(d, 1); SPI_BIT_SAFE(d, 0);
}

/* GPIO_OUT direct version for pixel data (2 writes/bit — 33% faster).
 * Only safe when DC/CS are stable (during bulk pixel transfer). */
#define GPIO_OUT_REG (*(volatile uint32_t *)0x60004004)

/* Write 1: SCLK low + set MOSI (data setup time).
 * Write 2: SCLK high (display samples MOSI on rising edge). */
#define SPI_BIT_FAST(base, d, n) do { \
    GPIO_OUT_REG = (base) | ((d) & (1u << (n)) ? MOSI_BIT : 0); \
    GPIO_OUT_REG = (base) | ((d) & (1u << (n)) ? MOSI_BIT : 0) | SCLK_BIT; \
  } while (0)

/* ── Hardware SPI (SPI2 / FSPI) ──────────────────────────────────
 *
 * The panel sits on GPIO6/7/10, which are this chip's IO_MUX pins for
 * FSPICLK / FSPID / FSPICS0, so SPI2 can drive it directly with no GPIO-matrix
 * hop. Bit-banging the same pins cost two register writes per bit -- 1.84M
 * writes and 134 ms for a 240x240 frame, which is a 7 fps ceiling with the CPU
 * pinned. At 40 MHz the same frame is ~23 ms of shifting.
 *
 * CS and DC stay plain GPIO: the panel needs DC toggled between command and
 * data, and holding CS across a whole frame is cheaper than per-transaction
 * hardware CS.
 *
 * Set GC9A01_USE_HW_SPI to 0 to fall back to the bit-bang path. */
#ifndef GC9A01_USE_HW_SPI
#define GC9A01_USE_HW_SPI 1
#endif

#if GC9A01_USE_HW_SPI

#define SPI2_REG(off)   (*(volatile uint32_t *)(0x60024000 + (off)))
#define SPI2_CMD        SPI2_REG(0x00)
#define SPI2_CLOCK      SPI2_REG(0x0C)
#define SPI2_USER       SPI2_REG(0x10)
#define SPI2_USER1      SPI2_REG(0x14)
#define SPI2_USER2      SPI2_REG(0x18)
#define SPI2_MS_DLEN    SPI2_REG(0x1C)
#define SPI2_MISC       SPI2_REG(0x20)
#define SPI2_DMA_CONF   SPI2_REG(0x30)
#define SPI2_W(i)       SPI2_REG(0x98 + (i) * 4)
#define SPI2_CLK_GATE   SPI2_REG(0xE8)

#define SPI_CMD_UPDATE      (1u << 23)
#define SPI_CMD_USR         (1u << 24)
#define SPI_USER_USR_MOSI   (1u << 27)
#define SPI_MISC_CS_DIS_ALL (0x3Fu)      /* CS0..CS5 off: CS is ours */
#define SPI_DMA_CONF_BUF_AFIFO_RST (1u << 30)
#define SPI_CLOCK_EQU_SYS   (1u << 31)   /* no divider: spi_clk = module clk */
/* Divide PLL_CLK_80M by two -> 40 MHz: clkcnt_N = 1, clkcnt_H = 0, clkcnt_L = 1,
 * pre = 0. Divide by eight (10 MHz) if the panel ever shows torn or dropped
 * pixels; even that is not far off what bit-banging managed. */
#define SPI2_CLOCK_DIV2     ((1u << 0) | (1u << 12))
#define SPI2_CLOCK_DIV8     ((7u << 0) | (3u << 6) | (7u << 12))
#define SPI_CLK_GATE_EN     (1u << 0)
#define SPI_CLK_GATE_ACTIVE (1u << 1)
#define SPI_CLK_GATE_PLL80M (1u << 2)    /* clear = XTAL */

#define SYSTEM_PERIP_CLK_EN0 (*(volatile uint32_t *)0x600C0010)
#define SYSTEM_PERIP_RST_EN0 (*(volatile uint32_t *)0x600C0018)
#define SYSTEM_SPI2_CLK_EN   (1u << 6)

/* A 64-byte transaction at 40 MHz takes ~13us, which is a couple of thousand cycles; this bound is
 * a backstop, and it is deliberately tight. The peripheral can be ungated under us mid-frame (see
 * prv_spi2_ensure_clocked), and at 100000 iterations the ~1900 chunks of a frame would spin for
 * seconds with the render pump behind them -- a watch that looks wedged rather than slow. */
#define SPI2_SPIN_LIMIT 5000

#define SPI2_CHUNK_BYTES 64  /* size of the CPU-controlled buffer W0..W15 */

/* GPIO matrix output signal indices, and the bit that takes the pad's output
 * enable from GPIO_ENABLE_REG instead of the peripheral. */
#define GPIO_SIG_FSPICLK    63u
#define GPIO_SIG_FSPID      65u
#define GPIO_FUNC_OEN_SEL   (1u << 9)

//! Set when a transfer failed to complete, so the frame can be abandoned and the peripheral
//! reconfigured before the next one rather than spinning through every remaining chunk.
static bool s_spi2_failed;

static void prv_spi2_sync(void) {
  SPI2_CMD = SPI_CMD_UPDATE;
  for (int i = 0; i < SPI2_SPIN_LIMIT; i++) {
    if ((SPI2_CMD & SPI_CMD_UPDATE) == 0) {
      return;
    }
  }
  s_spi2_failed = true;
}

//! Send up to SPI2_CHUNK_BYTES through the CPU-controlled buffer. Bytes go out in buffer order,
//! MSB first within each byte, which is what the panel expects.
static void prv_spi2_write(const uint8_t *data, uint32_t len) {
  if (len == 0) {
    return;
  }
  const uint32_t words = (len + 3) / 4;
  for (uint32_t i = 0; i < words; i++) {
    const uint32_t off = i * 4;
    const uint32_t remaining = len - off;
    uint32_t w;
    if (remaining >= 4) {
      w = (uint32_t)data[off] | ((uint32_t)data[off + 1] << 8) |
          ((uint32_t)data[off + 2] << 16) | ((uint32_t)data[off + 3] << 24);
    } else {
      w = 0;
      for (uint32_t b = 0; b < remaining; b++) {
        w |= (uint32_t)data[off + b] << (b * 8);
      }
    }
    SPI2_W(i) = w;
  }
  SPI2_MS_DLEN = (len * 8) - 1;
  prv_spi2_sync();
  SPI2_CMD = SPI_CMD_USR;
  for (int i = 0; i < SPI2_SPIN_LIMIT; i++) {
    if ((SPI2_CMD & SPI_CMD_USR) == 0) {
      return;
    }
  }
  s_spi2_failed = true;
}

//! Register setup, split out so it can be re-applied: see prv_spi2_ensure_clocked().
static void prv_spi2_configure(void) {

  /* MST_CLK_SEL picks PLL_CLK_80M. Leaving it clear (XTAL) left the module with
   * no clock at all: the APB-domain registers still read back fine, but CMD.USR
   * lives in the module clock domain and never latched, so every transfer
   * "completed" instantly having shifted nothing. */
  SPI2_CLK_GATE = SPI_CLK_GATE_EN | SPI_CLK_GATE_ACTIVE | SPI_CLK_GATE_PLL80M;
  SPI2_CLOCK = SPI2_CLOCK_DIV2;

  /* Master, half duplex, write-only, SPI mode 0 (CPOL=0/CPHA=0 are the
   * reset defaults for CK_OUT_EDGE and MISC.CK_IDLE_EDGE). */
  SPI2_USER = SPI_USER_USR_MOSI;
  SPI2_USER1 = 0;
  SPI2_USER2 = 0;
  SPI2_MISC = SPI_MISC_CS_DIS_ALL;
  SPI2_DMA_CONF = SPI_DMA_CONF_BUF_AFIFO_RST;  /* pulse the CPU-buffer TX AFIFO */
  SPI2_DMA_CONF = 0;
  prv_spi2_sync();
}

//! One of the prebuilt Espressif blobs pulled in by the BLE bring-up clears peripheral clock-enable
//! bits behind us -- the LEDC backlight driver hits the same thing and re-asserts its own. While
//! SPI2 is ungated its registers read as zero and every write is dropped, so the panel goes dark
//! with no error anywhere. Re-assert the gate and the configuration rather than trusting them.
static void prv_spi2_ensure_clocked(void) {
  if (((SYSTEM_PERIP_CLK_EN0 & SYSTEM_SPI2_CLK_EN) == 0u) || s_spi2_failed) {
    SYSTEM_PERIP_CLK_EN0 |= SYSTEM_SPI2_CLK_EN;
    prv_spi2_configure();
    s_spi2_failed = false;
  }
}

static void prv_spi2_init(void) {
  SYSTEM_PERIP_CLK_EN0 |= SYSTEM_SPI2_CLK_EN;
  SYSTEM_PERIP_RST_EN0 |= SYSTEM_SPI2_CLK_EN;
  SYSTEM_PERIP_RST_EN0 &= ~SYSTEM_SPI2_CLK_EN;
  prv_spi2_configure();
}

#endif  /* GC9A01_USE_HW_SPI */

static inline __attribute__((always_inline)) void prv_spi_write_pixel(uint16_t px) {
  uint32_t base = GPIO_OUT_REG & ~(MOSI_BIT | SCLK_BIT);
  SPI_BIT_FAST(base, px, 15); SPI_BIT_FAST(base, px, 14); SPI_BIT_FAST(base, px, 13); SPI_BIT_FAST(base, px, 12);
  SPI_BIT_FAST(base, px, 11); SPI_BIT_FAST(base, px, 10); SPI_BIT_FAST(base, px, 9);  SPI_BIT_FAST(base, px, 8);
  SPI_BIT_FAST(base, px, 7);  SPI_BIT_FAST(base, px, 6);  SPI_BIT_FAST(base, px, 5);  SPI_BIT_FAST(base, px, 4);
  SPI_BIT_FAST(base, px, 3);  SPI_BIT_FAST(base, px, 2);  SPI_BIT_FAST(base, px, 1);  SPI_BIT_FAST(base, px, 0);
}

#if GC9A01_USE_HW_SPI
#define prv_write_byte(b) do { const uint8_t _b = (b); prv_spi2_write(&_b, 1); } while (0)
#else
#define prv_write_byte(b) prv_spi_write_byte(b)
#endif

static void prv_send_cmd(uint8_t cmd) {
  CLR(PIN_DC);
  CLR(PIN_CS);
  prv_write_byte(cmd);
  SET(PIN_CS);
}

static void prv_send_data(uint8_t data) {
  SET(PIN_DC);
  CLR(PIN_CS);
  prv_write_byte(data);
  SET(PIN_CS);
}

static void prv_delay(int ms) {
  /* SYSTIMER unit0 runs at 16 MHz (XTAL-derived, independent of CPU clock).
   * 16,000 ticks = 1 ms. Safe to call before esp32c3_tick_start() — unit0
   * is already counting from ROM before our entry point. */
  uint32_t start = prv_systimer_lo();
  uint32_t target = (uint32_t)ms * 16000u;
  while ((prv_systimer_lo() - start) < target) {}
}

/* ── GC9A01 initialization sequence ──────────────────────────────── */

static void prv_gc9a01_init(void) {
  /* IO_MUX fix: GPIO6, GPIO7, GPIO10 default MCU_SEL=0 = SPI flash function.
   * Must set MCU_SEL=1 to enable GPIO matrix function for these pins.
   * GPIO2 and GPIO3 default MCU_SEL=0 which IS already GPIO, so skip them.
   * IO_MUX base 0x60009000, GPIOx at +0x04 + x*4, MCU_SEL bits [14:12]. */
#define IO_MUX_REG(n) (*(volatile uint32_t *)(0x60009004 + (n)*4))
  IO_MUX_REG(PIN_MOSI) = (IO_MUX_REG(PIN_MOSI) & ~(7u << 12)) | (1u << 12);
  IO_MUX_REG(PIN_SCLK) = (IO_MUX_REG(PIN_SCLK) & ~(7u << 12)) | (1u << 12);
  IO_MUX_REG(PIN_CS)   = (IO_MUX_REG(PIN_CS)   & ~(7u << 12)) | (1u << 12);
  /* GPIO2 (DC) and GPIO3 (BL) are already in GPIO mode (MCU_SEL=0=GPIO) */

  /* Route GPIO matrix signal 128 (GPIO_OUT) to each SPI pin */
#if GC9A01_USE_HW_SPI
  /* SCLK and MOSI carry SPI2's clock and data instead. Routed through the GPIO
   * matrix rather than the pads' own IO_MUX SPI function: the pad setup is then
   * identical to the bit-bang path that is known to drive this panel, and only
   * the signal feeding it changes. OEN_SEL forces the output on from
   * GPIO_ENABLE rather than trusting the peripheral's output-enable. */
  GPIO_FUNC_SEL(PIN_SCLK) = GPIO_SIG_FSPICLK | GPIO_FUNC_OEN_SEL;
  GPIO_FUNC_SEL(PIN_MOSI) = GPIO_SIG_FSPID | GPIO_FUNC_OEN_SEL;
#else
  GPIO_FUNC_SEL(PIN_MOSI) = 0x80;
  GPIO_FUNC_SEL(PIN_SCLK) = 0x80;
#endif
  GPIO_FUNC_SEL(PIN_CS)   = 0x80;
  GPIO_FUNC_SEL(PIN_DC)   = 0x80;
  GPIO_ENABLE_W1TS = (1u << PIN_MOSI) | (1u << PIN_SCLK) |
                     (1u << PIN_CS)   | (1u << PIN_DC);

#if GC9A01_USE_HW_SPI
  prv_spi2_init();
#endif

  /* Idle state */
  SET(PIN_CS);
#if !GC9A01_USE_HW_SPI
  CLR(PIN_SCLK);
#endif
  SET(PIN_DC);


  /* Software reset (≥5ms after) */
  prv_send_cmd(GC9A01_SWRESET);
  prv_delay(10);

  /* Sleep out (≥5ms required) */
  prv_send_cmd(GC9A01_SLPOUT);
  prv_delay(20);

  /* Unlock inner registers — 0xFE THEN 0xEF (order matters!) */
  prv_send_cmd(0xFE);
  prv_send_cmd(0xEF);

  /* Display function control */
  prv_send_cmd(0xB6); prv_send_data(0x00); prv_send_data(0x00);

  /* MADCTL: MY=0 MX=0 MV=0 ML=1 BGR=1 → 0x18 */
  prv_send_cmd(GC9A01_MADCTL); prv_send_data(0x18);

  /* Pixel format: RGB565 (16bpp) */
  prv_send_cmd(GC9A01_COLMOD); prv_send_data(0x55);

  /* Voltage regulators */
  prv_send_cmd(0xC3); prv_send_data(0x13);
  prv_send_cmd(0xC4); prv_send_data(0x13);
  prv_send_cmd(0xC9); prv_send_data(0x22);

  /* Frame rate */
  prv_send_cmd(0xE8); prv_send_data(0x00);

  /* Gamma control */
  prv_send_cmd(0xF0);
  prv_send_data(0x45); prv_send_data(0x09); prv_send_data(0x08);
  prv_send_data(0x08); prv_send_data(0x26); prv_send_data(0x2A);
  prv_send_cmd(0xF1);
  prv_send_data(0x43); prv_send_data(0x70); prv_send_data(0x72);
  prv_send_data(0x36); prv_send_data(0x37); prv_send_data(0x6F);
  prv_send_cmd(0xF2);
  prv_send_data(0x45); prv_send_data(0x09); prv_send_data(0x08);
  prv_send_data(0x08); prv_send_data(0x26); prv_send_data(0x2A);
  prv_send_cmd(0xF3);
  prv_send_data(0x43); prv_send_data(0x70); prv_send_data(0x72);
  prv_send_data(0x36); prv_send_data(0x37); prv_send_data(0x6F);

  /* Required undocumented registers */
  prv_send_cmd(0x66);
  prv_send_data(0x3C); prv_send_data(0x00); prv_send_data(0xCD);
  prv_send_data(0x67); prv_send_data(0x45); prv_send_data(0x45);
  prv_send_data(0x10); prv_send_data(0x00); prv_send_data(0x00);
  prv_send_data(0x00);
  prv_send_cmd(0x67);
  prv_send_data(0x00); prv_send_data(0x3C); prv_send_data(0x00);
  prv_send_data(0x00); prv_send_data(0x00); prv_send_data(0x01);
  prv_send_data(0x54); prv_send_data(0x10); prv_send_data(0x32);
  prv_send_data(0x98);
  prv_send_cmd(0x74);
  prv_send_data(0x10); prv_send_data(0x85); prv_send_data(0x80);
  prv_send_data(0x00); prv_send_data(0x00); prv_send_data(0x4E);
  prv_send_data(0x00);
  prv_send_cmd(0x98); prv_send_data(0x3E); prv_send_data(0x07);

  /* Tearing effect on, display inversion on */
  prv_send_cmd(0x35);
  prv_send_cmd(GC9A01_INVON);

  /* Sleep out — mandatory 120ms delay */
  prv_send_cmd(GC9A01_SLPOUT);
  prv_delay(120);
  /* Note: DISPON and fill are done in display_init() after this returns */
}

/* Set column and row address window for writing */
static void prv_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
  prv_send_cmd(GC9A01_CASET);
  prv_send_data(x0 >> 8); prv_send_data(x0 & 0xFF);
  prv_send_data(x1 >> 8); prv_send_data(x1 & 0xFF);

  prv_send_cmd(GC9A01_RASET);
  prv_send_data(y0 >> 8); prv_send_data(y0 & 0xFF);
  prv_send_data(y1 >> 8); prv_send_data(y1 & 0xFF);

  prv_send_cmd(GC9A01_RAMWR);
}

/* Fill the entire display with a single RGB565 color (unused but kept) */
static void prv_fill_color(uint16_t color) {
#if GC9A01_USE_HW_SPI
  prv_spi2_ensure_clocked();
#endif
  prv_set_window(0, 0, 239, 239);
  SET(PIN_DC);
  CLR(PIN_CS);
#if GC9A01_USE_HW_SPI
  uint8_t buf[SPI2_CHUNK_BYTES];
  for (int i = 0; i < SPI2_CHUNK_BYTES; i += 2) {
    buf[i] = (uint8_t)(color >> 8);
    buf[i + 1] = (uint8_t)color;
  }
  for (int i = 0; i < 240 * 240 * 2; i += SPI2_CHUNK_BYTES) {
    prv_spi2_write(buf, SPI2_CHUNK_BYTES);
  }
#else
  uint8_t hi = color >> 8, lo = color & 0xFF;
  for (int i = 0; i < 240 * 240; i++) {
    prv_write_byte(hi);
    prv_write_byte(lo);
  }
#endif
  SET(PIN_CS);
}

/* ── PebbleOS display driver interface ───────────────────────────── */

static bool s_initialized = false;

/* Backlight on GPIO3 */
#define PIN_BL 3

static int prv_init(const struct pbl_display *disp) {
  /* The backlight belongs to drivers/backlight/esp32c3.c. This used to point
   * GPIO3 back at plain GPIO output and drive it high, which runs after
   * backlight_init() and so quietly disconnected the LEDC driver: the
   * backlight was pinned on for the life of the boot, nothing could dim it,
   * and the light service's timeout had no effect. */

  /* Full vendor init sequence (community-confirmed for ESP32-2424S012).
   * No IO_MUX changes needed — standard GPIO matrix routing works.
   * prv_gc9a01_init() configures pins + sends all required vendor registers. */
  prv_gc9a01_init();

  /* Clear GRAM before display-on (it is random at power-up). Black, not red:
   * this fill is 115 KB pushed through a bit-banged SPI loop, and a reset loop
   * shows it as "blinking red", which reads as a firmware panic when it is
   * really the board power-cycling.
   *
   * That same fill is the largest current step in the boot, and on a board
   * that is already browning out it is what kills the next attempt. Skip it
   * while backing off and let the compositor's first full repaint clear the
   * panel instead: stale GRAM for a moment beats never finishing the boot. */
  /* Display on */
  prv_send_cmd(GC9A01_DISPON); prv_delay(20);

  if (!g_esp32c3_brownout_backoff) {
    prv_fill_color(0x0000);
  }

  s_initialized = true;
  return 0;
}

static int prv_enable(const struct pbl_display *disp) {
  return 0;
}

static int prv_disable(const struct pbl_display *disp) {
  return 0;
}

static int prv_set_rotated(const struct pbl_display *disp, bool rotated) {
  return rotated ? -ENOTSUP : 0;
}

/* Define DISPLAY_PERF_INSTRUMENTATION=1 to log flush count and duration.
 * Used when benchmarking dirty-rect or hardware SPI improvements. */
#ifndef DISPLAY_PERF_INSTRUMENTATION
#define DISPLAY_PERF_INSTRUMENTATION 0
#endif

#if DISPLAY_PERF_INSTRUMENTATION
static void prv_log_u32(const char *label, uint32_t v) {
  extern void rv_puts(const char *s);
  static const char kHex[] = "0123456789ABCDEF";
  char buf[48];
  int i = 0;
  const char *p = label;
  while (*p && i < 36) buf[i++] = *p++;
  buf[i++] = '0'; buf[i++] = 'x';
  for (int s = 28; s >= 0; s -= 4) buf[i++] = kHex[(v >> s) & 0xF];
  buf[i++] = '\r'; buf[i++] = '\n'; buf[i] = '\0';
  rv_puts(buf);
}
static int s_flush_count = 0;
#endif

/* Sent synchronously, as the class allows: the SPI pass is the whole cost. */
static int prv_update(const struct pbl_display *disp, const struct pbl_display_buffer *buf,
                      uint16_t y0, uint16_t y1) {
  if (!s_initialized) {
    return -ENODEV;
  }

#if GC9A01_USE_HW_SPI
  prv_spi2_ensure_clocked();
#endif

#if DISPLAY_PERF_INSTRUMENTATION
  s_flush_count++;
  uint32_t t0 = prv_systimer_lo();
#endif

  /* Write each row directly to SPI — no intermediate framebuffer.
   * Do NOT add a static framebuffer here: a 240×240 byte buffer (57600 bytes)
   * overlaps the heap and causes silent corruption.
   *
   * Only the dirty rows y0..y1 are sent, into a window that starts at y0: a
   * full screen from zero would repaint all 240 rows on every watchface tick. */
  static uint16_t lut[256];
  static bool lut_ok;
  if (!lut_ok) {
    for (int c = 0; c < 256; c++) {
      uint8_t r2 = (c >> 4) & 3, g2 = (c >> 2) & 3, b2 = c & 3;
      uint8_t r5 = (r2 << 3) | (r2 << 1) | (r2 >> 1);
      uint8_t g6 = (g2 << 4) | (g2 << 2) | g2;
      uint8_t b5 = (b2 << 3) | (b2 << 1) | (b2 >> 1);
      lut[c] = ((uint16_t)r5 << 11) | ((uint16_t)g6 << 5) | b5;
    }
    lut_ok = true;
  }

#if GC9A01_USE_HW_SPI
  /* One row of RGB565, shifted out 64 bytes at a time through the CPU-controlled
   * buffer. Converting a whole row first is what lets the transfers be bulk:
   * per-pixel writes are exactly the cost this replaces. */
  static uint8_t line_buf[240 * 2];
#endif

  prv_set_window(0, y0, 239, 239);
  SET(PIN_DC);
  CLR(PIN_CS);

  for (uint32_t row = y0; row <= y1; row++) {
    const uint8_t *data = buf->data + row * buf->pitch;
#if GC9A01_USE_HW_SPI
    for (int x = 0; x < 240; x++) {
      const uint16_t px = lut[data[x]];
      line_buf[x * 2] = (uint8_t)(px >> 8);
      line_buf[x * 2 + 1] = (uint8_t)px;
    }
    for (uint32_t off = 0; off < sizeof(line_buf); off += SPI2_CHUNK_BYTES) {
      uint32_t chunk = sizeof(line_buf) - off;
      if (chunk > SPI2_CHUNK_BYTES) {
        chunk = SPI2_CHUNK_BYTES;
      }
      prv_spi2_write(&line_buf[off], chunk);
    }
    if (s_spi2_failed) {
      /* The peripheral stopped completing transfers -- ungated mid-frame, most likely. Give up on
       * this frame instead of paying the backstop spin for every chunk left in it; the next frame
       * re-asserts the clock and reconfigures. */
      break;
    }
#else
    for (int x = 0; x < 240; x++) {
      prv_spi_write_pixel(lut[data[x]]);
    }
#endif
  }
  SET(PIN_CS);

#if DISPLAY_PERF_INSTRUMENTATION
  uint32_t dt = prv_systimer_lo() - t0;  /* 16 MHz ticks; divide by 16000 for ms */
  prv_log_u32("[disp: flush_n=", (uint32_t)s_flush_count);
  prv_log_u32("[disp: flush_dt=", dt);
#endif

  pbl_display_complete(disp, s_spi2_failed ? -EIO : 0);
  return 0;
}

void display_update_boot_frame(uint8_t *framebuffer) {
  (void)framebuffer;
}

/* Fill a range of rows with a color — called from event loop in chunks */
void display_fill_rows(int start_row, int num_rows, uint16_t color) {
  if (!s_initialized) return;
  if (start_row + num_rows > 240) num_rows = 240 - start_row;
  if (num_rows <= 0) return;

  prv_set_window(0, (uint16_t)start_row, 239, (uint16_t)(start_row + num_rows - 1));
  SET(PIN_DC);
  CLR(PIN_CS);
  uint8_t hi = color >> 8, lo = color & 0xFF;
  for (int i = 0; i < 240 * num_rows; i++) {
    prv_spi_write_byte(hi);
    prv_spi_write_byte(lo);
  }
  SET(PIN_CS);
}

static int prv_clear(const struct pbl_display *disp) {
  if (!s_initialized) {
    return -ENODEV;
  }
  prv_fill_color(0x0000);
  return 0;
}

static const struct pbl_display_ops s_ops = {
  .init = prv_init,
  .enable = prv_enable,
  .disable = prv_disable,
  .set_rotated = prv_set_rotated,
  .update = prv_update,
  .clear = prv_clear,
};

PBL_DISPLAY_STATE_DEFINE(pbl_display_gc9a01);
const struct pbl_display pbl_display_gc9a01 =
    PBL_DISPLAY_INIT(pbl_display_gc9a01, "display", nullptr, &s_ops, 240, 240,
                     PBL_DISPLAY_FORMAT_ARGB2222, false,
                     .round_mask = pbl_panel_gc9a01_esp32c3_round_mask);
PBL_DEVICE_REGISTER(pbl_display_gc9a01, &pbl_display_gc9a01.dev);
