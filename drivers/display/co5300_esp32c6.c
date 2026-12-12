/* SPDX-FileCopyrightText: 2026 Te-Dua */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Chipone CO5300 AMOLED controller, 410x502, over QSPI on the ESP32-C6.
 *
 * Ported in spirit from drivers/display/gc9a01_esp32c3.c -- the row pump, the
 * 8bpp-to-RGB565 LUT, the per-run windowing and the no-intermediate-framebuffer
 * rule are all that driver's -- but the transport and the geometry both change:
 *
 *   - QSPI, not 1-bit SPI. Commands go out on one lane as 0x02 plus a 24-bit
 *     address whose middle byte is the DCS command; pixels go out on four
 *     lanes under 0x32. There is no DC pin to toggle, which is what makes a
 *     four-wire panel's command/data split unnecessary here.
 *
 *   - The framebuffer is half the panel (205x251, see display_esp32c6.h), so
 *     every framebuffer pixel becomes a 2x2 block. Each row is expanded once
 *     into a 410-pixel line and then sent twice, which is why the window is
 *     opened over doubled coordinates.
 *
 * SPI2's register offsets are the same as the C3's -- checked field by field
 * against the esp32c6 PAC -- so only the base moves, 0x60024000 to 0x60081000.
 * Clock gating does not: the C3 ungates through SYSTEM_PERIP_CLK_EN0 and this
 * part uses PCR_SPI2_CONF.
 *
 * TODO before first light:
 *   - the init sequence below is the DCS subset every AMOLED controller of this
 *     family takes, not CO5300's own table. Replace it with the vendor's.
 *   - PANEL_X_OFFSET is 0. CO5300 is a 466x466-capable controller driving a
 *     410x502 glass, so the visible area is very likely offset inside its RAM.
 *     If the image lands shifted, this is the knob.
 */

#include <pbl/drivers/display.h>
#include <pbl/drivers/display/co5300.h>

#include <pbl/board.h>
#include <pbl/drivers/gpio.h>
#include <pbl/logging/logging.h>
#include <pbl/kernel/assert.h>
#include <pbl/kernel/fatal.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/mutex.h>
#include <pbl/kernel/sched.h>
#include <pbl/services/compositor/compositor.h>
#include <pbl/util/size.h>

#include <applib/graphics/framebuffer.h>

#include "esp32c6_regs.h"
#include "esp32c6_sleep.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

PBL_LOG_MODULE_DEFINE(driver_display_co5300, CONFIG_DRIVER_DISPLAY_LOG_LEVEL);

#define PANEL_WIDTH   410
#define PANEL_HEIGHT  502
/*
 * col_offset1 = 22, row_offset1 = 0, from the panel constructor in Waveshare's
 * own example (examples/arduino/02_GFX_AsciiTable). The controller's RAM is
 * wider than this glass, so the visible window starts 22 columns in.
 */
#define PANEL_X_OFFSET 22
#define PANEL_Y_OFFSET 0

/*
 * The doubled framebuffer, and where it sits on the panel.
 *
 * The framebuffer is not half the panel exactly: the glass is a rounded
 * rectangle behind a bezel, so the outermost rows never reach the eye, and
 * drawing to the full half-panel put the status bar title and the bottom menu
 * row underneath the case. See display_esp32c6.h for why the size is Emery's.
 *
 * The leftover margin is centred and simply never written. It stays at
 * whatever display_clear() last put there, which is black, and black on an
 * AMOLED is an unlit pixel.
 */
/*
 * Panel-relative; prv_set_window() adds the controller's own gap on top.
 *
 * Both offsets are forced even. Each framebuffer pixel becomes a 2x2 panel
 * block, and centring put those blocks on an odd column and row (5 and 23),
 * so every block straddled the panel's even/odd grid instead of sitting on
 * it. On this glass that speckles flat colour with visible colour noise --
 * a white background came out as rainbow dither. Rounding down costs one
 * panel pixel of centring, which is half a framebuffer pixel.
 */
#define PANEL_VIS_WIDTH  (PBL_DISPLAY_WIDTH * 2)
#define PANEL_VIS_HEIGHT (PBL_DISPLAY_HEIGHT * 2)
#define PANEL_VIS_DX     (((PANEL_WIDTH - PANEL_VIS_WIDTH) / 2) & ~1)
#define PANEL_VIS_DY     (((PANEL_HEIGHT - PANEL_VIS_HEIGHT) / 2) & ~1)

_Static_assert(PANEL_VIS_WIDTH <= PANEL_WIDTH, "framebuffer wider than the panel");
_Static_assert(PANEL_VIS_HEIGHT <= PANEL_HEIGHT, "framebuffer taller than the panel");

/* ── SPI2 ─────────────────────────────────────────────────────────── */

#define SPI2_REG(off)   ESP32C6_REG32(ESP32C6_SPI2_BASE + (off))
#define SPI2_CMD        SPI2_REG(0x00)
#define SPI2_ADDR       SPI2_REG(0x04)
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
#define SPI_USER_FWRITE_QUAD (1u << 13)
#define SPI_USER_USR_MOSI   (1u << 27)
#define SPI_USER_USR_ADDR   (1u << 30)
#define SPI_USER_USR_COMMAND (1u << 31)
#define SPI_MISC_CS_DIS_ALL (0x3Fu)    /* CS0..CS5 off: CS is ours */

/*
 * USER1 field positions, from the PAC: usr_dummy_cyclelen is bits [7:0] and
 * usr_addr_bitlen is bits [31:27].
 *
 * These were previously written as `USER1 = (USER1 & ~0x3F) | 23`, which put
 * the address length into the dummy-cycle field. Every transaction therefore
 * carried 23 dummy clocks the panel was not expecting, and the address length
 * itself was never set at all. The peripheral completed each transfer happily
 * -- s_spi2_failed stayed clear and SPI2_CMD went idle -- so the driver looked
 * healthy while the controller was being sent framing it could not parse, and
 * the panel stayed dark through a correct init sequence, correct pins and a
 * non-zero brightness.
 */
