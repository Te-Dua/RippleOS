/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "kernel.h"

#include <inttypes.h>
#include <stdbool.h>
#include <string.h>

#include <pbl/kernel/power_stats.h>
#include <pbl/kernel/thread.h>
#include <pbl/kernel/time.h>
#include <pbl/shell/shell.h>
#include <pbl/util/size.h>

#define THREADS_MAX 32U
#define WAKERS_MAX  48U

struct prv_thread_stats {
  uint32_t id;
  char name[PBL_THREAD_NAME_LEN];
  uint64_t cycles;
  uint32_t runs;
};

struct prv_waker {
  // A function, or for a timeout the thread's id.
  uintptr_t who;
  enum pbl_power_stats_wake kind;
  uint32_t count;
};

// Threads are keyed by id, so an app's thread that exits keeps its entry and
// the next one gets its own. What does not fit is counted in the last slot.
static struct prv_thread_stats s_threads[THREADS_MAX];
static struct prv_waker s_wakers[WAKERS_MAX];
static uint32_t s_switch_cycle;
static uint64_t s_start_ms;

static struct prv_thread_stats *prv_thread_stats(const struct pbl_thread *thread) {
  for (size_t i = 0U; i < THREADS_MAX - 1U; i++) {
    if (s_threads[i].id == thread->id) {
      return &s_threads[i];
    }
    if (s_threads[i].id == 0U) {
      s_threads[i].id = thread->id;
      memcpy(s_threads[i].name, thread->name, sizeof(s_threads[i].name));
      return &s_threads[i];
    }
  }
  return &s_threads[THREADS_MAX - 1U];
}

void pbl_power_stats_switch(struct pbl_thread *from, struct pbl_thread *to) {
  const uint32_t now = pbl_cycle_get_32();
  const uint32_t ran = now - s_switch_cycle;

  s_switch_cycle = now;
  // The idle thread's time is the idle states', which cpustats has.
  if (from == nullptr || from == sched_idle_thread()) {
    return;
  }
  struct prv_thread_stats *t = prv_thread_stats(from);
  t->cycles += ran;
  t->runs++;
}

void pbl_power_stats_wake(enum pbl_power_stats_wake kind, const void *who) {
  unsigned int key = arch_irq_lock();
  uintptr_t id = (uintptr_t)who;

  if (kind == PBL_POWER_STATS_TIMEOUT) {
    id = prv_thread_stats(who)->id;
  }

  struct prv_waker *w = &s_wakers[WAKERS_MAX - 1U];
  for (size_t i = 0U; i < WAKERS_MAX - 1U; i++) {
    if (s_wakers[i].count == 0U) {
      s_wakers[i].who = id;
      s_wakers[i].kind = kind;
      w = &s_wakers[i];
      break;
    }
    if (s_wakers[i].who == id && s_wakers[i].kind == kind) {
      w = &s_wakers[i];
      break;
    }
  }
  w->count++;
  arch_irq_unlock(key);
}

__attribute__((weak)) void pbl_soc_power_stats_print(const struct pbl_shell *sh,
                                                     uint64_t elapsed_ms) {
}
__attribute__((weak)) void pbl_soc_power_stats_reset(void) {
}

static bool prv_thread_alive(uint32_t id) {
  bool alive = false;
  unsigned int key = arch_irq_lock();
  for (const struct pbl_thread *t = pbl_all_threads; t != nullptr; t = t->backend.all_next) {
    if (t->id == id) {
      alive = true;
      break;
    }
  }
  arch_irq_unlock(key);
  return alive;
}

static const char *prv_thread_name(uint32_t id) {
  for (size_t i = 0U; i < THREADS_MAX - 1U; i++) {
    if (s_threads[i].id == id) {
      return s_threads[i].name;
    }
  }
  return "(other)";
}

static uint32_t prv_per_hour(uint64_t count, uint64_t elapsed_ms) {
  return elapsed_ms != 0U ? (uint32_t)(count * 3600000U / elapsed_ms) : 0U;
}

