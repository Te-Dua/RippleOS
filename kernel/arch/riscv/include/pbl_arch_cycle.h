/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

//! Free-running cycle counter. Provided by the SoC: mcycle traps on the ESP32
//! cores, so they count with a timer instead.
uint32_t arch_cycle_get_32(void);
uint32_t arch_cycles_per_sec(void);
