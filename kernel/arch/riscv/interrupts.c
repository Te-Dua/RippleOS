/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/* RISC-V interrupt helpers */

#include <stdbool.h>
#include <stdint.h>

bool mcu_state_are_interrupts_enabled(void) {
  uint32_t mstatus;
  __asm volatile("csrr %0, mstatus" : "=r"(mstatus));
  return (mstatus & 0x8) != 0;  /* MIE bit */
}

uint32_t mcu_state_disable_interrupts(void) {
  uint32_t mstatus;
  __asm volatile("csrrc %0, mstatus, 8" : "=r"(mstatus));
  return mstatus & 0x8;
}

void mcu_state_restore_interrupts(uint32_t state) {
  if (state) {
    __asm volatile("csrs mstatus, 8");
  }
}