#define SPI_USER1_ADDR_BITLEN_S   27
#define SPI_USER1_ADDR_BITLEN_M   (0x1Fu << SPI_USER1_ADDR_BITLEN_S)
#define SPI_USER1_DUMMY_CYCLELEN_M 0xFFu

/* 24-bit address, no dummy cycles. */
#define SPI_USER1_CMD_FRAMING \
  ((23u << SPI_USER1_ADDR_BITLEN_S) & SPI_USER1_ADDR_BITLEN_M)
#define SPI_CLK_GATE_EN     (1u << 0)
#define SPI_CLK_GATE_ACTIVE (1u << 1)

/*
 * Run the panel at the full 80 MHz module clock.
 *
 * CLK_EQU_SYSCLK, bit 31: "spi_clk is equal to system" rather than divided.
 * The divide-by-two this replaced (CLKCNT_N=1, CLKCNT_L=1, so 80/(1+1)) gave
 * 40 MHz, which put a 20.6 ms floor under a full 410x502 RGB565 frame and so
 * a ceiling of about 48 fps before any CPU cost.
 */
#define SPI2_CLOCK_SYSCLK   (1u << 31)

/* PCR, not SYSTEM: offsets 0xC0 and 0xC4, from the PAC. */
#define PCR_SPI2_CONF       ESP32C6_REG32(ESP32C6_PCR_BASE + 0xC0)
#define PCR_SPI2_CLK_EN     (1u << 0)
#define PCR_SPI2_RST_EN     (1u << 1)
#define PCR_SPI2_CLKM_CONF  ESP32C6_REG32(ESP32C6_PCR_BASE + 0xC4)
#define PCR_SPI2_CLKM_EN    (1u << 22)
#define PCR_SPI2_CLKM_SEL_PLL_F80M (1u << 20)

/* Same reasoning as the C3's backstop: tight, because the peripheral can be
 * ungated under us mid-frame and a loose bound turns a slow frame into a watch
 * that looks wedged. */
#define SPI2_SPIN_LIMIT 5000
#define SPI2_CHUNK_BYTES 64  /* the CPU-controlled buffer, W0..W15 */

/* ── GDMA ─────────────────────────────────────────────────────────
 *
 * Filling the 64-byte CPU buffer costs 16 APB writes, and a full frame is
 * 6,432 of those chunks -- measured at 4.3 us each against 1.6 us of actual
 * transfer, so the CPU was the bottleneck by a factor of three. GDMA feeds
 * SPI2 straight from the line buffer instead, which turns a row into one
 * transfer rather than thirteen.
 *
 * Register offsets and the SPI2 trigger id are from ESP-IDF
 * (soc/esp32c6/register/soc/gdma_reg.h, hal/gdma_channel.h). Channel 0 out.
 */
#define GDMA_BASE            0x60080000u
#define GDMA_OUT_INT_RAW_CH0 ESP32C6_REG32(GDMA_BASE + 0x030)
#define GDMA_OUT_INT_CLR_CH0 ESP32C6_REG32(GDMA_BASE + 0x03C)
#define GDMA_OUT_CONF0_CH0   ESP32C6_REG32(GDMA_BASE + 0x0D0)
#define GDMA_OUT_LINK_CH0    ESP32C6_REG32(GDMA_BASE + 0x0E0)
#define GDMA_OUTFIFO_STATUS_CH0 ESP32C6_REG32(GDMA_BASE + 0x0D8)
#define GDMA_OUT_PERI_SEL_CH0 ESP32C6_REG32(GDMA_BASE + 0x100)

#define GDMA_OUT_RST_CH0         (1u << 0)
#define GDMA_OUTDSCR_BURST_EN    (1u << 4)
#define GDMA_OUT_DATA_BURST_EN   (1u << 5)
#define GDMA_OUTLINK_START_CH0   (1u << 21)
#define GDMA_OUTLINK_ADDR_MASK   0x000FFFFFu
#define GDMA_OUT_TOTAL_EOF_CH0   (1u << 3)
#define GDMA_PERI_SEL_SPI2       0u

/* GDMA descriptor: size[11:0], length[23:12], suc_eof[30], owner[31]. */
typedef struct {
  uint32_t dw0;
  const void *buffer;
  void *next;
} GdmaDesc;

#define GDMA_DESC_DW0(size, len, eof) \
  (((uint32_t)(size) & 0xFFFu) | (((uint32_t)(len) & 0xFFFu) << 12) | \
   ((eof) ? (1u << 30) : 0u) | (1u << 31))

/* PCR offset 0xBC. Defaults to enabled, but the startup code gates clocks for
 * peripherals it does not use, so claim it rather than assume. */
#define PCR_GDMA_CONF        ESP32C6_REG32(ESP32C6_PCR_BASE + 0xBC)
#define PCR_GDMA_CLK_EN      (1u << 0)
#define PCR_GDMA_RST_EN      (1u << 1)

#define SPI_DMA_TX_ENA       (1u << 28)
#define SPI_BUF_AFIFO_RST    (1u << 30)
#define SPI_DMA_AFIFO_RST    (1u << 31)

/* QSPI framing: 0x02 writes a command, 0x32 writes pixel data on four lanes. */
#define QSPI_CMD_WRITE      0x02
#define QSPI_CMD_WRITE_QUAD 0x32

