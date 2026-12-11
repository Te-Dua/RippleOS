/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-FileCopyrightText: 2026 Te-Dua */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stddef.h>
#include <stdint.h>

// The ESP32-C3 and ESP32-C6 have no data cache in front of RAM, and their
// flash cache is managed by the ROM.
#define ARCH_DCACHE_LINE_SIZE 1U
#define ARCH_ICACHE_LINE_SIZE 1U

static inline void arch_dcache_flush_range(uintptr_t addr, size_t size) {
  (void)addr;
  (void)size;
}

static inline void arch_dcache_invalidate_range(uintptr_t addr, size_t size) {
  (void)addr;
  (void)size;
}

static inline void arch_dcache_flush_invalidate_range(uintptr_t addr, size_t size) {
  (void)addr;
  (void)size;
}

static inline void arch_icache_invalidate_range(uintptr_t addr, size_t size) {
  (void)addr;
  (void)size;
}
