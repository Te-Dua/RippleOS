/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * I2S0 master, GDMA rings and the ES8311 / ES7210 codecs of the Waveshare
 * ESP32-C6 AMOLED board.
 *
 * The codec register sequences are the ones in Espressif's esp_codec_dev,
 * reduced to this board: both chips are I2C slaves taking MCLK from the SoC,
 * 16 kHz, 16-bit, standard (Philips) framing, MCLK = 256 * fs.
 *
 * Transmit and receive run as two rings of AUDIO_I2S_BLOCK_FRAMES stereo
 * frames. Rather than take a GDMA interrupt, a 5 ms timer services every
 * block whose descriptor the DMA has handed back. That is slower to react
 * than an interrupt but needs no interrupt plumbing, and the rings are deep
 * enough to ride out the jitter.
 */

#include "esp32c6_sleep.h"
#include <pbl/drivers/audio_i2s/esp32c6_i2s.h>

#include "board/board.h"
#include <pbl/kernel/delay.h>
#include "pbl/kernel/mutex.h"
#include "pbl/services/new_timer/new_timer.h"
#include <pbl/drivers/i2c.h>
#include <pbl/logging/logging.h>
#include "system/passert.h"

#include "esp32c6_regs.h"

#include <string.h>

PBL_LOG_MODULE_DEFINE(audio_i2s, CONFIG_DRIVER_SPEAKER_LOG_LEVEL);

/* ── Board wiring ─────────────────────────────────────────────────── */

#define PIN_MCLK 19
#define PIN_BCLK 20
#define PIN_DIN  21  /* codec -> SoC */
#define PIN_WS   22
#define PIN_DOUT 23  /* SoC -> codec */
#define PIN_PA    6  /* speaker amplifier enable */

extern const struct pbl_i2c_dev *const I2C_ES8311;
extern const struct pbl_i2c_dev *const I2C_ES7210;

/* GPIO matrix signal indices (esp-hal esp32c6 gpio.toml). */
#define SIG_I2S_MCLK_OUT 12
#define SIG_I2SO_BCK_OUT 13
#define SIG_I2SO_WS_OUT  14
#define SIG_I2SO_SD_OUT  15
#define SIG_I2SI_SD_IN   15

#define GPIO_OUT_W1TS        ESP32C6_REG32(ESP32C6_GPIO_BASE + 0x0008)
#define GPIO_OUT_W1TC        ESP32C6_REG32(ESP32C6_GPIO_BASE + 0x000C)
#define GPIO_ENABLE_W1TS     ESP32C6_REG32(ESP32C6_GPIO_BASE + 0x0024)
#define GPIO_FUNC_IN_SEL(s)  ESP32C6_REG32(ESP32C6_GPIO_BASE + 0x0154 + (s) * 4)
#define GPIO_FUNC_OUT_SEL(n) ESP32C6_REG32(ESP32C6_GPIO_BASE + 0x0554 + (n) * 4)
#define IO_MUX_GPIO(n)       ESP32C6_REG32(ESP32C6_IO_MUX_BASE + 0x0004 + (n) * 4)
#define IO_MUX_MCU_SEL_S     12
#define IO_MUX_MCU_SEL_MASK  (0x7u << IO_MUX_MCU_SEL_S)
#define IO_MUX_MCU_SEL_GPIO  (1u << IO_MUX_MCU_SEL_S)
#define IO_MUX_FUN_IE        (1u << 9)
#define GPIO_IN_SEL_MATRIX   (1u << 7)  /* SIG_IN_SEL; bit 6 inverts */

/* ── I2S0 and PCR clocking ────────────────────────────────────────── */

#define I2S_BASE 0x6000C000u
#define I2S_REG(off) ESP32C6_REG32(I2S_BASE + (off))
#define I2S_RX_CONF       I2S_REG(0x20)
#define I2S_TX_CONF       I2S_REG(0x24)
#define I2S_RX_CONF1      I2S_REG(0x28)
#define I2S_TX_CONF1      I2S_REG(0x2C)
#define I2S_RX_TDM_CTRL   I2S_REG(0x50)
#define I2S_TX_TDM_CTRL   I2S_REG(0x54)
#define I2S_RXEOF_NUM     I2S_REG(0x64)

#define I2S_CONF_RESET      (1u << 0)
#define I2S_CONF_FIFO_RESET (1u << 1)
#define I2S_CONF_START      (1u << 2)
#define I2S_CONF_SLAVE      (1u << 3)
#define I2S_CONF_UPDATE     (1u << 8)
#define I2S_CONF_TDM_EN     (1u << 19)
#define I2S_TX_SIG_LOOPBACK (1u << 27)

