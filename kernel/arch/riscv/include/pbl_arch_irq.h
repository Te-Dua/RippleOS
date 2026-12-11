/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-FileCopyrightText: 2026 Te-Dua */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

// Interrupts are routed by each SoC's own interrupt controller code, so a
// connected IRQ is just a named handler; priorities are the SoC's business.
#define ARCH_IRQ_HANDLER(_n)  ARCH_IRQ_HANDLER_(_n)
#define ARCH_IRQ_HANDLER_(_n) pbl_isr_##_n

#define ARCH_IRQ_CONNECT(_n, _name, _prio, _isr, _arg, _flags) \
  void ARCH_IRQ_HANDLER(_n)(void);                             \
  void ARCH_IRQ_HANDLER(_n)(void) {                            \
    _isr(_arg);                                                \
  }                                                            \
  static_assert(1, "")

#define ARCH_IRQ_DIRECT(_n, _name, _prio, _flags) \
  void ARCH_IRQ_HANDLER(_n)(void);                \
  void ARCH_IRQ_HANDLER(_n)(void)

#include <stdbool.h>

unsigned int arch_irq_lock(void);
void arch_irq_unlock(unsigned int key);
bool arch_irq_is_locked(void);

// Masks every interrupt, returning the previous machine interrupt enable bit
static inline unsigned int arch_irq_disable_all(void) {
  unsigned int mstatus;

  __asm volatile("csrrci %0, mstatus, 8" : "=r"(mstatus)::"memory");
  return mstatus & 8U;
}

static inline void arch_irq_restore_all(unsigned int key) {
  if (key != 0U) {
    __asm volatile("csrsi mstatus, 8" ::: "memory");
  }
}

// Nothing runs from RAM in place of the flash here: nothing to let through
static inline bool arch_irq_window_pending(unsigned int key) {
  (void)key;
  return false;
}

static inline void arch_irq_window(void) {
}
