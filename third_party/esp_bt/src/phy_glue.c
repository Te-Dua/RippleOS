/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * The three symbols Espressif's PHY archive needs from its host environment.
 * Everything else it references comes from chip ROM or our libc; see
 * third_party/esp_bt/README.md.
 *
 * Signatures follow ESP-IDF v5.4.4 (esp_phy/src/phy_init.c, lib_printf.c).
 */

#include "pbl/kernel/irq.h"
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>

#include "pbl/mcu/interrupts.h"
#include <pbl/logging/logging.h>


/* IDF stores the interrupt level in the current TCB and always returns zero
 * here, ignoring the value passed back in, so a plain nesting critical section
 * is equivalent. In ISR context this port already runs with interrupts
 * disabled, so there is nothing to take. */
uint32_t phy_enter_critical(void) {
  if (!mcu_state_is_isr()) {
    pbl_irq_lock();
  }
  return 0;
}

void phy_exit_critical(uint32_t level) {
  (void)level;
  if (!mcu_state_is_isr()) {
    pbl_irq_unlock();
  }
}

int phy_printf(const char *format, ...) {
  char buf[128];
  va_list ap;

  va_start(ap, format);
  int len = vsniprintf(buf, sizeof(buf), format, ap);
  va_end(ap);

  PBL_LOG_DBG("phy: %s", buf);
  return len;
}