#define PCR(off) ESP32C6_REG32(ESP32C6_PCR_BASE + (off))
#define PCR_I2S_CONF            PCR(0x6C)
#define PCR_I2S_TX_CLKM_CONF    PCR(0x70)
#define PCR_I2S_TX_CLKM_DIV     PCR(0x74)
#define PCR_I2S_RX_CLKM_CONF    PCR(0x78)
#define PCR_I2S_RX_CLKM_DIV     PCR(0x7C)
#define PCR_GDMA_CONF           PCR(0xBC)

#define PCR_I2S_CLK_EN      (1u << 0)
#define PCR_I2S_RST_EN      (1u << 1)
#define PCR_CLKM_DIV_NUM_S  12
#define PCR_CLKM_SEL_S      20
#define PCR_CLKM_SEL_PLL160 2u
#define PCR_CLKM_EN         (1u << 22)
#define PCR_MCLK_SEL_RX     (1u << 23)

/* 160 MHz / 39.0625 = 4.096 MHz = 256 * 16 kHz. The fractional part is
 * numerator/denominator = 1/16, which the divider encodes as x = 15, y = 0,
 * z = 1, yn1 = 0. */
#define MCLK_DIV_INT 39u
#define MCLK_DIV_X   15u
#define MCLK_DIV_Y   0u
#define MCLK_DIV_Z   1u
#define MCLK_DIV_YN1 0u

#define BCLK_DIV      8u   /* MCLK / BCLK = 4.096 MHz / 512 kHz */
#define SLOT_BITS     16u

/* ── GDMA ─────────────────────────────────────────────────────────── */

#define GDMA_REG(off) ESP32C6_REG32(ESP32C6_GDMA_BASE + (off))
#define GDMA_PERI_I2S0 3u

/* Channel 1 transmits, channel 2 receives. */
#define GDMA_OUT_CONF0_CH1   GDMA_REG(0x190)
#define GDMA_OUT_CONF1_CH1   GDMA_REG(0x194)
#define GDMA_OUT_LINK_CH1    GDMA_REG(0x1A0)
#define GDMA_OUT_PERI_SEL_CH1 GDMA_REG(0x1C0)
#define GDMA_OUT_INT_CLR_CH1 GDMA_REG(0x4C)
#define GDMA_IN_CONF0_CH2    GDMA_REG(0x1F0)
#define GDMA_IN_CONF1_CH2    GDMA_REG(0x1F4)
#define GDMA_IN_LINK_CH2     GDMA_REG(0x200)
#define GDMA_IN_PERI_SEL_CH2 GDMA_REG(0x220)
#define GDMA_IN_INT_CLR_CH2  GDMA_REG(0x2C)

#define GDMA_RST             (1u << 0)
#define GDMA_OUT_AUTO_WRBACK (1u << 2)
#define GDMA_OUTLINK_START   (1u << 21)
#define GDMA_OUTLINK_STOP    (1u << 20)
#define GDMA_INLINK_START    (1u << 22)
#define GDMA_INLINK_STOP     (1u << 21)
#define GDMA_LINK_ADDR_MASK  0x000FFFFFu
#define PCR_GDMA_CLK_EN      (1u << 0)
#define PCR_GDMA_RST_EN      (1u << 1)

typedef struct {
  volatile uint32_t dw0;  /* size[11:0], length[23:12], suc_eof[30], owner[31] */
  void *buffer;
  void *next;
} GdmaDesc;

#define DESC_OWNER_DMA (1u << 31)

#define BLOCK_BYTES  (AUDIO_I2S_BLOCK_FRAMES * 2u * sizeof(int16_t))
#define RING_BLOCKS  6u
#define POLL_MS      5u

static int16_t s_tx_buf[RING_BLOCKS][AUDIO_I2S_BLOCK_FRAMES * 2] __attribute__((aligned(4)));
static int16_t s_rx_buf[RING_BLOCKS][AUDIO_I2S_BLOCK_FRAMES * 2] __attribute__((aligned(4)));
static GdmaDesc s_tx_desc[RING_BLOCKS] __attribute__((aligned(4)));
static GdmaDesc s_rx_desc[RING_BLOCKS] __attribute__((aligned(4)));

static PBL_MUTEX_DEFINE(s_lock);
static TimerID s_timer = TIMER_INVALID_ID;
static unsigned s_dirs;
static bool s_running;
static unsigned s_tx_done;
static unsigned s_rx_done;
static AudioI2STxHook s_tx_hook;
static void *s_tx_ctx;
static AudioI2SRxHook s_rx_hook;
static void *s_rx_ctx;
static int s_volume = 70;
static int s_mic_gain_db = 30;

