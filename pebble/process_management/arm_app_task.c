/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! Runs a stored app's ARM Thumb image under the interpreter, in place of
//! the native entry call in app_manager.c's app task.

#include "arm_app_task.h"

#include "arm_thumb_interp.h"
#include "console/dbgserial.h"
#include "pbl/logging/logging.h"
#include "process_management/pebble_process_md.h"
#include "syscall/syscall.h"

#include <inttypes.h>

void arm_app_task_run(const ProcessContext *ctx, void *entry_point) {
  ArmInterpResult interp = {0};
  const uintptr_t image = (uintptr_t)ctx->load_start;
  const uint32_t code_bytes =
      (uint32_t)((uintptr_t)ctx->load_end - image);
  const uint32_t entry_offset = ((uintptr_t)entry_point & ~1u) - image;
  char line[128];
  dbgserial_putstr_fmt(line, sizeof(line), "[rv] arm_app: interpret '%s' virt=%" PRIu32
                                          " base=0x%" PRIx32,
                       process_metadata_get_name(ctx->app_md), code_bytes,
                       (uint32_t)image);
  PBL_LOG_INFO("arm_app interpret %s", process_metadata_get_name(ctx->app_md));
  const bool ran =
      arm_thumb_interp_run((void *)image, ctx->arm_guest_bytes, code_bytes,
                           entry_offset, UINT32_MAX, UINT32_MAX, &interp);
  dbgserial_putstr_fmt(line, sizeof(line),
                       "[rv] arm_app: %s stop=%s steps=%" PRIu32 " calls=%" PRIu32
                       " pc=0x%" PRIx32 " os=0x%" PRIx32,
                       ran && interp.stop == ARM_INTERP_EXIT ? "OK" : "FAIL",
                       ran ? arm_interp_stop_str(interp.stop) : "nrun", interp.steps,
                       interp.os_calls, interp.r[15], interp.os_target);
  if (!ran || interp.stop == ARM_INTERP_UNDEF || interp.stop == ARM_INTERP_FAULT) {
    dbgserial_putstr_fmt(line, sizeof(line),
                         "[rv] arm_app: undef insn=0x%04x 0x%04x pc=0x%" PRIx32,
                         interp.undef_insn, interp.undef_insn2,
                         interp.r[15]);
  }
  if (!ran || (interp.stop != ARM_INTERP_EXIT && interp.stop != ARM_INTERP_OS_CALL)) {
    sys_exit();
  }
}