/*
 * The DCS command rides in the middle byte of the 24-bit address, so the
 * address this panel wants is 0x00cc00 for command cc.
 *
 * SPI_ADDR is clocked out from the register's MSB downwards, not from the
 * bottom of the configured length -- ESP-IDF writes `addr << (32 - addrlen)`
 * for exactly this reason. With a 24-bit address that means the value has to
 * sit in bits 31:8, so the register holds cmd << 16, not cmd << 8.
 *
 * Getting this wrong by those eight bits put every command one byte late on
 * the wire -- 0x02, 0x00, 0x00, cc instead of 0x02, 0x00, cc, 0x00 -- so the
 * controller misparsed all of it: SLPOUT, the 0xC4 that enables quad writes,
 * DISPON and RAMWR alike. SPI2 reported nothing wrong because it was doing
 * exactly what it was told, which is why correct pins, rails, clock, bit order
 * and init table still left the panel dark.
 */
#define QSPI_ADDR_FOR_CMD(cmd) ((uint32_t)(cmd) << 16)

/* DCS */
#define DCS_SLPIN    0x10
#define DCS_SLPOUT   0x11
#define DCS_DISPOFF  0x28
#define DCS_DISPON   0x29
#define DCS_CASET    0x2A
#define DCS_RASET    0x2B
#define DCS_RAMWR    0x2C
#define DCS_TEON     0x35
#define DCS_MADCTL   0x36
#define DCS_COLMOD   0x3A
#define DCS_WRDISBV  0x51  /* display brightness, also the backlight driver's knob */
#define DCS_WRCTRLD  0x53

/*
 * CO5300-specific registers, from Arduino_CO5300.h in the vendor's bundled
 * Arduino_GFX. The generic DCS subset alone leaves this panel dark.
 */
#define CO5300_SPIMODECTL   0xC4  /* SPI mode control */
#define CO5300_TEAR_SCANLINE 0x44 /* scanline the tear signal fires on */
#define CO5300_BRIGHT_HBM   0x63  /* brightness, high-brightness mode */

#define CO5300_SPIMODECTL_QSPI 0x80
#define CO5300_SLPOUT_DELAY_US 120000u

#define COLMOD_RGB565 0x55

static bool s_initialized;
static bool s_panel_asleep;
static bool s_spi2_failed;

/* Frames, brightness changes and the wake sequence all go over SPI2, and they
 * come from different tasks: the compositor's on KernelMain, the light
 * service's fades on NewTimer. */
static PBL_MUTEX_DEFINE(s_spi2_lock);

static void prv_lock(void) {
  if (pbl_kernel_is_running()) {
    pbl_mutex_lock(&s_spi2_lock, PBL_FOREVER);
  }
}

static void prv_unlock(void) {
  if (pbl_kernel_is_running()) {
    pbl_mutex_unlock(&s_spi2_lock);
  }
}

static void prv_spi2_sync(void) {
  SPI2_CMD = SPI_CMD_UPDATE;
  for (int i = 0; i < SPI2_SPIN_LIMIT; i++) {
    if ((SPI2_CMD & SPI_CMD_UPDATE) == 0) {
      return;
    }
  }
  s_spi2_failed = true;
}

static void prv_spi2_run(void) {
  prv_spi2_sync();
  SPI2_CMD = SPI_CMD_USR;
  for (int i = 0; i < SPI2_SPIN_LIMIT; i++) {
    if ((SPI2_CMD & SPI_CMD_USR) == 0) {
      return;
    }
  }
  s_spi2_failed = true;
}

static void prv_spi2_load_words(const uint8_t *data, uint32_t len) {
  const uint32_t words = (len + 3) / 4;

  /* Pixel data arrives word-aligned and in whole words -- it comes from
   * line_buf, which is a static array written four bytes at a time -- so copy
   * it straight across rather than rebuilding every word from four bytes.
   * That is the whole frame's worth of traffic; the byte path below is only
   * for the short unaligned command payloads. */
  if ((((uintptr_t)data | len) & 3u) == 0u) {
    const uint32_t *src = (const uint32_t *)(const void *)data;
    for (uint32_t i = 0; i < words; i++) {
      SPI2_W(i) = src[i];
    }
    return;
  }

  for (uint32_t i = 0; i < words; i++) {
    const uint32_t off = i * 4;
    const uint32_t remaining = len - off;
    uint32_t w = 0;
    for (uint32_t b = 0; b < 4 && b < remaining; b++) {
      w |= (uint32_t)data[off + b] << (b * 8);
    }
    SPI2_W(i) = w;
  }
}

/*
 * Send a buffer to the panel over GDMA, optionally more than once.
 *
 * repeat exists for the vertical half of the 2x2 doubling: the same line goes
 * out twice, and chaining two descriptors over one buffer makes that a single
 * SPI transaction instead of two.
 *
 * Descriptors live in .bss, which is SRAM here, and OUTLINK_ADDR carries only
 * the low 20 bits because the controller supplies the rest.
 */
static GdmaDesc s_dma_desc[2];
static bool s_stream_first;

/*
 * Send a buffer to the panel over GDMA, repeat times back to back.
 *
 * repeat is the vertical half of the 2x2 doubling: the same line goes out
 * twice, and chaining two descriptors over one buffer makes that a single SPI
 * transaction rather than two.
 */
