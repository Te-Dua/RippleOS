/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/* RISC-V cache stubs — QEMU virt machine has no cache controller */

#include "pbl/mcu/cache.h"

void icache_enable(void) {}
void icache_disable(void) {}
bool icache_is_enabled(void) { return false; }
uint32_t icache_line_size(void) { return 32; }
void icache_invalidate_all(void) {}
void icache_invalidate(void *addr, size_t size) { (void)addr; (void)size; }

void dcache_enable(void) {}
void dcache_disable(void) {}
bool dcache_is_enabled(void) { return false; }
uint32_t dcache_line_size(void) { return 32; }
void dcache_flush_all(void) {}
void dcache_invalidate_all(void) {}
void dcache_flush_invalidate_all(void) {}
void dcache_flush(const void *addr, size_t size) { (void)addr; (void)size; }
void dcache_invalidate(void *addr, size_t size) { (void)addr; (void)size; }
void dcache_flush_invalidate(const void *addr, size_t size) { (void)addr; (void)size; }
void icache_align(uintptr_t *addr, size_t *size) { (void)addr; (void)size; }
void dcache_align(uintptr_t *addr, size_t *size) { (void)addr; (void)size; }
uint32_t dcache_alignment_mask_minimum(uint32_t min) { return min - 1; }
