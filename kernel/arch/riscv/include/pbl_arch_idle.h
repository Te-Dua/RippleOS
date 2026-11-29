/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/kernel/compiler.h>

// WFI wakes on a pending interrupt even with MIE clear.
static PBL_ALWAYS_INLINE void arch_cpu_idle(void) {
  __asm volatile("wfi" ::: "memory");
}

// Deeper sleep is the SoC's, entered through its idle states.
static PBL_ALWAYS_INLINE void arch_cpu_idle_deep(void) {
  arch_cpu_idle();
}

// One CPU: nothing sends an event, so the wait ends on an interrupt.
static PBL_ALWAYS_INLINE void arch_cpu_wait_event_deep(void) {
  arch_cpu_idle();
}

static PBL_ALWAYS_INLINE void arch_cpu_send_event(void) {
}