static void prv_dma_write(const void *data, uint32_t len, uint32_t repeat) {
  PBL_ASSERTN(repeat >= 1 && repeat <= PBL_ARRAY_SIZE(s_dma_desc));
  PBL_ASSERTN(len <= 0xFFFu);

  for (uint32_t i = 0; i < repeat; i++) {
    const bool last = (i == repeat - 1);
    s_dma_desc[i].dw0 = GDMA_DESC_DW0(len, len, last);
    s_dma_desc[i].buffer = data;
    s_dma_desc[i].next = last ? NULL : &s_dma_desc[i + 1];
  }

  /* Reset pulses are 1 then 0, as ESP-IDF drives them: the SPI-side AFIFO bits
   * are write-trigger, and leaving them set holds the FIFO in reset. Plain
   * stores, so the read-only OUTFIFO_EMPTY bit is not read back in. Bursts are
   * left off; the buffer is not burst-aligned and the bandwidth is not needed. */
  GDMA_OUT_CONF0_CH0 |= GDMA_OUT_RST_CH0;
  GDMA_OUT_CONF0_CH0 &= ~GDMA_OUT_RST_CH0;
  GDMA_OUT_CONF0_CH0 &= ~(GDMA_OUTDSCR_BURST_EN | GDMA_OUT_DATA_BURST_EN);
  GDMA_OUT_PERI_SEL_CH0 = GDMA_PERI_SEL_SPI2;
  GDMA_OUT_INT_CLR_CH0 = 0xFFu;

  SPI2_DMA_CONF = SPI_DMA_AFIFO_RST | SPI_BUF_AFIFO_RST;
  SPI2_DMA_CONF = 0;
  SPI2_DMA_CONF = SPI_DMA_TX_ENA;

  GDMA_OUT_LINK_CH0 =
      ((uint32_t)(uintptr_t)&s_dma_desc[0] & GDMA_OUTLINK_ADDR_MASK) | GDMA_OUTLINK_START_CH0;

  /* Let GDMA get ahead of SPI before the clocks start.
   *
   * Without this only the first transfer of a stream works. That one carries
   * the command and address, 32 clocks on a single lane, which is a head start
   * of roughly a microsecond for GDMA to fetch the descriptor and its first
   * data. Every later transfer starts shifting immediately, finds the FIFO
   * empty, and sends idle ones -- the picture comes out white apart from that
   * one row -- while GDMA's data is left unread in the FIFO.
   *
   * OUTFIFO_STATUS: bit 0 full, bits 7:2 fill level. Bounded so a dead channel
   * degrades to a bad frame rather than a hang. */
  for (int i = 0; i < 20000; i++) {
    const uint32_t st = GDMA_OUTFIFO_STATUS_CH0;
    if ((st & 1u) || (((st >> 2) & 0x3Fu) >= 8u)) {
      break;
    }
  }

  SPI2_MS_DLEN = (len * repeat * 8u) - 1u;
  prv_spi2_run();

  SPI2_DMA_CONF = 0;

  /* Only the first transfer of a stream carries the command and address; the
   * panel is mid-RAMWR afterwards and would read them as pixels. */
  if (s_stream_first) {
    SPI2_USER &= ~(SPI_USER_USR_COMMAND | SPI_USER_USR_ADDR);
    s_stream_first = false;
  }
}

static void prv_cs_assert(bool asserted) {
  gpio_output_set(&DISPLAY_PINS->cs, asserted);
}

/* ── Pin routing ──────────────────────────────────────────────────
 *
 * The C3's panel sits on that chip's IO_MUX FSPI pins, so its driver can note
 * that SPI2 "can drive it directly with no GPIO-matrix hop". That is not true
 * here. The C6's IO_MUX FSPI functions are on GPIO 2, 4, 5, 6, 7, 16 and 17,
 * and this board wires the panel to GPIO 0-4, so every line has to be routed
 * through the GPIO matrix instead: IO_MUX function 1 (plain GPIO), the pad's
 * output enable from GPIO_ENABLE, and the peripheral signal selected in
 * GPIO_FUNC<n>_OUT_SEL_CFG.
 *
 * Signal indices are from esp-hal's esp-metadata/devices/esp32c6/gpio.toml.
 * Only the output direction is set up: this panel is written and never read.
 */
#define GPIO_ENABLE_W1TS     ESP32C6_REG32(ESP32C6_GPIO_BASE + 0x0024)
#define GPIO_FUNC_OUT_SEL(n) ESP32C6_REG32(ESP32C6_GPIO_BASE + 0x0554 + (n) * 4)
#define IO_MUX_GPIO(n)       ESP32C6_REG32(ESP32C6_IO_MUX_BASE + 0x0004 + (n) * 4)
#define IO_MUX_MCU_SEL_S     12
#define IO_MUX_MCU_SEL_MASK  (0x7u << IO_MUX_MCU_SEL_S)
#define IO_MUX_MCU_SEL_GPIO  (1u << IO_MUX_MCU_SEL_S)

#define SIG_FSPICLK 63
#define SIG_FSPIQ   64
#define SIG_FSPID   65
#define SIG_FSPIHD  66
#define SIG_FSPIWP  67

/* Quad SPI data lane to signal: D0 is MOSI, D1 is MISO, D2 is WP, D3 is HD. */
static const struct {
  uint8_t gpio;
  uint8_t signal;
} s_panel_pins[] = {
  { 0, SIG_FSPICLK },  /* SCLK */
  { 1, SIG_FSPID   },  /* D0 */
  { 2, SIG_FSPIQ   },  /* D1 */
  { 3, SIG_FSPIWP  },  /* D2 */
  { 4, SIG_FSPIHD  },  /* D3 */
};

static void prv_route_pins(void) {
  for (unsigned i = 0; i < PBL_ARRAY_SIZE(s_panel_pins); i++) {
    const uint8_t pin = s_panel_pins[i].gpio;
    uint32_t mux = IO_MUX_GPIO(pin);
    mux &= ~IO_MUX_MCU_SEL_MASK;
    mux |= IO_MUX_MCU_SEL_GPIO;
    IO_MUX_GPIO(pin) = mux;

    GPIO_FUNC_OUT_SEL(pin) = s_panel_pins[i].signal;
    GPIO_ENABLE_W1TS = (1u << pin);
  }
}