/* ── Codec access ─────────────────────────────────────────────────── */

static bool prv_wr(const struct pbl_i2c_dev *port, uint8_t reg, uint8_t val) {
  return (pbl_i2c_write_register(port, reg, val) == 0);
}

static uint8_t prv_rd(const struct pbl_i2c_dev *port, uint8_t reg) {
  uint8_t v = 0;
  (void)pbl_i2c_read_register(port, reg, &v);
  return v;
}

static void prv_update(const struct pbl_i2c_dev *port, uint8_t reg, uint8_t mask, uint8_t val) {
  prv_wr(port, reg, (prv_rd(port, reg) & ~mask) | (val & mask));
}

/* ES8311 registers. */
#define ES8311_RESET        0x00
#define ES8311_CLK1         0x01
#define ES8311_CLK2         0x02
#define ES8311_CLK3         0x03
#define ES8311_CLK4         0x04
#define ES8311_CLK5         0x05
#define ES8311_CLK6         0x06
#define ES8311_CLK7         0x07
#define ES8311_CLK8         0x08
#define ES8311_SDPIN        0x09
#define ES8311_SDPOUT       0x0A
#define ES8311_SYS0B        0x0B
#define ES8311_SYS0C        0x0C
#define ES8311_SYS0D        0x0D
#define ES8311_SYS0E        0x0E
#define ES8311_SYS10        0x10
#define ES8311_SYS11        0x11
#define ES8311_SYS12        0x12
#define ES8311_SYS13        0x13
#define ES8311_SYS14        0x14
#define ES8311_ADC15        0x15
#define ES8311_ADC16        0x16
#define ES8311_ADC17        0x17
#define ES8311_ADC1B        0x1B
#define ES8311_ADC1C        0x1C
#define ES8311_DAC31        0x31
#define ES8311_DAC32        0x32
#define ES8311_DAC37        0x37
#define ES8311_GPIO44       0x44
#define ES8311_GP45         0x45

static bool prv_es8311_open(void) {
  const struct pbl_i2c_dev *p = I2C_ES8311;

  /* No chip id check: the id registers differ between silicon revisions, and
   * an unanswered write is what tells us the codec is absent. */
  bool ok = prv_wr(p, ES8311_SYS0D, 0xFA);
  prv_wr(p, ES8311_GPIO44, 0x08);
  prv_wr(p, ES8311_GPIO44, 0x08);  /* the first write sometimes fails */
  prv_wr(p, ES8311_CLK1, 0x30);
  prv_wr(p, ES8311_CLK2, 0x00);
  prv_wr(p, ES8311_CLK3, 0x10);
  prv_wr(p, ES8311_ADC16, 0x24);
  prv_wr(p, ES8311_CLK4, 0x10);
  prv_wr(p, ES8311_CLK5, 0x00);
  prv_wr(p, ES8311_SYS0B, 0x00);
  prv_wr(p, ES8311_SYS0C, 0x00);
  prv_wr(p, ES8311_SYS10, 0x1F);
  prv_wr(p, ES8311_SYS11, 0x7F);
  prv_wr(p, ES8311_RESET, 0x80);
  prv_update(p, ES8311_RESET, 0x40, 0x00);  /* slave */
  prv_wr(p, ES8311_CLK1, 0x3F);             /* MCLK from the pin */
  prv_update(p, ES8311_CLK6, 0x20, 0x00);
  prv_wr(p, ES8311_SYS13, 0x10);
  prv_wr(p, ES8311_ADC1B, 0x0A);
  prv_wr(p, ES8311_ADC1C, 0x6A);
  prv_wr(p, ES8311_GPIO44, 0x08);

  /* 16 kHz, MCLK 4.096 MHz: the coefficient row is pre_div 1, pre_multi 1,
   * adc/dac_div 1, single speed, lrck 0x00ff, bclk_div 4, osr 0x10 / 0x20. */
  prv_update(p, ES8311_CLK2, 0xF8, 0x00);
  prv_wr(p, ES8311_CLK5, 0x00);
  prv_update(p, ES8311_CLK3, 0x7F, 0x10);
  prv_update(p, ES8311_CLK4, 0x7F, 0x20);
  prv_update(p, ES8311_CLK7, 0x3F, 0x00);
  prv_wr(p, ES8311_CLK8, 0xFF);
  prv_update(p, ES8311_CLK6, 0x1F, 0x03);

  /* I2S framing, 16 bits. */
  prv_update(p, ES8311_SDPIN, 0x1F, 0x0C);
  prv_update(p, ES8311_SDPOUT, 0x1F, 0x0C);
  return ok;
}

