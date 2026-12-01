/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

/**
 * @file
 * @brief Where the CPU time and the wakeups go, for battery work.
 *
 * Counts since boot or since `power reset`: run time per thread, and how
 * often each timer, work item and thread timeout fires. Printed by the
 * `power stats` shell command; addresses resolve with addr2line.
 */

#include <stdint.h>

struct pbl_thread;
struct pbl_shell;

enum pbl_power_stats_wake {
  /** A kernel timer callback. */
  PBL_POWER_STATS_TIMER,
  /** A work item's function, on any queue. */
  PBL_POWER_STATS_WORK,
  /** A thread woken by a timeout, keyed by the thread. */
  PBL_POWER_STATS_TIMEOUT,
};

#ifdef CONFIG_KERNEL_POWER_STATS

/** Called by the arch on a context switch, interrupts locked. */
void pbl_power_stats_switch(struct pbl_thread *from, struct pbl_thread *to);

/** Counts one firing of @p who, a function or a thread. */
void pbl_power_stats_wake(enum pbl_power_stats_wake kind, const void *who);

/** The SoC's own counters, printed after the kernel's; weak, optional. */
void pbl_soc_power_stats_print(const struct pbl_shell *sh, uint64_t elapsed_ms);
void pbl_soc_power_stats_reset(void);

#else

static inline void pbl_power_stats_switch(struct pbl_thread *from, struct pbl_thread *to) {
}
static inline void pbl_power_stats_wake(enum pbl_power_stats_wake kind, const void *who) {
}

#endif
