/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * The FreeRTOS surface esp-radio's RTOS driver links against, on top of the
 * pbl kernel.
 *
 * The BLE controller ships as a prebuilt Rust staticlib whose RTOS driver
 * (crate/src/rtos.rs) declares these symbols. Rewriting it to call pbl_*
 * directly would mean editing and rebuilding vendored code for no gain: the
 * controller only cares that the primitives behave, not what they are called.
 * So this maps the dozen it actually uses onto the kernel's own.
 *
 * Only what the crate references is here. Anything it does not call is
 * deliberately absent rather than stubbed, so a future version that reaches
 * for more fails at link time instead of silently misbehaving.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "kernel/pbl_malloc.h"
#include "pbl/kernel/msgq.h"
#include "pbl/kernel/sched.h"
#include "pbl/kernel/sem.h"
#include "pbl/kernel/thread.h"

#define pdTRUE 1
#define pdFALSE 0

// FreeRTOS hands out one opaque handle type for queues and semaphores alike,
// so the tag says which of the two a handle really is.
enum obj_kind { OBJ_QUEUE, OBJ_SEM };

struct obj {
  enum obj_kind kind;
  union {
    struct {
      struct pbl_msgq q;
      void *buf;
    } queue;
    struct pbl_sem sem;
  };
};

// The controller's own threads. Their stacks come from the kernel heap, which
// is what FreeRTOS did for them before.
struct compat_task {
  struct pbl_thread thread;
  void *stack;
};

static pbl_timeout_t prv_timeout(uint32_t ticks) {
  // The crate passes the FreeRTOS "wait forever" value as all-ones.
  if (ticks == UINT32_MAX) {
    return PBL_FOREVER;
  }
  return PBL_TICKS(ticks);
}

// ---- tasks ------------------------------------------------------------------

//! Set by the crate's portYIELD_FROM_ISR(); the kernel already asks for a
//! switch when an ISR wakes a thread, so nothing reads this. It exists because
//! the crate declares it.
int32_t xPendingYield;

int32_t xTaskGenericCreate(void (*code)(void *), const char *name, uint16_t stack_words,
                           void *param, uint32_t prio, void **out, void *stack_buffer,
                           const void *regions) {
  (void)regions;

  struct compat_task *t = kernel_malloc_check(sizeof(*t));
  size_t stack_size = (size_t)stack_words * sizeof(uint32_t);

  if (stack_buffer != NULL) {
    t->stack = NULL;  // caller owns it
  } else {
    stack_buffer = kernel_malloc_check(stack_size);
    t->stack = stack_buffer;
  }

  struct pbl_thread_attr attr = {
      .name = name,
      .entry = code,
      .arg = param,
      // FreeRTOS priorities count from the idle task, same as the kernel's.
      .prio = (pbl_prio_t)prio,
      .privileged = true,
      .stack = stack_buffer,
      .stack_size = stack_size,
  };
  if (pbl_thread_create(&t->thread, &attr) != 0) {
    return pdFALSE;
  }
  if (out != NULL) {
    *out = t;
  }
  return pdTRUE;
}

void vTaskDelete(void *task) {
  struct compat_task *t = task;
  pbl_thread_abort(t ? &t->thread : NULL);
  // A thread cannot free its own stack while running on it; the controller
  // only deletes threads it created and then never reuses the handle.
  if (t != NULL && t->stack != NULL) {
    kernel_free(t->stack);
    t->stack = NULL;
  }
}

void *xTaskGetCurrentTaskHandle(void) { return pbl_thread_current(); }

uint32_t uxTaskPriorityGet(void *task) {
  struct pbl_thread *t = task ? &((struct compat_task *)task)->thread : pbl_thread_current();
  return (uint32_t)pbl_thread_prio_get(t);
}

void vTaskPrioritySet(void *task, uint32_t prio) {
  struct pbl_thread *t = task ? &((struct compat_task *)task)->thread : pbl_thread_current();
  pbl_thread_prio_set(t, (pbl_prio_t)prio);
}

void vTaskDelay(uint32_t ticks) { pbl_thread_sleep(PBL_TICKS(ticks)); }

void vPortYield(void) { pbl_thread_yield(); }

// ---- queues -----------------------------------------------------------------

