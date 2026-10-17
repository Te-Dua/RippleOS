/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "arm_thumb_isa.h"

#include <stdbool.h>
#include "applib/ui/menu_layer.h"
#include <stddef.h>
#include <stdint.h>

//! Execute Thumb from entry_offset in image[0..code_bytes).
//! image_bytes is the writable guest map (code + stack). Addresses outside
//! that map are treated as firmware: 32-bit reads are allowed, execution is
//! an OS call (jump-table / syscall shim).
//! If max_os_calls > 0, each OS call is forwarded as a RISC-V C function
//! with ARM r0–r3. The 64-bit return is written to r0/r1, and Thumb resumes
//! at LR. Guest stack is at the top of image_bytes (code_bytes..image_bytes).

bool arm_thumb_interp_run(void *image, size_t image_bytes, size_t code_bytes,
                          uint32_t entry_offset, uint32_t max_steps,
                          uint32_t max_os_calls, ArmInterpResult *out);

const char *arm_interp_stop_str(ArmInterpStop stop);

#if defined(CONFIG_RISCV)
bool arm_interp_guest_active(void);

//! True while a step loop is running guest instructions, rather than sitting in
//! a native call made on the guest's behalf.
//!
//! This is what process_manager asks instead of reading CONTROL.nPRIV: there is
//! no privilege split on RISC-V, so an interpreted app is safe to kill exactly
//! while its own code is what is executing.
bool arm_interp_guest_stepping(void);

//! Mark the start of a guest run in the breadcrumb that survives a reboot.
void arm_interp_crumb_start(int32_t app_id);

//! Report where the guest was when the watch last stopped responding, if it did. Cleared once read.
void arm_interp_report_last_crumb(void);
bool arm_interp_is_guest_fn(uint32_t addr);
uint64_t arm_interp_invoke(uint32_t thumb_fn, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3);
uint64_t arm_interp_invoke_ret8(uint32_t thumb_fn, uint32_t r0, uint32_t r1, uint32_t r2,
                                uint32_t r3);
bool arm_interp_call_if_guest(uint32_t addr, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3);
uint32_t arm_interp_wrap_fn(uint32_t addr);
MenuLayerCallbacks arm_interp_wrap_menu_callbacks(MenuLayerCallbacks cb);
uint32_t arm_interp_wrap_fn_ret8(uint32_t addr);
#define ARM_INTERP_WRAP_FP(fn) \
  ((__typeof__(fn))(uintptr_t)arm_interp_wrap_fn((uint32_t)(uintptr_t)(fn)))
#define ARM_INTERP_WRAP_FP_RET8(fn) \
  ((__typeof__(fn))(uintptr_t)arm_interp_wrap_fn_ret8((uint32_t)(uintptr_t)(fn)))
#define ARM_INTERP_CALL_OR(fn, a0, a1, a2, a3, native_stmt)                                    \
  do {                                                                                         \
    if (!arm_interp_call_if_guest((uint32_t)(uintptr_t)(fn), (uint32_t)(uintptr_t)(a0),        \
                                  (uint32_t)(uintptr_t)(a1), (uint32_t)(uintptr_t)(a2),        \
                                  (uint32_t)(uintptr_t)(a3))) {                                \
      native_stmt;                                                                             \
    }                                                                                          \
  } while (0)
#else
static inline bool arm_interp_guest_active(void) { return false; }
static inline bool arm_interp_guest_stepping(void) { return false; }
static inline void arm_interp_crumb_start(int32_t app_id) {}
static inline void arm_interp_report_last_crumb(void) {}
static inline bool arm_interp_is_guest_fn(uint32_t addr) {
  (void)addr;
  return false;
}
static inline uint32_t arm_interp_wrap_fn(uint32_t addr) { return addr; }
static inline uint32_t arm_interp_wrap_fn_ret8(uint32_t addr) { return addr; }
static inline bool arm_interp_call_if_guest(uint32_t addr, uint32_t r0, uint32_t r1, uint32_t r2,
                                            uint32_t r3) {
  (void)addr;
  (void)r0;
  (void)r1;
  (void)r2;
  (void)r3;
  return false;
}
#define arm_interp_wrap_menu_callbacks(cb) (cb)
#define ARM_INTERP_WRAP_FP(fn) (fn)
#define ARM_INTERP_WRAP_FP_RET8(fn) (fn)
#define ARM_INTERP_CALL_OR(fn, a0, a1, a2, a3, native_stmt) \
  do {                                                      \
    native_stmt;                                            \
  } while (0)
#endif
