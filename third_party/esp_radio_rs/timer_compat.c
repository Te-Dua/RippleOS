/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * The new_timer calls the esp-radio crate makes for its esp_rtos_timer_*
 * (NimBLE callouts among them), on delayed work in the high priority system
 * work queue, which took over from the NewTimers task. A timer id is the
 * address of its state.
 */

#include <stdbool.h>
#include <stdint.h>

#include <pbl/kernel/malloc.h>
#include <pbl/kernel/thread.h>
#include <pbl/kernel/work.h>
#include <pbl/util/misc.h>

#define TIMER_START_FLAG_REPEATING 0x01u

typedef void (*prv_timer_cb_t)(void *data);

struct prv_timer {
  struct pbl_delayed_work work;
  prv_timer_cb_t cb;
  void *data;
  pbl_tick_t period;
  bool repeating;
};

static void prv_expired(struct pbl_work *work) {
  struct prv_timer *t = PBL_CONTAINER_OF(work, struct prv_timer, work.work);

  if (t->repeating) {
    pbl_delayed_work_schedule_next(&t->work, t->period);
  }
  t->cb(t->data);
}

uint32_t new_timer_create(void) {
  struct prv_timer *t = pbl_zalloc(sizeof(*t));
  if (t == nullptr) {
    return 0U;
  }
  pbl_delayed_work_init(&t->work, prv_expired);
  return (uint32_t)(uintptr_t)t;
}

bool new_timer_start(uint32_t timer, uint32_t timeout_ms, prv_timer_cb_t cb, void *cb_data,
                     uint32_t flags) {
  struct prv_timer *t = (struct prv_timer *)(uintptr_t)timer;

  pbl_delayed_work_cancel(&t->work);
  t->cb = cb;
  t->data = cb_data;
  t->period = pbl_ms_to_ticks(timeout_ms);
  t->repeating = (flags & TIMER_START_FLAG_REPEATING) != 0U;
  pbl_delayed_work_schedule(&pbl_sys_workq_high, &t->work, PBL_MSEC(timeout_ms));
  return true;
}

bool new_timer_stop(uint32_t timer) {
  struct prv_timer *t = (struct prv_timer *)(uintptr_t)timer;

  t->repeating = false;
  return pbl_delayed_work_cancel(&t->work);
}

bool new_timer_scheduled(uint32_t timer, uint32_t *expire_ms) {
  const struct prv_timer *t = (const struct prv_timer *)(uintptr_t)timer;

  if (expire_ms != nullptr) {
    *expire_ms = pbl_ticks_to_ms(pbl_delayed_work_remaining(&t->work));
  }
  return pbl_delayed_work_is_pending(&t->work);
}

void new_timer_delete(uint32_t timer) {
  struct prv_timer *t = (struct prv_timer *)(uintptr_t)timer;

  if (t == nullptr) {
    return;
  }
  t->repeating = false;
  // Its own callback may delete it, and cannot wait for itself to return.
  if (pbl_thread_current() == pbl_workq_get_thread(&pbl_sys_workq_high)) {
    pbl_delayed_work_cancel(&t->work);
  } else {
    pbl_delayed_work_cancel_sync(&t->work);
  }
  pbl_free(t);
}
