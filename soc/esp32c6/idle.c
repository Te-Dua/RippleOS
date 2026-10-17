/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! The seams kernel/arch/riscv leaves for the SoC: routing an interrupt line,
//! starting the tick, and idling.

#include <stdbool.h>
#include <stdint.h>

#include "kernel/util/idle.h"
#include "pbl/drivers/mcu_reboot_reason.h"
#include "pbl/kernel/idle.h"

void esp32c6_intr_dispatch(uint32_t line);
void esp32c6_tick_start(void);
void esp32c6_tick_ack(void);
void esp32c6_gpio_isr(void);
void esp32c6_i2c_isr(void);

//! Lines with a fixed owner on this board. The rest are handed out at runtime
//! -- the BLE controller's, mostly -- and go through the interrupt matrix's
//! own table.
//!
//! GPIO and I2C are here rather than registered because they have no
//! allocation step to register in: the sources are wired to these lines by
//! the board, and the drivers only ever provided a handler.
//! Shifted up from the C3's 6/7/8. Lines 3, 4, 7 and 8 do not deliver on this
//! part -- measured, see intr.c -- so GPIO takes 9, I2C 10 and the tick 11.
//! These have to match LINE_IS_RESERVED() in intr.c, GPIO_CPU_INT_LINE in
//! drivers/exti/esp32c6.c, the board's I2CBusHal, and
//! SYSTIMER_CPU_INT_LINE in startup.
#define GPIO_CPU_INT_LINE 9u
#define I2C_CPU_INT_LINE 10u
#define TICK_CPU_INT_LINE 11u

void pbl_riscv_soc_irq(uint32_t line) {
  switch (line) {
    case TICK_CPU_INT_LINE:
      // TARGET0 is an alarm: it has to be re-armed before the kernel's tick
      // runs, or a long tick handler delays the next one.
      esp32c6_tick_ack();
      pbl_kernel_tick_isr();
      return;
    case GPIO_CPU_INT_LINE:
      esp32c6_gpio_isr();
      return;
    case I2C_CPU_INT_LINE:
      esp32c6_i2c_isr();
      return;
    default:
      esp32c6_intr_dispatch(line);
      return;
  }
}

void pbl_riscv_soc_tick_start(void) { esp32c6_tick_start(); }

// The tick is ours, not a generic one the kernel can set up.
bool pbl_soc_tick_enable(void) { return false; }

void pbl_soc_idle(pbl_tick_t max_ticks) {
  (void)max_ticks;
  if (!idle_is_allowed()) {
    return;
  }
  // No tickless sleep here yet: wfi wakes on the next interrupt and the tick
  // keeps running, so the kernel's clock needs no catching up.
  __asm volatile("csrci mstatus, 8" ::: "memory");
  if (pbl_idle_confirm()) {
    __asm volatile("wfi");
  }
  __asm volatile("csrsi mstatus, 8" ::: "memory");
}

// ---- stubs this SoC has no hardware for ------------------------------------

void dump_current_runtime_stats(void) {}
void pbl_analytics_external_collect_cpu_stats(void) {}
void mcu_fpu_cleanup(void) {}

McuRebootReason watchdog_clear_reset_flag(void) { return (McuRebootReason){0}; }