// Live counters, largest first; they may move on a little while printing.
static int prv_cmd_stats(const struct pbl_shell *sh, size_t argc, char **argv) {
  const uint64_t elapsed_ms = pbl_uptime_ms() - s_start_ms;
  const uint64_t cycles_per_ms = pbl_cycles_per_sec() / 1000U;
  uint64_t printed = 0U;

  pbl_shell_print(sh, "over %" PRIu32 " s", (uint32_t)(elapsed_ms / 1000U));

  pbl_shell_print(sh, "-- thread       run ms  %%x100   runs/h");
  for (;;) {
    size_t best = THREADS_MAX;
    for (size_t i = 0U; i < THREADS_MAX; i++) {
      if (s_threads[i].runs != 0U && (printed & (1ULL << i)) == 0U &&
          (best == THREADS_MAX || s_threads[i].cycles > s_threads[best].cycles)) {
        best = i;
      }
    }
    if (best == THREADS_MAX) {
      break;
    }
    printed |= 1ULL << best;
    const struct prv_thread_stats *t = &s_threads[best];
    const uint64_t ms = t->cycles / cycles_per_ms;
    pbl_shell_print(sh, "%-16.16s %9" PRIu32 " %5" PRIu32 " %8" PRIu32 "%s",
                    best == THREADS_MAX - 1U ? "(other)" : t->name, (uint32_t)ms,
                    elapsed_ms != 0U ? (uint32_t)(ms * 10000U / elapsed_ms) : 0U,
                    prv_per_hour(t->runs, elapsed_ms),
                    best != THREADS_MAX - 1U && !prv_thread_alive(t->id) ? " (exited)" : "");
  }

  static const char *const kinds[] = {"timer", "work", "timeout"};
  pbl_shell_print(sh, "-- wakeup                         /h     total");
  printed = 0U;
  for (;;) {
    size_t best = WAKERS_MAX;
    for (size_t i = 0U; i < WAKERS_MAX; i++) {
      if (s_wakers[i].count != 0U && (printed & (1ULL << i)) == 0U &&
          (best == WAKERS_MAX || s_wakers[i].count > s_wakers[best].count)) {
        best = i;
      }
    }
    if (best == WAKERS_MAX) {
      break;
    }
    printed |= 1ULL << best;
    const struct prv_waker *w = &s_wakers[best];
    if (best == WAKERS_MAX - 1U) {
      pbl_shell_print(sh, "%-7s %-16s %8" PRIu32 " %9" PRIu32, "other", "",
                      prv_per_hour(w->count, elapsed_ms), w->count);
    } else if (w->kind == PBL_POWER_STATS_TIMEOUT) {
      pbl_shell_print(sh, "%-7s %-16.16s %8" PRIu32 " %9" PRIu32, kinds[w->kind],
                      prv_thread_name((uint32_t)w->who), prv_per_hour(w->count, elapsed_ms),
                      w->count);
    } else {
      pbl_shell_print(sh, "%-7s 0x%08" PRIxPTR "       %8" PRIu32 " %9" PRIu32, kinds[w->kind],
                      w->who, prv_per_hour(w->count, elapsed_ms), w->count);
    }
  }

  pbl_soc_power_stats_print(sh, elapsed_ms);
  return 0;
}

static int prv_cmd_reset(const struct pbl_shell *sh, size_t argc, char **argv) {
  unsigned int key = arch_irq_lock();
  memset(s_threads, 0, sizeof(s_threads));
  memset(s_wakers, 0, sizeof(s_wakers));
  s_start_ms = pbl_uptime_ms();
  pbl_soc_power_stats_reset();
  arch_irq_unlock(key);
  return 0;
}

PBL_SHELL_SUBCMD_SET_CREATE(sub_power);
PBL_SHELL_SUBCMD_ADD(sub_power, stats, nullptr, "Run time and wakeups since boot or reset",
                     prv_cmd_stats, 0, 0);
PBL_SHELL_SUBCMD_ADD(sub_power, reset, nullptr, "Start counting again", prv_cmd_reset, 0, 0);
PBL_SHELL_CMD_REGISTER(power, sub_power, "Where the battery goes", nullptr);
