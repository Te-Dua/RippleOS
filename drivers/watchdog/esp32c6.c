/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * ESP32-C6 RTC watchdog (LP_WDT), fed by the task watchdog. Its first stage
 * interrupts, to record where the CPU is stuck, and its second resets the
 * whole system a moment later. It pauses in light sleep, which only ends on a
 * timer the kernel set, so a sleep cannot outlast it.
 *
 * Field positions are from the PAC's lp_wdt/wdtconfig0 and wdtfeed.
 */

#include <stdint.h>
#include <string.h>

#include <pbl/drivers/watchdog.h>
#include <pbl/drivers/watchdog/esp32c6.h>
#include <pbl/kernel/section.h>
#include <pbl/kernel/thread.h>
#include <pbl/kernel/time.h>

#include "esp32c6_intr.h"

#define LP_WDT_BASE        0x600B1C00u
#define LP_WDT_WDTCONFIG0  (*(volatile uint32_t *)(LP_WDT_BASE + 0x00))
#define LP_WDT_WDTCONFIG1  (*(volatile uint32_t *)(LP_WDT_BASE + 0x04))
#define LP_WDT_WDTCONFIG2  (*(volatile uint32_t *)(LP_WDT_BASE + 0x08))
#define LP_WDT_WDTFEED     (*(volatile uint32_t *)(LP_WDT_BASE + 0x14))
#define LP_WDT_WDTWPROTECT (*(volatile uint32_t *)(LP_WDT_BASE + 0x18))
#define LP_WDT_INT_ENA     (*(volatile uint32_t *)(LP_WDT_BASE + 0x2C))
#define LP_WDT_INT_CLR     (*(volatile uint32_t *)(LP_WDT_BASE + 0x30))
#define INT_WDT            (1u << 31)
#define LP_WDT_INTR_SOURCE 18

#define WPROTECT_KEY        0x50D83AA1u
#define CONFIG0_EN          (1u << 31)
#define CONFIG0_STG0_SHIFT  28
#define CONFIG0_STG1_SHIFT  25
#define CONFIG0_CPU_LEN_SHIFT 16
#define CONFIG0_SYS_LEN_SHIFT 13
#define CONFIG0_PAUSE_IN_SLP (1u << 9)
#define STG_INTERRUPT       1u
#define STG_RESET_SYSTEM    4u
#define FEED                (1u << 31)

// RC_SLOW period in microseconds, Q19, as esp-hal's sleep code keeps it; the
// Bluetooth start-up measures it. Nominally 136 kHz before then.
#define LP_AON_STORE1   (*(volatile uint32_t *)0x600B1004u)
#define CAL_FRACT       19
#define RC_SLOW_NOM_HZ  136000u

//! Stage hold for the timeout, in RC_SLOW cycles.
static uint32_t prv_hold_cycles(void) {
  const uint64_t timeout_us = (uint64_t)CONFIG_WATCHDOG_TIMEOUT_MS * 1000u;
  const uint32_t period = LP_AON_STORE1;
  if (period == 0) {
    return (uint32_t)(timeout_us * RC_SLOW_NOM_HZ / 1000000u);
  }
  return (uint32_t)((timeout_us << CAL_FRACT) / period);
}

// Reset causes, as latched from LP_CLKRST_RESET_CAUSE at startup
#define CAUSE_POWER_ON      0x01u
#define CAUSE_SW_CORE       0x03u
#define CAUSE_RTC_WDT_CORE  0x09u
#define CAUSE_SW_CPU        0x0Cu
#define CAUSE_RTC_WDT_CPU   0x0Du
#define CAUSE_BROWN_OUT     0x0Fu
#define CAUSE_RTC_WDT_SYS   0x10u

extern uint32_t g_esp32c6_reset_cause;

static struct pbl_mcu_reboot_reason s_reset_flag;