//! One DCS command plus up to a handful of parameters, all on a single lane.
static void prv_cmd(uint8_t cmd, const uint8_t *params, uint32_t len) {
  prv_cs_assert(true);

  SPI2_USER = SPI_USER_USR_COMMAND | SPI_USER_USR_ADDR |
              (len > 0 ? SPI_USER_USR_MOSI : 0);
  SPI2_USER2 = (7u << 28) | QSPI_CMD_WRITE;  /* 8-bit command */
  SPI2_USER1 = (SPI2_USER1 & ~(SPI_USER1_ADDR_BITLEN_M | SPI_USER1_DUMMY_CYCLELEN_M)) |
               SPI_USER1_CMD_FRAMING;
  SPI2_ADDR = QSPI_ADDR_FOR_CMD(cmd);

  if (len > 0) {
    PBL_ASSERTN(len <= SPI2_CHUNK_BYTES);
    prv_spi2_load_words(params, len);
    SPI2_MS_DLEN = (len * 8) - 1;
  }
  prv_spi2_run();

  prv_cs_assert(false);
}

//! Open a pixel stream. Everything written until the CS release belongs to it.
static void prv_pixels_begin(void) {
  prv_cs_assert(true);
  s_stream_first = true;
  SPI2_USER = SPI_USER_USR_COMMAND | SPI_USER_USR_ADDR | SPI_USER_USR_MOSI |
              SPI_USER_FWRITE_QUAD;
  SPI2_USER2 = (7u << 28) | QSPI_CMD_WRITE_QUAD;
  SPI2_USER1 = (SPI2_USER1 & ~(SPI_USER1_ADDR_BITLEN_M | SPI_USER1_DUMMY_CYCLELEN_M)) |
               SPI_USER1_CMD_FRAMING;
  SPI2_ADDR = QSPI_ADDR_FOR_CMD(DCS_RAMWR);
}

static void prv_pixels_write(const uint8_t *data, uint32_t len) {
  for (uint32_t off = 0; off < len; off += SPI2_CHUNK_BYTES) {
    uint32_t chunk = len - off;
    if (chunk > SPI2_CHUNK_BYTES) {
      chunk = SPI2_CHUNK_BYTES;
    }
    prv_spi2_load_words(&data[off], chunk);
    SPI2_MS_DLEN = (chunk * 8) - 1;
    prv_spi2_run();
    if (s_spi2_failed) {
      return;
    }
    /* After the first chunk the command and address must not be re-sent: the
     * panel is mid-RAMWR and would read them as pixels. */
    SPI2_USER &= ~(SPI_USER_USR_COMMAND | SPI_USER_USR_ADDR);
  }
}

static void prv_pixels_end(void) {
  prv_cs_assert(false);
}

static void prv_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
  x0 += PANEL_X_OFFSET;
  x1 += PANEL_X_OFFSET;
  y0 += PANEL_Y_OFFSET;
  y1 += PANEL_Y_OFFSET;

  const uint8_t caset[4] = { (uint8_t)(x0 >> 8), (uint8_t)x0,
                             (uint8_t)(x1 >> 8), (uint8_t)x1 };
  const uint8_t raset[4] = { (uint8_t)(y0 >> 8), (uint8_t)y0,
                             (uint8_t)(y1 >> 8), (uint8_t)y1 };
  prv_cmd(DCS_CASET, caset, sizeof(caset));
  prv_cmd(DCS_RASET, raset, sizeof(raset));
}

static void prv_spi2_configure(void) {
  /* Ungate and release the peripheral, then point its module clock at
   * PLL_F80M. The C3 driver re-checks this every frame because the BLE blob
   * ungates SPI2 behind its back; whether the C6 controller does the same is
   * not yet known, so prv_spi2_ensure_clocked() keeps the habit. */
  PCR_SPI2_CONF |= PCR_SPI2_CLK_EN;
  PCR_SPI2_CONF &= ~PCR_SPI2_RST_EN;
  PCR_SPI2_CLKM_CONF = (PCR_SPI2_CLKM_CONF & ~(0x3u << 20)) |
                       PCR_SPI2_CLKM_SEL_PLL_F80M | PCR_SPI2_CLKM_EN;

  PCR_GDMA_CONF = (PCR_GDMA_CONF | PCR_GDMA_CLK_EN) & ~PCR_GDMA_RST_EN;

  SPI2_CLK_GATE = SPI_CLK_GATE_EN | SPI_CLK_GATE_ACTIVE;
  SPI2_CLOCK = SPI2_CLOCK_SYSCLK;
  SPI2_MISC = SPI_MISC_CS_DIS_ALL;
  SPI2_DMA_CONF = 0;
  SPI2_USER = 0;
  s_spi2_failed = false;
}

static void prv_spi2_ensure_clocked(void) {
  if ((PCR_SPI2_CONF & PCR_SPI2_CLK_EN) == 0 || s_spi2_failed) {
    prv_spi2_configure();
  }
}

//! 8bpp PBL_COLOR (2 bits per channel) to RGB565, built once.
static uint16_t s_lut[256];
/* The same entry as the pair of panel pixels it expands to, in the byte order
 * the wire wants. One framebuffer pixel becomes two identical RGB565 pixels,
 * high byte first, which is a single 32-bit store per pixel instead of four
 * byte stores plus the shifts to split them. */
static uint32_t s_lut_x2[256];
static bool s_lut_ready;

static void prv_lut_init(void) {
  if (s_lut_ready) {
    return;
  }
  for (int c = 0; c < 256; c++) {
    const uint8_t r2 = (c >> 4) & 3, g2 = (c >> 2) & 3, b2 = c & 3;
    const uint8_t r5 = (uint8_t)((r2 << 3) | (r2 << 1) | (r2 >> 1));
    const uint8_t g6 = (uint8_t)((g2 << 4) | (g2 << 2) | g2);
    const uint8_t b5 = (uint8_t)((b2 << 3) | (b2 << 1) | (b2 >> 1));
    s_lut[c] = (uint16_t)(((uint16_t)r5 << 11) | ((uint16_t)g6 << 5) | b5);
    const uint32_t sw = (uint32_t)((s_lut[c] >> 8) | (s_lut[c] << 8)) & 0xFFFFu;
    s_lut_x2[c] = sw | (sw << 16);
  }
  s_lut_ready = true;
}

