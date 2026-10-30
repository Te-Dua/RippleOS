/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * The Waveshare ESP32-C6 AMOLED board's two physical buttons, alongside the
 * touch gestures: BOOT (GPIO9) is Select and PWR is Back.
 *
 * PWR is not a GPIO. It is the AXP2101's PWRON input, so its edges are read
 * from the PMU over I2C; the PMU's own long-press power-off is left alone.
 * Both are read from one timer, which only runs fast while a button is down:
 * BOOT every tick with a two-sample debounce, PWR every fifth tick, since each
 * read is a transaction on the bus touch shares. With both up, BOOT's edge
 * interrupt restarts the fast poll, and PWR -- whose edges the PMU latches --
 * is read at a slow rate so the CPU is not woken 50 times a second for
 * nothing; slower still with the screen dark, where each wake ends a light
 * sleep and a press only has to light the screen. Real down and up events let holds, long presses and repeats work,
 * which touch's instant press-and-release cannot do.
 */

#include <pbl/drivers/button.h>
#include <pbl/drivers/debounced_button.h>
#include <pbl/drivers/exti.h>

#include "board/board.h"
#include <pbl/drivers/battery/axp2101.h>
#include <pbl/drivers/gpio.h>
#include "kernel/events.h"
#include "pbl/services/light.h"
#include "pbl/services/new_timer/new_timer.h"
#include "system/passert.h"

#include <stdlib.h>

#define POLL_MS 20
#define PWRKEY_POLL_TICKS 5
#define IDLE_POLL_MS 100
#define DARK_POLL_MS 500

#define BOOT_BUTTON BUTTON_ID_SELECT
#define PWR_BUTTON BUTTON_ID_BACK

static TimerID s_poll_timer = TIMER_INVALID_ID;
static uint8_t s_state;
static bool s_boot_last;
static bool s_pwrkey_ok;
static unsigned s_ticks;
static bool s_fast;
static uint32_t s_period_ms;

static bool prv_boot_raw(void) {
  const ButtonConfig *cfg = &BOARD_CONFIG_BUTTON.buttons[BOOT_BUTTON];
  const InputConfig in = { .gpio = cfg->port, .gpio_pin = cfg->pin };
  const bool level = gpio_input_read(&in);
  return cfg->active_high ? level : !level;
}

static void prv_set(ButtonId id, bool pressed) {
  if ((bool)((s_state >> id) & 1u) == pressed) {
    return;
  }
  s_state ^= (uint8_t)(1u << id);
  PebbleEvent e = {
    .type = pressed ? PEBBLE_BUTTON_DOWN_EVENT : PEBBLE_BUTTON_UP_EVENT,
    .button.button_id = id,
  };
  event_put(&e);
}

static ExtiConfig prv_boot_exti(void) {
  const ButtonConfig *cfg = &BOARD_CONFIG_BUTTON.buttons[BOOT_BUTTON];
  return (ExtiConfig){ .gpio_pin = cfg->pin, .pull = cfg->pull };
}

static void prv_poll(void *unused);

static void prv_set_period(uint32_t period_ms) {
  if (period_ms != s_period_ms) {
    s_period_ms = period_ms;
    new_timer_start(s_poll_timer, period_ms, prv_poll, NULL, TIMER_START_FLAG_REPEATING);
  }
}

static uint32_t prv_idle_period(void) {
  return light_is_on() ? IDLE_POLL_MS : DARK_POLL_MS;
}

static void prv_set_fast(bool fast) {
  if (fast == s_fast) {
    if (!fast) {
      prv_set_period(prv_idle_period());
    }
    return;
  }
  s_fast = fast;
  s_ticks = 0;
  prv_set_period(fast ? POLL_MS : prv_idle_period());
  if (!fast) {
    exti_enable(prv_boot_exti());
    /* A press between the last read and the enable raised no edge. */
    if (prv_boot_raw()) {
      prv_set_fast(true);
    }
  }
}

static void prv_wake_cb(void *unused) {
  prv_set_fast(true);
}

static void prv_boot_isr(void) {
  /* The GPIO ISR has already masked the pin; prv_set_fast(false) re-arms it. */
  new_timer_add_work_callback_from_isr(prv_wake_cb, NULL);
}

static void prv_poll(void *unused) {
  const bool boot = prv_boot_raw();
  if (boot == s_boot_last) {
    prv_set(BOOT_BUTTON, boot);
  }
  s_boot_last = boot;

  if (s_pwrkey_ok && (!s_fast || ++s_ticks >= PWRKEY_POLL_TICKS)) {
    s_ticks = 0;
    const uint8_t edges = axp2101_pwrkey_take_edges();
    /* Both edges in one window is a click: press first. */
    if (edges & AXP2101_PWRKEY_PRESSED) {
      prv_set(PWR_BUTTON, true);
    }
    if (edges & AXP2101_PWRKEY_RELEASED) {
      prv_set(PWR_BUTTON, false);
    }
  }

  prv_set_fast(s_state != 0 || boot);
}

void button_init(void) {
  const ButtonConfig *cfg = &BOARD_CONFIG_BUTTON.buttons[BOOT_BUTTON];
  const InputConfig in = { .gpio = cfg->port, .gpio_pin = cfg->pin };
  gpio_input_init_pull_up_down(&in, cfg->pull);
}

void debounced_button_init(void) {
  button_init();
  s_boot_last = prv_boot_raw();
  s_pwrkey_ok = axp2101_pwrkey_init();

  s_poll_timer = new_timer_create();
  PBL_ASSERTN(s_poll_timer != TIMER_INVALID_ID);
  exti_configure_pin(prv_boot_exti(), ExtiTrigger_Falling, prv_boot_isr);
  s_fast = false;
  prv_set_fast(true);
}

void button_set_rotated(bool rotated) {
  (void)rotated;
}

bool button_is_pressed(ButtonId id) {
  return (s_state >> id) & 1u;
}

uint8_t button_get_state_bits(void) {
  return s_state;
}
