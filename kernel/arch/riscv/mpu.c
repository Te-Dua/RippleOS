/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/* RISC-V MPU stub — no PMP/MPU on QEMU virt machine */

#include <pbl/mcu/mpu.h>

void mpu_enable(void) {}
void mpu_disable(void) {}

void mpu_set_region(const MpuRegion *region) {
  (void)region;
}

MpuRegion mpu_get_region(int region_num) {
  (void)region_num;
  return (MpuRegion){0};
}

void mpu_get_register_settings(const MpuRegion *region, uint32_t *base_address_reg,
                               uint32_t *attributes_reg) {
  (void)region; (void)base_address_reg; (void)attributes_reg;
}


bool mpu_memory_is_cachable(const void *addr) {
  (void)addr;
  return false;
}

void mpu_init_region_from_region(MpuRegion *copy, const MpuRegion *from, bool allow_user_access) {
  (void)copy; (void)from; (void)allow_user_access;
}