void *xQueueGenericCreate(uint32_t len, uint32_t item_size, uint8_t kind) {
  (void)kind;
  struct obj *o = kernel_malloc_check(sizeof(*o));
  o->kind = OBJ_QUEUE;
  o->queue.buf = kernel_malloc_check((size_t)len * item_size);
  pbl_msgq_init(&o->queue.q, o->queue.buf, item_size, len);
  return o;
}

int32_t xQueueGenericSend(void *q, const void *item, uint32_t ticks, int32_t pos) {
  struct obj *o = q;
  // FreeRTOS semaphores are queues: xSemaphoreGive() is a macro over this.
  if (o->kind == OBJ_SEM) {
    pbl_sem_give(&o->sem);
    return pdTRUE;
  }
  // pos != 0 is "send to front" in FreeRTOS.
  int rc = pos ? pbl_msgq_put_front(&o->queue.q, item, prv_timeout(ticks))
               : pbl_msgq_put(&o->queue.q, item, prv_timeout(ticks));
  return rc == 0 ? pdTRUE : pdFALSE;
}

int32_t xQueueGenericSendFromISR(void *q, const void *item, int32_t *woken, int32_t pos) {
  struct obj *o = q;
  if (o->kind == OBJ_SEM) {
    pbl_sem_give(&o->sem);
    if (woken != NULL) {
      *woken = pdFALSE;
    }
    return pdTRUE;
  }
  int rc = pos ? pbl_msgq_put_front(&o->queue.q, item, PBL_NO_WAIT)
               : pbl_msgq_put(&o->queue.q, item, PBL_NO_WAIT);
  if (woken != NULL) {
    // The kernel requests its own switch on wake; nothing for the caller to do.
    *woken = pdFALSE;
  }
  return rc == 0 ? pdTRUE : pdFALSE;
}

int32_t xQueueGenericReceive(void *q, void *buf, uint32_t ticks, int32_t just_peeking) {
  struct obj *o = q;
  // xSemaphoreTake() is a macro over this one.
  if (o->kind == OBJ_SEM) {
    return pbl_sem_take(&o->sem, prv_timeout(ticks)) == 0 ? pdTRUE : pdFALSE;
  }
  int rc = just_peeking ? pbl_msgq_peek(&o->queue.q, buf)
                        : pbl_msgq_get(&o->queue.q, buf, prv_timeout(ticks));
  return rc == 0 ? pdTRUE : pdFALSE;
}

int32_t xQueueReceiveFromISR(void *q, void *buf, int32_t *woken) {
  struct obj *o = q;
  if (o->kind == OBJ_SEM) {
    int src = pbl_sem_take(&o->sem, PBL_NO_WAIT);
    if (woken != NULL) {
      *woken = pdFALSE;
    }
    return src == 0 ? pdTRUE : pdFALSE;
  }
  int rc = pbl_msgq_get(&o->queue.q, buf, PBL_NO_WAIT);
  if (woken != NULL) {
    *woken = pdFALSE;
  }
  return rc == 0 ? pdTRUE : pdFALSE;
}

void vQueueDelete(void *q) {
  struct obj *o = q;
  if (o == NULL) {
    return;
  }
  if (o->kind == OBJ_QUEUE) {
    pbl_msgq_deinit(&o->queue.q);
    kernel_free(o->queue.buf);
  } else {
    pbl_sem_deinit(&o->sem);
  }
  kernel_free(o);
}

uint32_t uxQueueMessagesWaiting(void *q) {
  struct obj *o = q;
  if (o->kind == OBJ_SEM) {
    return pbl_sem_count(&o->sem);
  }
  return pbl_msgq_num_used(&o->queue.q);
}

// ---- semaphores -------------------------------------------------------------

void *xQueueCreateCountingSemaphore(uint32_t max, uint32_t initial) {
  struct obj *o = kernel_malloc_check(sizeof(*o));
  o->kind = OBJ_SEM;
  pbl_sem_init(&o->sem, initial, max);
  return o;
}

int32_t xQueueGiveFromISR(void *q, int32_t *woken) {
  struct obj *o = q;
  pbl_sem_give(&o->sem);
  if (woken != NULL) {
    *woken = pdFALSE;
  }
  return pdTRUE;
}