static void prv_es8311_set_volume(int volume) {
  /* 0 dB is 0xBF, steps of 0.5 dB. Spend the range on -45..-18 dB: above that
   * the speaker and amplifier distort audibly, while the I2S data and the
   * codec are bit-exact. */
  const uint8_t reg = (volume <= 0) ? 0x00 : (uint8_t)(0x65 + (volume * 0x36) / 100);
  prv_wr(I2C_ES8311, ES8311_DAC32, reg);
}

static void prv_es8311_start(void) {
  const struct pbl_i2c_dev *p = I2C_ES8311;
  prv_wr(p, ES8311_RESET, 0x80);  /* slave, powered */
  prv_wr(p, ES8311_CLK1, 0x3F);
  prv_update(p, ES8311_SDPIN, 0x40, 0x00);
  prv_update(p, ES8311_SDPOUT, 0x40, 0x00);
  prv_wr(p, ES8311_ADC17, 0xBF);
  prv_wr(p, ES8311_SYS0E, 0x02);
  prv_wr(p, ES8311_SYS12, 0x00);
  prv_wr(p, ES8311_SYS14, 0x1A);
  prv_update(p, ES8311_SYS14, 0x40, 0x00);  /* analogue mic */
  prv_wr(p, ES8311_SYS0D, 0x01);
  prv_wr(p, ES8311_ADC15, 0x40);
  prv_wr(p, ES8311_DAC37, 0x08);
  prv_wr(p, ES8311_GP45, 0x00);
  prv_update(p, ES8311_DAC31, 0x60, 0x00);  /* unmute */
}

static void prv_es8311_stop(void) {
  const struct pbl_i2c_dev *p = I2C_ES8311;
  prv_update(p, ES8311_DAC31, 0x60, 0x60);  /* mute */
  prv_wr(p, ES8311_DAC32, 0x00);
  prv_wr(p, ES8311_ADC17, 0x00);
  prv_wr(p, ES8311_SYS0E, 0xFF);
  prv_wr(p, ES8311_SYS12, 0x02);
  prv_wr(p, ES8311_SYS14, 0x00);
  prv_wr(p, ES8311_SYS0D, 0xFA);
  prv_wr(p, ES8311_ADC15, 0x00);
  prv_wr(p, ES8311_CLK2, 0x10);
  prv_wr(p, ES8311_RESET, 0x00);
  prv_wr(p, ES8311_RESET, 0x1F);
  prv_wr(p, ES8311_CLK1, 0x30);
  prv_wr(p, ES8311_CLK1, 0x00);
  prv_wr(p, ES8311_GP45, 0x00);
  prv_wr(p, ES8311_SYS0D, 0xFC);
  prv_wr(p, ES8311_CLK2, 0x00);
}

/* ES7210 registers. */
#define ES7210_RESET     0x00
#define ES7210_CLOCK_OFF 0x01
#define ES7210_MAINCLK   0x02
#define ES7210_MASTER    0x03
#define ES7210_PWRDOWN   0x06
#define ES7210_OSR       0x07
#define ES7210_MODE      0x08
#define ES7210_TIME0     0x09
#define ES7210_TIME1     0x0A
#define ES7210_SDP1      0x11
#define ES7210_SDP2      0x12
#define ES7210_HPF34_2   0x20
#define ES7210_HPF34_1   0x21
#define ES7210_HPF12_1   0x22
#define ES7210_HPF12_2   0x23
#define ES7210_ANALOG    0x40
#define ES7210_BIAS12    0x41
#define ES7210_BIAS34    0x42
#define ES7210_GAIN1     0x43
#define ES7210_GAIN2     0x44
#define ES7210_PWR1      0x47
#define ES7210_PWR2      0x48
#define ES7210_PWR3      0x49
#define ES7210_PWR4      0x4A
#define ES7210_PWR12     0x4B
#define ES7210_PWR34     0x4C

static uint8_t prv_es7210_gain(int db) {
  if (db < 0) {
    db = 0;
  }
  if (db > 33) {
    return (db >= 37) ? 14 : 13;  /* 37.5 dB, 34.5 dB */
  }
  return (uint8_t)(db / 3);
}