static void prv_unlocked(uint32_t config0) {
  LP_WDT_WDTWPROTECT = WPROTECT_KEY;
  // Disabling first resets the stage counter, so the timeout runs from here
  LP_WDT_WDTCONFIG0 = 0;
  if (config0 != 0) {
    LP_WDT_WDTCONFIG1 = prv_hold_cycles();
    // Long enough for the first stage's record, short next to the timeout
    LP_WDT_WDTCONFIG2 = prv_hold_cycles() / 16u;
    LP_WDT_WDTCONFIG0 = config0;
  }
  LP_WDT_WDTWPROTECT = 0;
}

struct esp32c6_hang g_esp32c6_hang PBL_SECTION(".noinit");

extern uint32_t *g_riscv_trap_ctx;
extern uint32_t g_riscv_isr_depth;

//! The first stage: whatever this interrupted is what hung. The second stage
//! resets without feeding, so nothing here has to.
static void prv_stage0_isr(void *arg) {
  const uint32_t *ctx = g_riscv_trap_ctx;
  const struct pbl_thread *cur = pbl_thread_current();

  g_esp32c6_hang = (struct esp32c6_hang){
    .magic = ESP32C6_HANG_MAGIC,
    .pc = ctx[1],
    .ra = ctx[2],
    .sp = (uint32_t)(uintptr_t)ctx,
    .isr_depth = g_riscv_isr_depth,
    .uptime_s = (uint32_t)(pbl_uptime_ms() / 1000u),
  };
  if (cur != nullptr) {
    memcpy(g_esp32c6_hang.thread, pbl_thread_name(cur), sizeof(g_esp32c6_hang.thread) - 1u);
  }
  esp32c6_systimer_state(&g_esp32c6_hang.tick);

  LP_WDT_WDTWPROTECT = WPROTECT_KEY;
  LP_WDT_INT_ENA &= ~INT_WDT;
  LP_WDT_INT_CLR = INT_WDT;
  LP_WDT_WDTWPROTECT = 0;
}

void watchdog_init(void) {
}

void watchdog_start(void) {
  static bool s_line;
  if (!s_line) {
    s_line = esp32c6_intr_alloc(LP_WDT_INTR_SOURCE, 15, false, prv_stage0_isr, nullptr,
                                nullptr) == 0;
  }
  prv_unlocked(CONFIG0_EN | CONFIG0_PAUSE_IN_SLP |
               ((s_line ? STG_INTERRUPT : STG_RESET_SYSTEM) << CONFIG0_STG0_SHIFT) |
               ((s_line ? STG_RESET_SYSTEM : 0u) << CONFIG0_STG1_SHIFT) |
               (7u << CONFIG0_CPU_LEN_SHIFT) | (7u << CONFIG0_SYS_LEN_SHIFT));
  LP_WDT_WDTWPROTECT = WPROTECT_KEY;
  LP_WDT_INT_CLR = INT_WDT;
  LP_WDT_INT_ENA |= s_line ? INT_WDT : 0u;
  LP_WDT_WDTWPROTECT = 0;
}

void watchdog_stop(void) {
  prv_unlocked(0);
}

void watchdog_feed(void) {
  LP_WDT_WDTWPROTECT = WPROTECT_KEY;
  LP_WDT_WDTFEED = FEED;
  LP_WDT_WDTWPROTECT = 0;
}

static bool prv_cause_is_watchdog(uint32_t cause) {
  return cause == CAUSE_RTC_WDT_CORE || cause == CAUSE_RTC_WDT_CPU || cause == CAUSE_RTC_WDT_SYS;
}

bool watchdog_check_reset_flag(void) {
  return prv_cause_is_watchdog(g_esp32c6_reset_cause);
}

struct pbl_mcu_reboot_reason watchdog_clear_reset_flag(void) {
  const uint32_t cause = g_esp32c6_reset_cause;
  s_reset_flag = (struct pbl_mcu_reboot_reason){
    .brown_out_reset = cause == CAUSE_BROWN_OUT,
    .power_on_reset = cause == CAUSE_POWER_ON,
    .software_reset = cause == CAUSE_SW_CORE || cause == CAUSE_SW_CPU,
    .independent_watchdog_reset = prv_cause_is_watchdog(cause),
  };
  return s_reset_flag;
}

struct pbl_mcu_reboot_reason watchdog_get_reset_flag(void) {
  return s_reset_flag;
}
