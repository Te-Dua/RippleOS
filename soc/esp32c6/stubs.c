/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * ESP32-C6 pieces of the no-hardware stubs. The rest, common to every RISC-V
 * SoC, is in soc/riscv_common/stubs.c.
 */

#include <stdint.h>

#include <pbl/kernel/reboot.h>

#include <pbl_arch_cycle.h>

/* ── Cycle counter ──────────────────────────────────────────────── */

/* SYSTIMER unit 0 free-runs at 16 MHz from ROM boot. mcycle traps on this
 * core, so this is the kernel's cycle counter. */
#define SYSTIMER_HZ 16000000u

uint32_t arch_cycle_get_32(void) {
  /* SYSTIMER is at 0x6000a000 here; 0x60023000 is the C3's base and lands in
   * AES on this part. */
  volatile uint32_t *op = (volatile uint32_t *)(0x6000A000 + 0x04);
  volatile uint32_t *lo = (volatile uint32_t *)(0x6000A000 + 0x44);

  *op = (1u << 30);
  while (!(*op & (1u << 29))) {
  }
  return *lo;
}

uint32_t arch_cycles_per_sec(void) {
  return SYSTIMER_HZ;
}

/* ── Reset ───────────────────────────────────────────────────────── */

[[noreturn]] void esp32c6_restart(void);
void esp32c6_arm_restart_watchdog(void);

[[noreturn]] void pbl_soc_reset(void) {
  esp32c6_restart();
}

/* Before anything that can block: the teardown before a restart takes
 * Bluetooth down and waits on mutexes and queues, from whatever context
 * decided to reset, which is usually one where something is already stuck.
 * The watchdog restarts the watch if it never finishes. */
static void prv_arm_restart_watchdog(enum pbl_sys_off_mode mode, void *user_data) {
  esp32c6_arm_restart_watchdog();
}

PBL_SYS_OFF_HANDLER_DEFINE(esp32c6_restart_watchdog, PBL_SYS_OFF_RESTART_PREPARE,
                           PBL_SYS_OFF_PRIO_HIGH, prv_arm_restart_watchdog, nullptr);