static bool prv_es7210_open(void) {
  const struct pbl_i2c_dev *p = I2C_ES7210;

  bool ok = prv_wr(p, ES7210_RESET, 0xFF);
  prv_wr(p, ES7210_RESET, 0x41);
  prv_wr(p, ES7210_CLOCK_OFF, 0x3F);
  prv_wr(p, ES7210_TIME0, 0x30);
  prv_wr(p, ES7210_TIME1, 0x30);
  prv_wr(p, ES7210_HPF12_2, 0x2A);
  prv_wr(p, ES7210_HPF12_1, 0x0A);
  prv_wr(p, ES7210_HPF34_2, 0x0A);
  prv_wr(p, ES7210_HPF34_1, 0x2A);
  prv_update(p, ES7210_MODE, 0x01, 0x00);  /* slave */
  prv_wr(p, ES7210_ANALOG, 0x43);
  prv_wr(p, ES7210_BIAS12, 0x70);
  prv_wr(p, ES7210_BIAS34, 0x70);
  prv_wr(p, ES7210_OSR, 0x20);
  prv_wr(p, ES7210_MAINCLK, 0xC1);
  return ok;
}

static void prv_es7210_set_gain(int db) {
  const struct pbl_i2c_dev *p = I2C_ES7210;
  const uint8_t g = prv_es7210_gain(db);
  prv_update(p, ES7210_GAIN1, 0x1F, 0x10 | g);
  prv_update(p, ES7210_GAIN2, 0x1F, 0x10 | g);
}

static void prv_es7210_start(void) {
  const struct pbl_i2c_dev *p = I2C_ES7210;

  /* 16-bit I2S, two slots (MIC1 and MIC2); no TDM. */
  prv_update(p, ES7210_SDP1, 0xFF, 0x60);

  prv_wr(p, ES7210_CLOCK_OFF, 0x00);
  prv_wr(p, ES7210_PWRDOWN, 0x00);
  prv_wr(p, ES7210_ANALOG, 0x43);
  prv_wr(p, ES7210_PWR1, 0x08);
  prv_wr(p, ES7210_PWR2, 0x08);
  prv_wr(p, ES7210_PWR3, 0x08);
  prv_wr(p, ES7210_PWR4, 0x08);

  /* Enable MIC1 and MIC2 only. */
  prv_update(p, ES7210_GAIN1, 0x10, 0x00);
  prv_update(p, ES7210_GAIN2, 0x10, 0x00);
  prv_wr(p, ES7210_PWR12, 0xFF);
  prv_wr(p, ES7210_PWR34, 0xFF);
  prv_update(p, ES7210_CLOCK_OFF, 0x0B, 0x00);
  prv_wr(p, ES7210_PWR12, 0x00);
  prv_es7210_set_gain(s_mic_gain_db);
  prv_wr(p, ES7210_SDP2, 0x00);
  prv_wr(p, ES7210_ANALOG, 0x43);
  prv_wr(p, ES7210_RESET, 0x71);
  prv_wr(p, ES7210_RESET, 0x41);
}

static void prv_es7210_stop(void) {
  const struct pbl_i2c_dev *p = I2C_ES7210;
  prv_wr(p, ES7210_PWR1, 0xFF);
  prv_wr(p, ES7210_PWR2, 0xFF);
  prv_wr(p, ES7210_PWR3, 0xFF);
  prv_wr(p, ES7210_PWR4, 0xFF);
  prv_wr(p, ES7210_PWR12, 0xFF);
  prv_wr(p, ES7210_PWR34, 0xFF);
  prv_wr(p, ES7210_ANALOG, 0xC0);
  prv_wr(p, ES7210_CLOCK_OFF, 0x7F);
  prv_wr(p, ES7210_PWRDOWN, 0x07);
}

/* ── Pins and clocks ──────────────────────────────────────────────── */

static void prv_pin_out(unsigned pin, unsigned signal) {
  uint32_t mux = IO_MUX_GPIO(pin);
  mux = (mux & ~IO_MUX_MCU_SEL_MASK) | IO_MUX_MCU_SEL_GPIO;
  IO_MUX_GPIO(pin) = mux;
  GPIO_FUNC_OUT_SEL(pin) = signal;
  GPIO_ENABLE_W1TS = 1u << pin;
}

static void prv_pin_in(unsigned pin, unsigned signal) {
  uint32_t mux = IO_MUX_GPIO(pin);
  mux = (mux & ~IO_MUX_MCU_SEL_MASK) | IO_MUX_MCU_SEL_GPIO | IO_MUX_FUN_IE;
  IO_MUX_GPIO(pin) = mux;
  GPIO_FUNC_IN_SEL(signal) = GPIO_IN_SEL_MATRIX | pin;
}

