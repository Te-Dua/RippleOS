/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

//! Nothing per-thread beyond the saved stack pointer the portable backend
//! already holds: this core has no MPU to reprogram on a switch and no FPU
//! context to save. The member exists only because C has no empty struct.
struct pbl_arch_thread {
  uint32_t unused;
};

struct pbl_thread;

//! Single privilege level: the running thread is always pbl_cur.
extern struct pbl_thread *pbl_cur;

static inline struct pbl_thread *arch_cur_get(void) {
  return pbl_cur;
}
