/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stddef.h>
#include <stdint.h>

// The ESP32-C3 and ESP32-C6 have no data cache in front of RAM
static inline void arch_dcache_invalidate_lines(uintptr_t addr, size_t size, uint32_t line_size) {
  (void)addr;
  (void)size;
  (void)line_size;
}
