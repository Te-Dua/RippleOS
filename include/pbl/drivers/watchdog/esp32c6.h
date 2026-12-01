/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#define ESP32C6_HANG_MAGIC 0x48414E47u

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
};

extern struct esp32c6_hang g_esp32c6_hang;
