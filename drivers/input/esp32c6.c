/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * The Waveshare ESP32-C6 AMOLED board's two physical buttons, alongside the
 * touch gestures: BOOT (GPIO9) is Select and PWR is Back.
 *
 * PWR is the AXP2101's PWRON input, but the key also drives a transistor that
 * pulls GPIO18 low while it is up, so it reads as an active-high GPIO with the
 * pin's own pull-up; the PMU's long-press power-off is left alone.
 * Both are read from one timer with a two-sample debounce, which only runs
 * while a button is down or settling. With both up, each pin's edge interrupt
 * restarts it, so an idle watch is not woken at all. Real down and up events
 * let holds, long presses and repeats work, which touch's instant
 * press-and-release cannot do.
 */

#include <pbl/drivers/button.h>
#include <pbl/drivers/debounced_button.h>
#include <pbl/drivers/exti.h>

#include "board/board.h"
#include <pbl/drivers/gpio.h>
#include "kernel/events.h"
#include "pbl/services/new_timer/new_timer.h"
#include "system/passert.h"

#define POLL_MS 20

static const ButtonId s_buttons[] = { BUTTON_ID_SELECT, BUTTON_ID_BACK };
#define NUM_BUTTONS (sizeof(s_buttons) / sizeof(s_buttons[0]))

static TimerID s_poll_timer = TIMER_INVALID_ID;
static uint8_t s_state;
static uint8_t s_raw_last;
static bool s_polling;

static bool prv_raw(ButtonId id) {
  const ButtonConfig *cfg = &BOARD_CONFIG_BUTTON.buttons[id];
  const InputConfig in = { .gpio = cfg->port, .gpio_pin = cfg->pin };
  const bool level = gpio_input_read(&in);
  return cfg->active_high ? level : !level;
}

static uint8_t prv_raw_bits(void) {
  uint8_t bits = 0;
  for (unsigned i = 0; i < NUM_BUTTONS; i++) {
    if (prv_raw(s_buttons[i])) {
      bits |= (uint8_t)(1u << s_buttons[i]);
    }
  }
  return bits;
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

static ExtiConfig prv_exti(ButtonId id) {
  const ButtonConfig *cfg = &BOARD_CONFIG_BUTTON.buttons[id];
  return (ExtiConfig){ .gpio_pin = cfg->pin, .pull = cfg->pull };
}

static void prv_poll(void *unused);

static void prv_set_polling(bool polling) {
  if (polling == s_polling) {
    return;
  }
  s_polling = polling;
  if (polling) {
    new_timer_start(s_poll_timer, POLL_MS, prv_poll, NULL, TIMER_START_FLAG_REPEATING);
    return;
  }
  new_timer_stop(s_poll_timer);
  for (unsigned i = 0; i < NUM_BUTTONS; i++) {
    exti_enable(prv_exti(s_buttons[i]));
  }
  /* A press between the last read and the enable raised no edge. */
  if (prv_raw_bits()) {
    prv_set_polling(true);
  }
}

static void prv_wake_cb(void *unused) {
  prv_set_polling(true);
}

static void prv_isr(void) {
  /* The GPIO ISR has already masked the pin; prv_set_polling(false) re-arms it. */
  new_timer_add_work_callback_from_isr(prv_wake_cb, NULL);
}

static void prv_poll(void *unused) {
  const uint8_t raw = prv_raw_bits();
  const uint8_t stable = (uint8_t)~(raw ^ s_raw_last);
  for (unsigned i = 0; i < NUM_BUTTONS; i++) {
    const ButtonId id = s_buttons[i];
    if ((stable >> id) & 1u) {
      prv_set(id, (raw >> id) & 1u);
    }
  }
  s_raw_last = raw;

  prv_set_polling(s_state != 0 || raw != 0);
}

void button_init(void) {
  for (unsigned i = 0; i < NUM_BUTTONS; i++) {
    const ButtonConfig *cfg = &BOARD_CONFIG_BUTTON.buttons[s_buttons[i]];
    const InputConfig in = { .gpio = cfg->port, .gpio_pin = cfg->pin };
    gpio_input_init_pull_up_down(&in, cfg->pull);
  }
}

void debounced_button_init(void) {
  button_init();
  s_raw_last = prv_raw_bits();

  s_poll_timer = new_timer_create();
  PBL_ASSERTN(s_poll_timer != TIMER_INVALID_ID);
  for (unsigned i = 0; i < NUM_BUTTONS; i++) {
    const ButtonConfig *cfg = &BOARD_CONFIG_BUTTON.buttons[s_buttons[i]];
    exti_configure_pin(prv_exti(s_buttons[i]),
                       cfg->active_high ? ExtiTrigger_Rising : ExtiTrigger_Falling, prv_isr);
  }
  s_polling = false;
  prv_set_polling(true);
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
