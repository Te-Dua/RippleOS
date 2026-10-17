/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <stdint.h>

// System clock frequency for ESP32-C3 (160 MHz PLL)
uint32_t SystemCoreClock = 160000000;

void soc_early_init(void) {
  // Clock, PLL, watchdog disable, cache/MMU setup are handled in
  // startup_esp32c3.c before main() is called.
}