static void prv_pa(bool on) {
  const uint32_t bit = 1u << PIN_PA;
  uint32_t mux = IO_MUX_GPIO(PIN_PA);
  IO_MUX_GPIO(PIN_PA) = (mux & ~IO_MUX_MCU_SEL_MASK) | IO_MUX_MCU_SEL_GPIO;
  GPIO_FUNC_OUT_SEL(PIN_PA) = 0x80;  /* plain GPIO output */
  GPIO_ENABLE_W1TS = bit;
  if (on) {
    GPIO_OUT_W1TS = bit;
  } else {
    GPIO_OUT_W1TC = bit;
  }
}

static void prv_pcr_clock_config(volatile uint32_t *conf, volatile uint32_t *div) {
  *div = (MCLK_DIV_YN1 << 27) | (MCLK_DIV_X << 18) | (MCLK_DIV_Y << 9) | MCLK_DIV_Z;
  *conf = (MCLK_DIV_INT << PCR_CLKM_DIV_NUM_S) | (PCR_CLKM_SEL_PLL160 << PCR_CLKM_SEL_S) |
          PCR_CLKM_EN;
}

static void prv_i2s_configure(void) {
  PCR_I2S_CONF |= PCR_I2S_CLK_EN;
  PCR_I2S_CONF |= PCR_I2S_RST_EN;
  PCR_I2S_CONF &= ~PCR_I2S_RST_EN;

  /* MCLK follows the transmit clock; receive is clocked identically and
   * runs as a slave of the transmitter's BCLK and WS. */
  prv_pcr_clock_config(&PCR_I2S_TX_CLKM_CONF, &PCR_I2S_TX_CLKM_DIV);
  prv_pcr_clock_config(&PCR_I2S_RX_CLKM_CONF, &PCR_I2S_RX_CLKM_DIV);
  PCR_I2S_RX_CLKM_CONF &= ~PCR_MCLK_SEL_RX;

  /* Per-direction: master, Philips framing (MSB shifted by one), 16-bit data
   * in 16-bit slots, WS as wide as one slot. */
  const uint32_t conf1 = ((SLOT_BITS - 1u) << 0) |            /* ws width */
                         ((BCLK_DIV - 1u) << 7) |             /* bck div */
                         ((SLOT_BITS - 1u) << 13) |           /* data bits */
                         ((SLOT_BITS - 1u) << 18) |           /* half sample */
                         ((SLOT_BITS - 1u) << 24) |           /* slot bits */
                         (1u << 29);                          /* msb shift */
  I2S_TX_CONF1 = conf1;
  I2S_RX_CONF1 = conf1;

  /* Two slots, both active. */
  I2S_TX_TDM_CTRL = (1u << 16) | 0x3u;
  I2S_RX_TDM_CTRL = (1u << 16) | 0x3u;

  /* Read-modify-write: the registers come out of reset with PCM_BYPASS set
   * and the A-law / mu-law compander otherwise left on, which turns every
   * sample into a 13-bit companded one -- audible as noise on playback and as
   * values quantised to a few levels on capture. Storing a whole new value
   * clears that default.
   *
   * This part carries standard framing on the TDM engine, so TDM_EN is what
   * turns the serialiser on even for two slots. Full duplex: the second
   * channel is a slave of the first, taking its BCLK and WS through the
   * loopback; a master receiver samples garbage. */
  I2S_TX_CONF |= I2S_TX_SIG_LOOPBACK | I2S_CONF_TDM_EN;
  I2S_RX_CONF |= I2S_CONF_TDM_EN | I2S_CONF_SLAVE;
  I2S_TX_CONF |= I2S_CONF_RESET | I2S_CONF_FIFO_RESET;
  I2S_TX_CONF &= ~(I2S_CONF_RESET | I2S_CONF_FIFO_RESET);
  I2S_RX_CONF |= I2S_CONF_RESET | I2S_CONF_FIFO_RESET;
  I2S_RX_CONF &= ~(I2S_CONF_RESET | I2S_CONF_FIFO_RESET);

  I2S_RXEOF_NUM = BLOCK_BYTES;
}

/* ── Rings ────────────────────────────────────────────────────────── */

#define TX_DW0 ((BLOCK_BYTES & 0xFFFu) | ((BLOCK_BYTES & 0xFFFu) << 12) | (1u << 30) | \
                DESC_OWNER_DMA)
#define RX_DW0 ((BLOCK_BYTES & 0xFFFu) | DESC_OWNER_DMA)

