/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! The seams kernel/arch/riscv leaves for the SoC: routing an interrupt line,
//! starting the tick, and idling.

#include <stdbool.h>
#include <stdint.h>

#include "kernel/util/idle.h"
#include "pbl/drivers/mcu_reboot_reason.h"
#include "pbl/kernel/idle.h"

void esp32c3_intr_dispatch(uint32_t line);
void esp32c3_tick_start(void);
void esp32c3_tick_ack(void);
void esp32c3_gpio_isr(void);
void esp32c3_i2c_isr(void);

//! Lines with a fixed owner on this board. The rest are handed out at runtime
//! -- the BLE controller's, mostly -- and go through the interrupt matrix's
//! own table.
//!
//! GPIO and I2C are here rather than registered because they have no
//! allocation step to register in: the sources are wired to these lines by
//! the board, and the drivers only ever provided a handler.
#define GPIO_CPU_INT_LINE 6u
#define TICK_CPU_INT_LINE 7u
#define I2C_CPU_INT_LINE 8u

void pbl_riscv_soc_irq(uint32_t line) {
  switch (line) {
    case TICK_CPU_INT_LINE:
      // TARGET0 is an alarm: it has to be re-armed before the kernel's tick
      // runs, or a long tick handler delays the next one.
      esp32c3_tick_ack();
      pbl_kernel_tick_isr();
      return;
    case GPIO_CPU_INT_LINE:
      esp32c3_gpio_isr();
      return;
    case I2C_CPU_INT_LINE:
      esp32c3_i2c_isr();
      return;
    default:
      esp32c3_intr_dispatch(line);
      return;
  }
}

void pbl_riscv_soc_tick_start(void) { esp32c3_tick_start(); }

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

void voice_window_create(void) {}
void voice_window_destroy(void) {}
void voice_window_push(void) {}
void voice_window_reset(void) {}
void voice_window_set_confirmation_enabled(void) {}