static void prv_delay_us(uint32_t us) {
  if (pbl_kernel_is_running()) {
    pbl_sleep_ms((int)((us + 999u) / 1000u));
  } else {
    pbl_busy_wait_us(us);
  }
}

/*
 * Sleep out through display on, then the given brightness. Run at boot and on
 * every wake from sleep, because the panel comes out of sleep without the
 * settings that follow SLPOUT here.
 */
static void prv_panel_wake(uint8_t brightness) {
  const uint8_t spimode = CO5300_SPIMODECTL_QSPI;
  const uint8_t colmod = COLMOD_RGB565;
  const uint8_t tear_scanline[2] = {0x01, 0xD1};
  const uint8_t teon = 0x00;
  const uint8_t ctrld = 0x20;       /* brightness control block on */
  const uint8_t bright_hbm = 0xFF;
  const uint8_t bright_off = 0x00;
  /* The panel's own window: columns 22..431 and rows 0..501, which is where
   * PANEL_X_OFFSET comes from. */
  const uint8_t caset[4] = {0x00, 0x16, 0x01, 0xAF};
  const uint8_t raset[4] = {0x00, 0x00, 0x01, 0xF5};

  prv_cmd(DCS_SLPOUT, NULL, 0);
  prv_delay_us(CO5300_SLPOUT_DELAY_US);

  prv_cmd(CO5300_SPIMODECTL, &spimode, 1);
  prv_cmd(DCS_COLMOD, &colmod, 1);
  prv_cmd(CO5300_TEAR_SCANLINE, tear_scanline, sizeof(tear_scanline));
  prv_cmd(DCS_TEON, &teon, 1);
  prv_cmd(DCS_WRCTRLD, &ctrld, 1);
  prv_delay_us(10000u);
  prv_cmd(CO5300_BRIGHT_HBM, &bright_hbm, 1);
  prv_delay_us(10000u);
  /* Brightness goes to zero across DISPON and comes up at the end, which is
   * the order the vendor uses -- it hides the first frame of RAM contents. */
  prv_cmd(DCS_WRDISBV, &bright_off, 1);
  prv_delay_us(10000u);
  prv_cmd(DCS_CASET, caset, sizeof(caset));
  prv_cmd(DCS_RASET, raset, sizeof(raset));
  prv_cmd(DCS_DISPON, NULL, 0);
  prv_delay_us(10000u);
  prv_cmd(DCS_WRDISBV, &brightness, 1);
}

static void prv_stream_rows(const uint8_t *data, uint32_t pitch, uint16_t y0, uint16_t y1);

/*
 * At brightness 0 an AMOLED is black but still scanning, so the panel sleeps
 * instead. Frames written while it sleeps do not survive the wake, so none are
 * sent then, and the wake sends the compositor's current frame while the
 * brightness is still zero. Otherwise it shows the frame from when it went
 * dark until the next update, which on a watchface is up to a minute away.
 */
void co5300_set_brightness(uint8_t brightness) {
  if (!s_initialized) {
    return;
  }
  prv_lock();
  prv_spi2_ensure_clocked();
  if (brightness == 0) {
    prv_cmd(DCS_WRDISBV, &brightness, 1);
    if (!s_panel_asleep) {
      prv_cmd(DCS_DISPOFF, NULL, 0);
      prv_cmd(DCS_SLPIN, NULL, 0);
      s_panel_asleep = true;
      esp32c6_power_stats_screen(false);
      /* Nothing is sent to a sleeping panel, so light sleep is free to run. */
      esp32c6_sleep_inhibit(Esp32c6SleepInhibitDisplay, false);
    }
    prv_unlock();
    return;
  }
  if (s_panel_asleep) {
    esp32c6_sleep_inhibit(Esp32c6SleepInhibitDisplay, true);
    s_panel_asleep = false;
    esp32c6_power_stats_screen(true);
    prv_panel_wake(0);
    /* Before the compositor is up (the boot splash) there is no frame to resend */
    const FrameBuffer *fb = compositor_get_framebuffer();
    if (!gsize_equal(&fb->size, &GSizeZero)) {
      const GBitmap frame = compositor_get_framebuffer_as_bitmap();
      prv_stream_rows(frame.addr, frame.row_size_bytes, 0, PBL_DISPLAY_HEIGHT - 1);
    }
  }
  prv_cmd(DCS_WRDISBV, &brightness, 1);
  prv_unlock();
}

static int prv_clear(const struct pbl_display *disp) {
  if (!s_initialized) {
    return -ENODEV;
  }
  prv_lock();
  prv_spi2_ensure_clocked();
  prv_set_window(0, 0, PANEL_WIDTH - 1, PANEL_HEIGHT - 1);

  static const uint8_t black[SPI2_CHUNK_BYTES] = {0};
  prv_pixels_begin();
  for (uint32_t sent = 0; sent < (uint32_t)PANEL_WIDTH * PANEL_HEIGHT * 2;
       sent += sizeof(black)) {
    prv_pixels_write(black, sizeof(black));
    if (s_spi2_failed) {
      break;
    }
  }
  prv_pixels_end();
  prv_unlock();
  return s_spi2_failed ? -EIO : 0;
}

