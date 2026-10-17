/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <stdint.h>

// System clock frequency for QEMU RISC-V virt machine (10 MHz)
uint32_t SystemCoreClock = 10000000;

void soc_early_init(void) {
}
