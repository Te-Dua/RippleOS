/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>

//! Hardware that keeps the chip out of light sleep while it is busy.
//!
//! A peripheral interrupt does not end a light sleep, so a driver waiting on
//! one would wait for the next timer wake instead. Each driver holds its bit
//! for as long as such an interrupt can be due.
typedef enum {
  Esp32c6SleepInhibitDisplay = 1u << 0,
  Esp32c6SleepInhibitI2c = 1u << 1,
  Esp32c6SleepInhibitAudio = 1u << 2,
} Esp32c6SleepInhibit;

void esp32c6_sleep_inhibit(Esp32c6SleepInhibit source, bool inhibit);