static void prv_rings_init(void) {
  memset(s_tx_buf, 0, sizeof(s_tx_buf));
  memset(s_rx_buf, 0, sizeof(s_rx_buf));
  for (unsigned i = 0; i < RING_BLOCKS; i++) {
    const unsigned n = (i + 1u) % RING_BLOCKS;
    s_tx_desc[i].dw0 = TX_DW0;
    s_tx_desc[i].buffer = s_tx_buf[i];
    s_tx_desc[i].next = &s_tx_desc[n];
    s_rx_desc[i].dw0 = RX_DW0;
    s_rx_desc[i].buffer = s_rx_buf[i];
    s_rx_desc[i].next = &s_rx_desc[n];
  }
  s_tx_done = 0;
  s_rx_done = 0;
}

static void prv_dma_start(void) {
  PCR_GDMA_CONF = (PCR_GDMA_CONF | PCR_GDMA_CLK_EN) & ~PCR_GDMA_RST_EN;

  GDMA_OUT_CONF0_CH1 |= GDMA_RST;
  GDMA_OUT_CONF0_CH1 &= ~GDMA_RST;
  /* Hand each descriptor back (owner cleared) once its block has been sent;
   * that, not the descriptor pointer, is what says a block may be refilled. */
  GDMA_OUT_CONF0_CH1 |= GDMA_OUT_AUTO_WRBACK;
  GDMA_OUT_PERI_SEL_CH1 = GDMA_PERI_I2S0;
  GDMA_OUT_INT_CLR_CH1 = 0xFFu;
  GDMA_OUT_LINK_CH1 =
      ((uint32_t)(uintptr_t)&s_tx_desc[0] & GDMA_LINK_ADDR_MASK) | GDMA_OUTLINK_START;

  GDMA_IN_CONF0_CH2 |= GDMA_RST;
  GDMA_IN_CONF0_CH2 &= ~GDMA_RST;
  GDMA_IN_PERI_SEL_CH2 = GDMA_PERI_I2S0;
  GDMA_IN_INT_CLR_CH2 = 0xFFu;
  GDMA_IN_LINK_CH2 =
      ((uint32_t)(uintptr_t)&s_rx_desc[0] & GDMA_LINK_ADDR_MASK) | GDMA_INLINK_START;
}

static void prv_dma_stop(void) {
  GDMA_OUT_LINK_CH1 = GDMA_OUTLINK_STOP;
  GDMA_IN_LINK_CH2 = GDMA_INLINK_STOP;
}

static void prv_i2s_run(bool run) {
  if (run) {
    I2S_TX_CONF |= I2S_CONF_UPDATE;
    I2S_RX_CONF |= I2S_CONF_UPDATE;
    while ((I2S_TX_CONF | I2S_RX_CONF) & I2S_CONF_UPDATE) {
    }
    I2S_RX_CONF |= I2S_CONF_START;
    I2S_TX_CONF |= I2S_CONF_START;
  } else {
    I2S_TX_CONF &= ~I2S_CONF_START;
    I2S_RX_CONF &= ~I2S_CONF_START;
  }
}

//! Refill exactly the blocks the DMA has handed back, in ring order.
//!
//! The DMA clears a descriptor's owner bit once it has sent (transmit) or
//! filled (receive) that block; the block is serviced and the bit set again.
//! An earlier version instead inferred progress from the current-descriptor
//! register, which runs ahead of what is being played: the refill then wrote
//! the block about to be played, splicing fresh data onto stale data once per
//! block -- a 100 Hz buzz under every note, with the data itself clean.
static void prv_service(void) {
  for (unsigned n = 0; n < RING_BLOCKS; n++) {
    GdmaDesc *d = &s_tx_desc[s_tx_done];
    if (d->dw0 & DESC_OWNER_DMA) {
      break;
    }
    int16_t *blk = s_tx_buf[s_tx_done];
    if (s_tx_hook) {
      s_tx_hook(blk, s_tx_ctx);
    } else {
      memset(blk, 0, BLOCK_BYTES);
    }
    __asm volatile("fence" ::: "memory");
    d->dw0 = TX_DW0;
    s_tx_done = (s_tx_done + 1u) % RING_BLOCKS;
  }

  for (unsigned n = 0; n < RING_BLOCKS; n++) {
    GdmaDesc *d = &s_rx_desc[s_rx_done];
    if (d->dw0 & DESC_OWNER_DMA) {
      break;
    }
    if (s_rx_hook) {
      s_rx_hook(s_rx_buf[s_rx_done], s_rx_ctx);
    }
    __asm volatile("fence" ::: "memory");
    d->dw0 = RX_DW0;
    s_rx_done = (s_rx_done + 1u) % RING_BLOCKS;
  }
}

static void prv_timer_cb(void *data) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (s_running) {
    prv_service();
  }
  pbl_mutex_unlock(&s_lock);
}

/* ── Public API ───────────────────────────────────────────────────── */

