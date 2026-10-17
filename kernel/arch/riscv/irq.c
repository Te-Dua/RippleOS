/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/kernel/irq.h>

// Each SoC routes and enables its own interrupt sources through its
// interrupt matrix (soc/<soc>/intr.c), so the portable line API is a no-op.

void pbl_irq_init(void) {
}

void pbl_irq_enable(pbl_irq_t irq) {
}

void pbl_irq_disable(pbl_irq_t irq) {
}

bool pbl_irq_is_enabled(pbl_irq_t irq) {
  return true;
}

void pbl_irq_set_pending(pbl_irq_t irq) {
}

void pbl_irq_clear_pending(pbl_irq_t irq) {
}