static int prv_init(const struct pbl_display *disp) {
  gpio_output_init(&DISPLAY_PINS->cs, GPIO_OType_PP);
  gpio_output_init(&DISPLAY_PINS->reset, GPIO_OType_PP);

  prv_cs_assert(false);

  /* Reset: hold low, release, then let the controller's own boot finish.
   * active_high is false on this pin, so passing true drives it low. */
  gpio_output_set(&DISPLAY_PINS->reset, true);
  pbl_busy_wait_us(10000u);
  gpio_output_set(&DISPLAY_PINS->reset, false);
  pbl_busy_wait_us(50000u);

  prv_route_pins();
  prv_spi2_configure();
  prv_lut_init();

  /*
   * Waveshare's own sequence for this board, from vendor_specific_init[] in
   * xiaozhi-esp32's boards/waveshare/esp32-c6-touch-amoled-2.06. That firmware
   * runs on this exact part, so this follows it rather than the guesses that
   * came before -- an earlier attempt added a 0xFE "page select" and a 0x58
   * contrast write that are not in it, and dropped the window and tear setup
   * that are.
   *
   * 0xC4 set to 0x80 is the important one: it is what makes the controller
   * accept quad-lane pixel writes, so without it RAMWR data goes nowhere
   * however correct the window is. MADCTL is not in the vendor's sequence.
   *
   * Note the panel also needs its VCI rail, which comes off the AXP2101 --
   * see axp2101_enable_panel_rails(), called from board_init().
   */
  prv_panel_wake(0xFF);

  if (s_spi2_failed) {
    PBL_LOG_ERR("CO5300 did not complete its init sequence");
    return -EIO;
  }

  s_initialized = true;
  esp32c6_sleep_inhibit(Esp32c6SleepInhibitDisplay, true);
  return prv_clear(disp);
}

static int prv_set_enabled(bool enabled) {
  if (!s_initialized) {
    return -ENODEV;
  }
  prv_lock();
  prv_spi2_ensure_clocked();
  prv_cmd(enabled ? DCS_DISPON : DCS_DISPOFF, NULL, 0);
  prv_unlock();
  return 0;
}

static int prv_enable(const struct pbl_display *disp) {
  return prv_set_enabled(true);
}

static int prv_disable(const struct pbl_display *disp) {
  return prv_set_enabled(false);
}

static int prv_set_rotated(const struct pbl_display *disp, bool rotated) {
  return rotated ? -ENOTSUP : 0;
}

/* Sent synchronously: the GDMA pass is the whole cost, and the class allows completing here. */
static int prv_update(const struct pbl_display *disp, const struct pbl_display_buffer *buf,
                      uint16_t y0, uint16_t y1) {
  if (!s_initialized) {
    return -ENODEV;
  }
  prv_lock();
  /* A sleeping panel drops the frame; the wake sends the current one. */
  if (s_panel_asleep) {
    prv_unlock();
    return -EAGAIN;
  }
  prv_stream_rows(buf->data + (uint32_t)y0 * buf->pitch, buf->pitch, y0, y1);
  prv_unlock();

  pbl_display_complete(disp, s_spi2_failed ? -EIO : 0);
  return 0;
}

#ifdef CONFIG_APP_SCALING_DISPLAY_RES
/* RGB565 spread so one multiply weights all three channels: green moves to bits
 * 21-26, leaving five free bits above each channel for a weight up to 32. */
#define SPREAD_MASK 0x07E0F81Fu

static inline uint32_t prv_spread(uint8_t c) {
  const uint32_t px = s_lut[c];
  return (px | (px << 16)) & SPREAD_MASK;
}

//! Mix two spread pixels, w of 32 parts the first.
static inline uint32_t prv_mix(uint32_t a, uint32_t b, uint32_t w) {
  return (((a * w) + (b * (32u - w))) >> 5) & SPREAD_MASK;
}

//! Where a panel pixel falls in the source: the first pixel it covers and, of 32, how much of its
//! area that one has. step is source pixels per panel pixel, 16.16, at most one.
static inline uint32_t prv_cover(uint32_t i, uint32_t step, uint32_t inv_step, uint32_t *w) {
  const uint32_t start = i * step;
  const uint32_t first = start >> 16;
  const uint32_t boundary = (first + 1u) << 16;
  // Within one source pixel, or straddling into the next
  *w = (start + step <= boundary) ? 32u : (((boundary - start) * inv_step) >> 16);
  return first;
}

/* One panel line of the app, scaled from its framebuffer to panel pixels. Each
 * panel pixel is the average of the app pixels under it, weighted by area and
 * mixed in RGB565, so an edge is one panel pixel of an in-between colour rather
 * than a framebuffer pixel of one of 64. */
static void prv_app_line(uint16_t *out, const CompositorAppSource *src, uint32_t panel_w,
                         uint32_t step_x, uint32_t inv_x, const uint8_t *row_a,
                         const uint8_t *row_b, uint32_t wy) {
  const uint32_t last = (uint32_t)src->size.w - 1u;
  if (!src->smooth) {
    // Nearest: each panel pixel takes the app pixel under its centre, so edges stay hard
    for (uint32_t x = 0; x < panel_w; x++) {
      const uint32_t px = s_lut[row_a[(x * step_x + step_x / 2u) >> 16]];
      out[x] = (uint16_t)((px >> 8) | (px << 8));
    }
    return;
  }
  for (uint32_t x = 0; x < panel_w; x++) {
    uint32_t wx;
    const uint32_t x0 = prv_cover(x, step_x, inv_x, &wx);
    const uint32_t x1 = (x0 < last) ? x0 + 1u : x0;
    uint32_t c = prv_mix(prv_spread(row_a[x0]), prv_spread(row_a[x1]), wx);
    if (wy < 32u) {
      c = prv_mix(c, prv_mix(prv_spread(row_b[x0]), prv_spread(row_b[x1]), wx), wy);
    }
    const uint32_t px = (c | (c >> 16)) & 0xFFFFu;
    out[x] = (uint16_t)((px >> 8) | (px << 8)); // High byte first on the wire
  }
}

/* Rows y0..y1 with the app scaled at panel resolution inside its frame: the
 * panel lines it covers are built from the app framebuffer one by one, the
 * rest from the system framebuffer as usual. */
