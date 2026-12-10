/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#define ESP32C6_HANG_MAGIC 0x48414E47u
#define ESP32C6_TICK_RESCUE_MAGIC 0x52455343u

//! The kernel tick's hardware state, to tell a lost alarm from a lost edge.
struct esp32c6_tick_state {
  uint64_t now;
  //! Where the driver last set the alarm.
  uint64_t event_at;
  //! TARGET0 as the comparator holds it.
  uint64_t target;
  uint32_t int_ena;
  uint32_t int_raw;
  uint32_t line_enable;
  uint32_t line_pending;
  uint32_t ticks;
  //! The kernel's own count to its next timeout.
  uint32_t next_ticks;
};

void esp32c6_systimer_state(struct esp32c6_tick_state *state);

//! Restarts an alarm that is overdue without having fired. Called from idle
//! with interrupts masked; returns true when it had to.
bool esp32c6_systimer_rescue(void);

//! How often idle found the tick stalled and restarted it, and the first time.
struct esp32c6_tick_rescue {
  uint32_t magic;
  uint32_t count;
  uint32_t first_uptime_s;
  struct esp32c6_tick_state first;
};

extern struct esp32c6_tick_rescue g_esp32c6_tick_rescue;

//! Where the CPU was when the watchdog's first stage fired, kept across the
//! reset it leads to. Valid while magic is ESP32C6_HANG_MAGIC.
struct esp32c6_hang {
  uint32_t magic;
  uint32_t pc;
  uint32_t ra;
  //! The trap frame, which is where sp was.
  uint32_t sp;
  //! 1 when a thread was interrupted, more when an interrupt handler was.
  uint32_t isr_depth;
  uint32_t uptime_s;
  char thread[16];
  struct esp32c6_tick_state tick;
};

extern struct esp32c6_hang g_esp32c6_hang;
