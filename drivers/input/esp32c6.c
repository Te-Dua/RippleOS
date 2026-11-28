/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * The Waveshare ESP32-C6 AMOLED board's two physical buttons, alongside the
 * touch gestures: BOOT (GPIO9) is Select and PWR is Back.
 *
 * PWR is the AXP2101's PWRON input, but the key also drives a transistor that
 * pulls GPIO18 low while it is up, so it reads as an active-high GPIO with the
 * pin's own pull-up; the PMU's long-press power-off is left alone.
 * Both are read from one kernel timer with a two-sample debounce, which only runs
 * while a button is down or settling. With both up, each pin's edge interrupt
 * restarts it, so an idle watch is not woken at all. Real down and up events
 * let holds, long presses and repeats work, which touch's instant
 * press-and-release cannot do.
 */

#include <pbl/device.h>
#include <pbl/drivers/button_id.h>
#include <pbl/drivers/exti.h>
#include <pbl/input/input.h>
#include <pbl/kernel/timer.h>

#include "board/board.h"
#include <pbl/drivers/gpio.h>

#define POLL_MS 20

static const ButtonId s_buttons[] = { BUTTON_ID_SELECT, BUTTON_ID_BACK };
#define NUM_BUTTONS (sizeof(s_buttons) / sizeof(s_buttons[0]))

static struct pbl_timer s_poll_timer;
static uint8_t s_state;
static uint8_t s_raw_last;
static volatile bool s_polling;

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

static uint16_t prv_code(ButtonId id) {
  return (id == BUTTON_ID_SELECT) ? PBL_INPUT_KEY_SELECT : PBL_INPUT_KEY_BACK;
}

static void prv_set(ButtonId id, bool pressed) {
  if ((bool)((s_state >> id) & 1u) == pressed) {
    return;
  }
  s_state ^= (uint8_t)(1u << id);
  pbl_input_report_key(prv_code(id), pressed, true);
}

static ExtiConfig prv_exti(ButtonId id) {
  const ButtonConfig *cfg = &BOARD_CONFIG_BUTTON.buttons[id];
  return (ExtiConfig){ .gpio_pin = cfg->pin, .pull = cfg->pull };
}

static void prv_stop_polling(void) {
  s_polling = false;
  for (unsigned i = 0; i < NUM_BUTTONS; i++) {
    exti_enable(prv_exti(s_buttons[i]));
  }
  /* A press between the last read and the enable raised no edge. */
  if (prv_raw_bits()) {
    s_polling = true;
    pbl_timer_start(&s_poll_timer, PBL_MSEC(POLL_MS));
  }
}

static void prv_isr(void) {
  /* The GPIO ISR has already masked the pin; prv_stop_polling() re-arms it. */
  if (!s_polling) {
    s_polling = true;
    pbl_timer_start(&s_poll_timer, PBL_MSEC(POLL_MS));
  }
}

static void prv_poll(struct pbl_timer *timer) {
  const uint8_t raw = prv_raw_bits();
  const uint8_t stable = (uint8_t)~(raw ^ s_raw_last);
  for (unsigned i = 0; i < NUM_BUTTONS; i++) {
    const ButtonId id = s_buttons[i];
    if ((stable >> id) & 1u) {
      prv_set(id, (raw >> id) & 1u);
    }
  }
  s_raw_last = raw;

  if (s_state != 0 || raw != 0) {
    pbl_timer_start(&s_poll_timer, PBL_MSEC(POLL_MS));
  } else {
    prv_stop_polling();
  }
}

static int prv_init(const struct pbl_device *dev) {
  for (unsigned i = 0; i < NUM_BUTTONS; i++) {
    const ButtonConfig *cfg = &BOARD_CONFIG_BUTTON.buttons[s_buttons[i]];
    const InputConfig in = { .gpio = cfg->port, .gpio_pin = cfg->pin };
    gpio_input_init_pull_up_down(&in, cfg->pull);
  }
  s_raw_last = prv_raw_bits();

  pbl_timer_init(&s_poll_timer, prv_poll);
  for (unsigned i = 0; i < NUM_BUTTONS; i++) {
    const ButtonConfig *cfg = &BOARD_CONFIG_BUTTON.buttons[s_buttons[i]];
    exti_configure_pin(prv_exti(s_buttons[i]),
                       cfg->active_high ? ExtiTrigger_Rising : ExtiTrigger_Falling, prv_isr);
  }
  /* One poll settles the keys as they are now, then the edges take over. */
  s_polling = true;
  pbl_timer_start(&s_poll_timer, PBL_MSEC(POLL_MS));
  return 0;
}

PBL_DEVICE_STATE_DEFINE(pbl_input_esp32c6_keys);
const struct pbl_device pbl_input_esp32c6_keys =
    PBL_DEVICE_INIT(pbl_input_esp32c6_keys, "keys", prv_init, nullptr, nullptr);
PBL_DEVICE_REGISTER(pbl_input_esp32c6_keys, &pbl_input_esp32c6_keys);