static bool prv_bring_up(void) {
  /* I2S runs on DMA interrupts, which cannot end a light sleep. */
  esp32c6_sleep_inhibit(Esp32c6SleepInhibitAudio, true);
  prv_pin_out(PIN_MCLK, SIG_I2S_MCLK_OUT);
  prv_pin_out(PIN_BCLK, SIG_I2SO_BCK_OUT);
  prv_pin_out(PIN_WS, SIG_I2SO_WS_OUT);
  prv_pin_out(PIN_DOUT, SIG_I2SO_SD_OUT);
  prv_pin_in(PIN_DIN, SIG_I2SI_SD_IN);

  prv_rings_init();
  prv_i2s_configure();
  prv_dma_start();
  prv_i2s_run(true);

  /* The codecs want MCLK before they are configured, so this comes last. */
  pbl_i2c_use(I2C_ES8311);
  const bool dac = prv_es8311_open();
  pbl_i2c_release(I2C_ES8311);
  pbl_i2c_use(I2C_ES7210);
  const bool adc = prv_es7210_open();
  pbl_i2c_release(I2C_ES7210);
  PBL_LOG_INFO("codecs: ES8311 %s, ES7210 %s", dac ? "ok" : "no answer", adc ? "ok" : "no answer");

  if (s_timer == TIMER_INVALID_ID) {
    s_timer = new_timer_create();
    PBL_ASSERTN(s_timer != TIMER_INVALID_ID);
  }
  s_running = true;
  return dac || adc;
}

static void prv_tear_down(void) {
  esp32c6_sleep_inhibit(Esp32c6SleepInhibitAudio, false);
  s_running = false;
  prv_i2s_run(false);
  prv_dma_stop();
  PCR_I2S_TX_CLKM_CONF &= ~PCR_CLKM_EN;
  PCR_I2S_RX_CLKM_CONF &= ~PCR_CLKM_EN;
}

bool audio_i2s_start(AudioI2SDir dir, void *hook, void *context) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  bool ok = true;

  if (dir == AudioI2SDirTx) {
    s_tx_hook = (AudioI2STxHook)hook;
    s_tx_ctx = context;
  } else {
    s_rx_hook = (AudioI2SRxHook)hook;
    s_rx_ctx = context;
  }

  if (s_dirs == 0) {
    ok = prv_bring_up();
  }

  if ((s_dirs & dir) == 0) {
    if (dir == AudioI2SDirTx) {
      pbl_i2c_use(I2C_ES8311);
      prv_es8311_start();
      prv_es8311_set_volume(s_volume);
      pbl_i2c_release(I2C_ES8311);
      prv_pa(true);
    } else {
      pbl_i2c_use(I2C_ES7210);
      prv_es7210_start();
      pbl_i2c_release(I2C_ES7210);
    }
    s_dirs |= dir;
  }

  if (s_dirs == (unsigned)dir) {
    new_timer_start(s_timer, POLL_MS, prv_timer_cb, NULL, TIMER_START_FLAG_REPEATING);
  }
  pbl_mutex_unlock(&s_lock);
  return ok;
}

void audio_i2s_stop(AudioI2SDir dir) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (s_dirs & dir) {
    if (dir == AudioI2SDirTx) {
      prv_pa(false);
      pbl_i2c_use(I2C_ES8311);
      prv_es8311_stop();
      pbl_i2c_release(I2C_ES8311);
      s_tx_hook = NULL;
    } else {
      pbl_i2c_use(I2C_ES7210);
      prv_es7210_stop();
      pbl_i2c_release(I2C_ES7210);
      s_rx_hook = NULL;
    }
    s_dirs &= ~(unsigned)dir;
    if (s_dirs == 0) {
      new_timer_stop(s_timer);
      prv_tear_down();
    }
  }
  pbl_mutex_unlock(&s_lock);
}

void audio_i2s_set_volume(int volume) {
  if (volume < 0) {
    volume = 0;
  }
  if (volume > 100) {
    volume = 100;
  }
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_volume = volume;
  if (s_dirs & AudioI2SDirTx) {
    pbl_i2c_use(I2C_ES8311);
    prv_es8311_set_volume(volume);
    pbl_i2c_release(I2C_ES8311);
  }
  pbl_mutex_unlock(&s_lock);
}

void audio_i2s_set_mic_gain(int db) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_mic_gain_db = db;
  if (s_dirs & AudioI2SDirRx) {
    pbl_i2c_use(I2C_ES7210);
    prv_es7210_set_gain(db);
    pbl_i2c_release(I2C_ES7210);
  }
  pbl_mutex_unlock(&s_lock);
}
