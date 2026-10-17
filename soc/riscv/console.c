/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! Raw early-boot console for generic RISC-V (QEMU virt UART at 0x10000000).

#include <stdint.h>

void rv_puts(const char *s) {
  while (*s) { *(volatile uint8_t *)0x10000000 = *s++; }
}

