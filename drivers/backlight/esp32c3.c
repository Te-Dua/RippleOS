/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * ESP32-C3 backlight (ESP32-2424S012): LEDC low-speed channel 0 on GPIO3.
 *
 * The panel backlight used to be a plain GPIO held high from the moment the
 * launcher started -- full brightness, DC, for as long as the watch was on,
 * with backlight_set_brightness() going to a stub. It is the board's largest
 * continuous load, and this board's supply is marginal enough that load is
 * worth controlling.
 *
 * Driving it from LEDC gives the light service real control -- dimming and the
 * idle timeout both work through backlight_set_brightness().
 *
 * Not yet established on hardware: whether this panel's backlight actually
 * dims with PWM (if GPIO3 gates a constant-current LED driver rather than
 * switching the LEDs, duty may do nothing but full-off), and how much a
 * reduced duty helps the brownout resets. The long soaks that appeared to
 * show a benefit all ran before the clock bug below was found, with the duty
 * never reaching the pin -- so they measured the backlight off, not dimmed.
 *
 * The timer runs off XTAL rather than APB deliberately: APB doubles from 40 to
 * 80 MHz when launcher_main_loop() ramps the CPU to PLL, and sourcing the
 * backlight from it would shift the PWM frequency mid-boot.
 */

#include <pbl/drivers/backlight.h>
#include <pbl/drivers/backlight/esp32c3.h>

#include "board/board.h"

#include <stdbool.h>
#include <stdint.h>

#define REG32(addr) (*(volatile uint32_t *)(addr))

/* SYSTEM -- LEDC peripheral clock and reset. */
#define SYSTEM_PERIP_CLK_EN0 REG32(0x600C0000 + 0x0010)
#define SYSTEM_PERIP_RST_EN0 REG32(0x600C0000 + 0x0018)
#define SYSTEM_LEDC_BIT      (1u << 11)

/* GPIO matrix. func_out_sel_cfg is a per-pin array based at 0x554. */
#define GPIO_BASE                0x60004000
#define GPIO_ENABLE_W1TS         REG32(GPIO_BASE + 0x0024)
#define GPIO_FUNC_OUT_SEL_CFG(n) REG32(GPIO_BASE + 0x0554 + (n) * 4)
#define LEDC_LS_SIG_OUT0_IDX     45 /* soc/gpio_sig_map.h */

#define BACKLIGHT_GPIO 3

/* LEDC. Channel cluster is 0x14 bytes from 0x00, timer cluster 8 bytes from
 * 0xa0. Only channel 0 / timer 0 are used. */
#define LEDC_BASE        0x60019000
#define LEDC_CH0_CONF0   REG32(LEDC_BASE + 0x0000)
#define LEDC_CH0_HPOINT  REG32(LEDC_BASE + 0x0004)
#define LEDC_CH0_DUTY    REG32(LEDC_BASE + 0x0008)
#define LEDC_TIMER0_CONF REG32(LEDC_BASE + 0x00A0)
#define LEDC_CONF        REG32(LEDC_BASE + 0x00D0)

/* CH0_CONF0 */
#define LEDC_SIG_OUT_EN (1u << 2)
#define LEDC_IDLE_LV    (1u << 3)
#define LEDC_CH_PARA_UP (1u << 4)

/* TIMER0_CONF */
#define LEDC_DUTY_RES_SHIFT  0
#define LEDC_CLK_DIV_SHIFT   4
#define LEDC_TIMER_RST       (1u << 23)
#define LEDC_TIMER_PARA_UP   (1u << 25)

/* LEDC_CONF.apb_clk_sel: 1 = APB, 2 = RC_FAST, 3 = XTAL. */
#define LEDC_SLOW_CLK_XTAL 3u
#define LEDC_CLK_EN        (1u << 31)

/* 10-bit duty at ~5 kHz from the 40 MHz crystal. clk_div is Q10.8, so
 * 40e6 / (1024 * 7.8125) = 5 kHz exactly. Well above anything visible, and
 * slow enough that the LED driver has no trouble following it. */
#define LEDC_DUTY_RES  10u
#define LEDC_DUTY_MAX  ((1u << LEDC_DUTY_RES) - 1u)
#define LEDC_CLK_DIV_Q 2000u /* 7.8125 << 8 */

