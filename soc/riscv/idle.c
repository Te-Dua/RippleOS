/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! The seams kernel/arch/riscv leaves for the SoC, for the generic RISC-V
//! target behind the qemu_riscv board.
//!
//! The tick is the CLINT's machine timer, which QEMU's virt machine runs at
//! 10 MHz.

#include <stdbool.h>
#include <stdint.h>

#include "kernel/util/idle.h"
#include "system/reboot_reason.h"
#include "pbl/drivers/mcu_reboot_reason.h"
#include "pbl/kernel/idle.h"

//! Machine timer interrupt, the one the CLINT raises on QEMU's virt machine.
#define TIMER_CPU_INT_LINE 7u

#define CLINT_MTIMECMP_LO ((volatile uint32_t *)0x02004000)
#define CLINT_MTIMECMP_HI ((volatile uint32_t *)0x02004004)
#define CLINT_MTIME_LO ((volatile uint32_t *)0x0200BFF8)
#define CLINT_MTIME_HI ((volatile uint32_t *)0x0200BFFC)
#define CLINT_HZ 10000000u
#define TICK_PERIOD (CLINT_HZ / CONFIG_KERNEL_TICK_HZ)

static uint64_t s_next_tick;

static uint64_t prv_mtime(void) {
  uint32_t hi, lo;
  do {
    hi = *CLINT_MTIME_HI;
    lo = *CLINT_MTIME_LO;
  } while (hi != *CLINT_MTIME_HI);
  return ((uint64_t)hi << 32) | lo;
}

static void prv_set_mtimecmp(uint64_t when) {
  // High word first to a value that cannot fire, so no half-written compare
  // raises a spurious interrupt.
  *CLINT_MTIMECMP_HI = UINT32_MAX;
  *CLINT_MTIMECMP_LO = (uint32_t)when;
  *CLINT_MTIMECMP_HI = (uint32_t)(when >> 32);
}

void pbl_riscv_soc_irq(uint32_t line) {
  if (line == TIMER_CPU_INT_LINE) {
    s_next_tick += TICK_PERIOD;
    prv_set_mtimecmp(s_next_tick);
    pbl_kernel_tick_isr();
  }
  // No interrupt matrix here: anything else has no owner on this target.
}

void pbl_riscv_soc_tick_start(void) {
  s_next_tick = prv_mtime() + TICK_PERIOD;
  prv_set_mtimecmp(s_next_tick);
  __asm volatile("csrs mie, %0" ::"r"(1u << TIMER_CPU_INT_LINE));
}

uint32_t arch_cycle_get_32(void) {
  return (uint32_t)prv_mtime();
}

uint32_t arch_cycles_per_sec(void) {
  return CLINT_HZ;
}

bool pbl_soc_tick_enable(void) { return false; }

void pbl_soc_idle(pbl_tick_t max_ticks) {
  (void)max_ticks;
  if (!idle_is_allowed()) {
    return;
  }
  __asm volatile("csrci mstatus, 8" ::: "memory");
  if (pbl_idle_confirm()) {
    __asm volatile("wfi");
  }
  __asm volatile("csrsi mstatus, 8" ::: "memory");
}

// ---- stubs this target has no hardware for ---------------------------------

void dump_current_runtime_stats(void) {}
void pbl_analytics_external_collect_cpu_stats(void) {}
void mcu_fpu_cleanup(void) {}

McuRebootReason watchdog_clear_reset_flag(void) { return (McuRebootReason){0}; }

uint8_t button_get_state_bits(void) { return 0; }
void debounced_button_init(void) {}

void voice_window_create(void) {}
void voice_window_destroy(void) {}
void voice_window_push(void) {}
void voice_window_reset(void) {}
void voice_window_set_confirmation_enabled(void) {}

//! Called from trigger_fault(). There is no fault log on this target, so
//! print the reason and the caller to the UART and stop.
void riscv_soc_fault_record(RebootReasonCode reason_code, uint32_t lr) {
  volatile uint8_t *u = (volatile uint8_t *)0x10000000;
  const char hex[] = "0123456789abcdef";
  const char *m = "\r\n*** FAULT code=";
  while (*m) *u = *m++;
  *u = hex[(reason_code >> 4) & 0xf];
  *u = hex[reason_code & 0xf];
  m = " lr=0x";
  while (*m) *u = *m++;
  for (int shift = 28; shift >= 0; shift -= 4) {
    *u = hex[(lr >> shift) & 0xf];
  }
  *u = '\r';
  *u = '\n';
  while (1) {
  }
}
