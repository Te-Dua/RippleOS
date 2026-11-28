/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

// No MPU on these cores: regions are not enforced, and protected writes are
// plain copies.

#include <stdbool.h>
#include <string.h>

#include <arch.h>

void arch_mpu_init(void) {
}

void arch_mpu_enable(void) {
}

void arch_mpu_region_set(unsigned int slot, const struct pbl_mpu_region *region) {
  (void)slot;
  (void)region;
}

void arch_mpu_user_ro_write(int slot, void *dst, const void *src, size_t n) {
  (void)slot;
  memcpy(dst, src, n);
}

bool arch_mpu_region_get(unsigned int slot, struct pbl_mpu_region *region) {
  (void)slot;
  (void)region;
  return false;
}