static void prv_stream_rows_app(const uint8_t *data, uint32_t pitch, uint16_t y0, uint16_t y1,
                                const CompositorAppSource *src, uint32_t *line_buf) {
  const GRect f = src->frame;
  const uint32_t panel_x = (uint32_t)f.origin.x * 2u, panel_w = (uint32_t)f.size.w * 2u;
  const uint32_t panel_y = (uint32_t)f.origin.y * 2u, panel_h = (uint32_t)f.size.h * 2u;
  const uint32_t step_x = ((uint32_t)src->size.w << 16) / panel_w;
  const uint32_t step_y = ((uint32_t)src->size.h << 16) / panel_h;
  const uint32_t inv_x = (32u << 16) / step_x, inv_y = (32u << 16) / step_y;
  uint16_t *const line16 = (uint16_t *)line_buf;

  for (uint32_t row = y0; row <= y1; row++, data += pitch) {
    for (int x = 0; x < PBL_DISPLAY_WIDTH; x++) {
      line_buf[x] = s_lut_x2[data[x]];
    }
    const uint32_t py0 = row * 2u;
    if ((py0 + 1u < panel_y) || (py0 >= panel_y + panel_h)) {
      prv_dma_write(line_buf, PBL_DISPLAY_WIDTH * 4u, 2);
    } else {
      for (uint32_t py = py0; py < py0 + 2u; py++) {
        if ((py >= panel_y) && (py < panel_y + panel_h)) {
          uint32_t wy = 32u;
          const uint32_t y_src = src->smooth ? prv_cover(py - panel_y, step_y, inv_y, &wy)
                                             : (((py - panel_y) * step_y + step_y / 2u) >> 16);
          const uint32_t y_next = (y_src + 1u < (uint32_t)src->size.h) ? y_src + 1u : y_src;
          prv_app_line(&line16[panel_x], src, panel_w, step_x, inv_x,
                       src->data + y_src * src->row_size, src->data + y_next * src->row_size, wy);
        }
        prv_dma_write(line_buf, PBL_DISPLAY_WIDTH * 4u, 1);
      }
    }
    if (s_spi2_failed) {
      break;
    }
  }
}
#endif

static void prv_stream_rows(const uint8_t *data, uint32_t pitch, uint16_t y0, uint16_t y1) {
  prv_spi2_ensure_clocked();

  /* No intermediate framebuffer. The C3 driver's warning applies here with
   * more force: a 205x251 staging buffer would be 51 KiB against a kernel
   * heap that has to fit in what is left of 512 KiB. */
  /* One expanded line of the visible block in RGB565, sent twice per
   * framebuffer row -- the vertical half of the 2x2 doubling. Held as words so
   * it is word-aligned for the FIFO copy and takes one store per pixel. */
  static uint32_t line_buf[PBL_DISPLAY_WIDTH];

  /* The rows are contiguous, so one window covers them. */
  prv_set_window(PANEL_VIS_DX, (uint16_t)(PANEL_VIS_DY + y0 * 2), PANEL_VIS_DX + PANEL_VIS_WIDTH - 1,
                 PANEL_VIS_DY + PANEL_VIS_HEIGHT - 1);
  prv_pixels_begin();

#ifdef CONFIG_APP_SCALING_DISPLAY_RES
  CompositorAppSource src;
  if (compositor_get_app_source(&src) && (src.frame.size.w > 0) && (src.frame.size.h > 0) &&
      (src.size.w <= src.frame.size.w * 2) && (src.size.h <= src.frame.size.h * 2)) {
    prv_stream_rows_app(data, pitch, y0, y1, &src, line_buf);
    prv_pixels_end();
    return;
  }
#endif

  for (uint32_t row = y0; row <= y1; row++, data += pitch) {
    for (int x = 0; x < PBL_DISPLAY_WIDTH; x++) {
      line_buf[x] = s_lut_x2[data[x]];
    }

    prv_dma_write(line_buf, sizeof(line_buf), 2);

    if (s_spi2_failed) {
      /* Abandon the frame rather than paying the backstop spin for every
       * chunk left in it; the next frame reconfigures. */
      break;
    }
  }

  prv_pixels_end();
}

void display_update_boot_frame(uint8_t *framebuffer) {
  if (!s_initialized) {
    return;
  }
  prv_spi2_ensure_clocked();
  prv_set_window(PANEL_VIS_DX, PANEL_VIS_DY, PANEL_VIS_DX + PANEL_VIS_WIDTH - 1,
                 PANEL_VIS_DY + PANEL_VIS_HEIGHT - 1);

  static uint8_t line_buf[PANEL_VIS_WIDTH * 2];
  prv_pixels_begin();
  for (int row = 0; row < PBL_DISPLAY_HEIGHT; row++) {
    const uint8_t *data = &framebuffer[row * PBL_DISPLAY_WIDTH];
    for (int x = 0; x < PBL_DISPLAY_WIDTH; x++) {
      const uint16_t px = s_lut[data[x]];
      const uint8_t hi = (uint8_t)(px >> 8);
      const uint8_t lo = (uint8_t)px;
      const int o = x * 4;
      line_buf[o] = hi;
      line_buf[o + 1] = lo;
      line_buf[o + 2] = hi;
      line_buf[o + 3] = lo;
    }
    prv_pixels_write(line_buf, sizeof(line_buf));
    prv_pixels_write(line_buf, sizeof(line_buf));
    if (s_spi2_failed) {
      break;
    }
  }
  prv_pixels_end();
}

static const struct pbl_display_ops s_ops = {
  .init = prv_init,
  .enable = prv_enable,
  .disable = prv_disable,
  .set_rotated = prv_set_rotated,
  .update = prv_update,
  .clear = prv_clear,
};

PBL_DISPLAY_STATE_DEFINE(pbl_display_co5300);
const struct pbl_display pbl_display_co5300 =
    PBL_DISPLAY_INIT(pbl_display_co5300, "display", &esp32c6_panel_rails, &s_ops,
                     PBL_DISPLAY_WIDTH, PBL_DISPLAY_HEIGHT, PBL_DISPLAY_FORMAT_ARGB2222, false);
PBL_DEVICE_REGISTER(pbl_display_co5300, &pbl_display_co5300.dev);
