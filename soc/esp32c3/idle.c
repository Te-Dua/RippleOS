/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! The seams kernel/arch/riscv leaves for the SoC: routing an interrupt line,
//! starting the tick, and idling.

#include <stdbool.h>
#include <stdint.h>

#include "kernel/util/idle.h"
#include "pbl/drivers/mcu_reboot_reason.h"
#include "pbl/kernel/idle.h"
#include <pbl/util/size.h>

void esp32c3_intr_dispatch(uint32_t line);
void esp32c3_systimer_isr(void);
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
      esp32c3_systimer_isr();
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

static void prv_wfi(void) {
  __asm volatile("wfi");
}

// No light sleep here yet: plain wfi, which the kernel makes tickless.
const struct pbl_idle_state pbl_soc_idle_states[] = {
  {.name = "wfi", .min_ticks = 1, .exit_ticks = 0, .enter = prv_wfi},
};
const size_t pbl_soc_num_idle_states = ARRAY_LENGTH(pbl_soc_idle_states);

int pbl_soc_idle_state_limit(void) {
  return idle_is_allowed() ? 0 : -1;
}

// ---- stubs this SoC has no hardware for ------------------------------------

void mcu_fpu_cleanup(void) {}

McuRebootReason watchdog_clear_reset_flag(void) { return (McuRebootReason){0}; }

void voice_window_create(void) {}
void voice_window_destroy(void) {}
void voice_window_push(void) {}
void voice_window_reset(void) {}
void voice_window_set_confirmation_enabled(void) {}