static void prv_hw_configure(void) {
  SYSTEM_PERIP_CLK_EN0 |= SYSTEM_LEDC_BIT;
  SYSTEM_PERIP_RST_EN0 &= ~SYSTEM_LEDC_BIT;

  LEDC_CONF = LEDC_CLK_EN | LEDC_SLOW_CLK_XTAL;

  LEDC_TIMER0_CONF = (LEDC_DUTY_RES << LEDC_DUTY_RES_SHIFT) |
                     (LEDC_CLK_DIV_Q << LEDC_CLK_DIV_SHIFT) | LEDC_TIMER_RST;
  LEDC_TIMER0_CONF &= ~LEDC_TIMER_RST;
  LEDC_TIMER0_CONF |= LEDC_TIMER_PARA_UP;

  /* timer_sel = 0, idle low so the backlight is dark rather than full-on
   * whenever the channel is disabled. */
  LEDC_CH0_HPOINT = 0;
  LEDC_CH0_CONF0 = LEDC_CH_PARA_UP;
}

static void prv_apply(uint8_t brightness) {
  uint32_t duty = ((uint32_t)brightness * LEDC_DUTY_MAX) / 100u;

  if (duty > LEDC_DUTY_MAX) {
    duty = LEDC_DUTY_MAX;
  }

  /* Something between backlight_init() and the first brightness change clears
   * our bit in SYSTEM_PERIP_CLK_EN0 -- it is gone by the time the launcher
   * brings the backlight up, and writes to the LEDC channel registers are
   * silently dropped while the peripheral is ungated. No firmware code does
   * it (every write to that register in-tree is read-modify-write), so it is
   * one of the prebuilt Espressif blobs the BLE bring-up pulls in, which runs
   * in between. Re-assert the clock and the timer setup rather than trusting
   * them to survive. */
  if ((SYSTEM_PERIP_CLK_EN0 & SYSTEM_LEDC_BIT) == 0u) {
    prv_hw_configure();
  }

  /* Full brightness drives the pin steady high instead of a 1023/1024 pulse
   * train: the panel's capacitive touch controller sits directly behind the
   * backlight, and a switching edge train is exactly the noise it rejects
   * touches on. Off likewise parks the pin low. Only the levels in between
   * actually switch. */
  if (duty == 0u) {
    LEDC_CH0_CONF0 = LEDC_CH_PARA_UP; /* sig_out_en=0, idle_lv=0 -> steady low */
  } else if (duty >= LEDC_DUTY_MAX) {
    LEDC_CH0_CONF0 = LEDC_IDLE_LV | LEDC_CH_PARA_UP; /* steady high */
  } else {
    /* The duty register carries four fractional bits we do not use. */
    LEDC_CH0_DUTY = duty << 4;
    LEDC_CH0_CONF0 = LEDC_SIG_OUT_EN | LEDC_CH_PARA_UP;
  }
}

static int prv_init(const struct pbl_backlight *bl) {
  prv_hw_configure();
  prv_apply(0);

  /* Drive the pin from the matrix rather than GPIO_OUT. */
  GPIO_FUNC_OUT_SEL_CFG(BACKLIGHT_GPIO) = LEDC_LS_SIG_OUT0_IDX;
  GPIO_ENABLE_W1TS = (1u << BACKLIGHT_GPIO);
  return 0;
}

static int prv_set_brightness(const struct pbl_backlight *bl, uint8_t brightness) {
  prv_apply(brightness);
  return 0;
}

static int prv_refresh(const struct pbl_backlight *bl) {
  if (bl->state->brightness != 0u) {
    prv_apply(bl->state->brightness);
  }
  return 0;
}

/* Continuous control: the duty register holds ten bits over a 0-100 input, so
 * no two brightness values collapse onto the same output, and the default
 * level mapping applies. */
static const struct pbl_backlight_ops s_ops = {
  .init = prv_init,
  .set_brightness = prv_set_brightness,
  .refresh = prv_refresh,
};

PBL_BACKLIGHT_STATE_DEFINE(pbl_backlight_esp32c3);
const struct pbl_backlight pbl_backlight_esp32c3 =
    PBL_BACKLIGHT_INIT(pbl_backlight_esp32c3, "backlight", nullptr, &s_ops);
PBL_DEVICE_REGISTER(pbl_backlight_esp32c3, &pbl_backlight_esp32c3.dev);
