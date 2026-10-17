/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Software atomic operations for rv32imc (no A extension).
 * ESP32-C3 is single-core, so disabling interrupts is sufficient.
 */

#include <stdint.h>
#include <stdbool.h>

static inline unsigned long prv_disable_interrupts(void) {
  unsigned long mstatus;
  __asm__ volatile("csrrci %0, mstatus, 8" : "=r"(mstatus));
  return mstatus;
}

static inline void prv_restore_interrupts(unsigned long mstatus) {
  __asm__ volatile("csrw mstatus, %0" :: "r"(mstatus));
}

uint16_t __sync_and_and_fetch_2(volatile void *vptr, uint16_t val) {
  uint16_t *ptr = (uint16_t *)vptr;
  unsigned long saved = prv_disable_interrupts();
  uint16_t result = *ptr & val;
  *ptr = result;
  prv_restore_interrupts(saved);
  return result;
}

bool __atomic_test_and_set(volatile void *ptr, int memorder) {
  (void)memorder;
  unsigned long saved = prv_disable_interrupts();
  volatile unsigned char *p = (volatile unsigned char *)ptr;
  bool was_set = (*p != 0);
  *p = 1;
  prv_restore_interrupts(saved);
  return was_set;
}
