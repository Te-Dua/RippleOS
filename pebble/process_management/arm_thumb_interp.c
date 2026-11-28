/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "arm_thumb_interp.h"

#include "arm_thumb_isa.h"

#include "applib/app.h"
#include "applib/app_glance.h"
#include "applib/app_timer.h"
#include "applib/accel_service.h"
#include "applib/app_message/app_message.h"
#include "applib/app_focus_service.h"
#include "applib/battery_state_service.h"
#include "applib/connection_service.h"
#include "applib/tick_timer_service.h"
#include "applib/touch_service.h"
#include "applib/compass_service.h"
#include "applib/health_service.h"
#include "applib/app_worker.h"
#include "applib/app_wakeup.h"
#include "applib/backlight_service.h"
#include "applib/ui/action_bar_layer.h"
#include "applib/ui/action_menu_hierarchy.h"
#include "applib/ui/click.h"
#include "applib/ui/number_window.h"
#include "applib/ui/recognizer/pan.h"
#include "applib/ui/recognizer/recognizer.h"
#include "applib/ui/recognizer/swipe.h"
#include "applib/ui/recognizer/tap.h"
#include "applib/ui/speaker.h"
#include "applib/app_sync/app_sync.h"
#include "applib/graphics/gdraw_command_list.h"
#include "applib/voice/dictation_session.h"
#include <applib/dict.h>
#include "applib/graphics/gpath.h"
#include "process_management/sdk_call_names.auto.h"

extern const void *const g_pbl_system_tbl[];
#include "applib/graphics/graphics_circle.h"
#include "applib/graphics/gtypes.h"
#include "applib/ui/animation.h"
#include "applib/ui/app_window_stack.h"
#include "applib/ui/layer.h"
#include "applib/ui/menu_layer.h"
#include "applib/legacy2/ui/menu_layer_legacy2.h"
#include "applib/ui/selection_layer.h"
#include "applib/ui/window.h"
#include "applib/unobstructed_area_service.h"
#include "console/dbgserial.h"
#include "process_management/process_regions.h"

#include <inttypes.h>
#include <stdint.h>
#include <string.h>


typedef uint64_t (*ArmSyscallFn8)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                                  uint32_t, uint32_t);

static ArmCpu s_cpu;
static bool s_cpu_live;
// How deep we are in guest code. Raised while a step loop is running guest
// instructions and lowered across a native call out of the guest, so a nested
// callback (firmware -> arm_interp_invoke -> guest) counts correctly.
//
// This stands in for CONTROL.nPRIV on ARM: process_manager cannot read a
// privilege bit here, and "inside an OS call" is not the same question, since
// app_event_loop is itself dispatched as an OS call and stays on the stack for
// the app's whole life. See arm_interp_guest_stepping().
static uint32_t s_guest_stepping;

#define ARM_CB_SLOTS 64
static uint32_t s_cb_arm[ARM_CB_SLOTS];
static bool s_cb_ret8[ARM_CB_SLOTS];

#define ARM_CB_THUNK(n)                                                                        \
  static uint64_t prv_cb_thunk_##n(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {       \
    return s_cb_ret8[n] ? arm_interp_invoke_ret8(s_cb_arm[n], a0, a1, a2, a3)                   \
                        : arm_interp_invoke(s_cb_arm[n], a0, a1, a2, a3);                      \
  }
ARM_CB_THUNK(0)
ARM_CB_THUNK(1)
ARM_CB_THUNK(2)
ARM_CB_THUNK(3)
ARM_CB_THUNK(4)
ARM_CB_THUNK(5)
ARM_CB_THUNK(6)
ARM_CB_THUNK(7)
ARM_CB_THUNK(8)
ARM_CB_THUNK(9)
ARM_CB_THUNK(10)
ARM_CB_THUNK(11)
ARM_CB_THUNK(12)
ARM_CB_THUNK(13)
ARM_CB_THUNK(14)
ARM_CB_THUNK(15)
ARM_CB_THUNK(16)
ARM_CB_THUNK(17)
ARM_CB_THUNK(18)
ARM_CB_THUNK(19)
ARM_CB_THUNK(20)
ARM_CB_THUNK(21)
ARM_CB_THUNK(22)
ARM_CB_THUNK(23)
ARM_CB_THUNK(24)
ARM_CB_THUNK(25)
ARM_CB_THUNK(26)
ARM_CB_THUNK(27)
ARM_CB_THUNK(28)
ARM_CB_THUNK(29)
ARM_CB_THUNK(30)
ARM_CB_THUNK(31)
ARM_CB_THUNK(32)
ARM_CB_THUNK(33)
ARM_CB_THUNK(34)
ARM_CB_THUNK(35)
ARM_CB_THUNK(36)
ARM_CB_THUNK(37)
ARM_CB_THUNK(38)
ARM_CB_THUNK(39)
ARM_CB_THUNK(40)
ARM_CB_THUNK(41)
ARM_CB_THUNK(42)
ARM_CB_THUNK(43)
ARM_CB_THUNK(44)
ARM_CB_THUNK(45)
ARM_CB_THUNK(46)
ARM_CB_THUNK(47)
ARM_CB_THUNK(48)
ARM_CB_THUNK(49)
ARM_CB_THUNK(50)
ARM_CB_THUNK(51)
ARM_CB_THUNK(52)
ARM_CB_THUNK(53)
ARM_CB_THUNK(54)
ARM_CB_THUNK(55)
ARM_CB_THUNK(56)
ARM_CB_THUNK(57)
ARM_CB_THUNK(58)
ARM_CB_THUNK(59)
ARM_CB_THUNK(60)
ARM_CB_THUNK(61)
ARM_CB_THUNK(62)
ARM_CB_THUNK(63)
#undef ARM_CB_THUNK

static uint64_t (*const s_cb_thunks[ARM_CB_SLOTS])(uint32_t, uint32_t, uint32_t, uint32_t) = {
    prv_cb_thunk_0,  prv_cb_thunk_1,  prv_cb_thunk_2,  prv_cb_thunk_3,  prv_cb_thunk_4,
    prv_cb_thunk_5,  prv_cb_thunk_6,  prv_cb_thunk_7,  prv_cb_thunk_8,  prv_cb_thunk_9,
    prv_cb_thunk_10, prv_cb_thunk_11, prv_cb_thunk_12, prv_cb_thunk_13, prv_cb_thunk_14,
    prv_cb_thunk_15, prv_cb_thunk_16, prv_cb_thunk_17, prv_cb_thunk_18, prv_cb_thunk_19,
    prv_cb_thunk_20, prv_cb_thunk_21, prv_cb_thunk_22, prv_cb_thunk_23, prv_cb_thunk_24,
    prv_cb_thunk_25, prv_cb_thunk_26, prv_cb_thunk_27, prv_cb_thunk_28, prv_cb_thunk_29,
    prv_cb_thunk_30, prv_cb_thunk_31, prv_cb_thunk_32, prv_cb_thunk_33, prv_cb_thunk_34,
    prv_cb_thunk_35, prv_cb_thunk_36, prv_cb_thunk_37, prv_cb_thunk_38, prv_cb_thunk_39,
    prv_cb_thunk_40, prv_cb_thunk_41, prv_cb_thunk_42, prv_cb_thunk_43, prv_cb_thunk_44,
    prv_cb_thunk_45, prv_cb_thunk_46, prv_cb_thunk_47, prv_cb_thunk_48, prv_cb_thunk_49,
    prv_cb_thunk_50, prv_cb_thunk_51, prv_cb_thunk_52, prv_cb_thunk_53, prv_cb_thunk_54,
    prv_cb_thunk_55, prv_cb_thunk_56, prv_cb_thunk_57, prv_cb_thunk_58, prv_cb_thunk_59,
    prv_cb_thunk_60, prv_cb_thunk_61, prv_cb_thunk_62, prv_cb_thunk_63,
};

static uint32_t prv_wrap_guest_fn_ex(uint32_t addr, bool ret8) {
  if (!s_cpu_live || addr == 0) {
    return addr;
  }
  const uint32_t even = addr & ~1u;
  if (!arm_isa_in_code(&s_cpu, even, 2)) {
    return addr;
  }
  for (int i = 0; i < ARM_CB_SLOTS; ++i) {
    if ((s_cb_arm[i] == even || s_cb_arm[i] == (even | 1u)) && s_cb_ret8[i] == ret8) {
      return (uint32_t)(uintptr_t)s_cb_thunks[i];
    }
  }
  for (int i = 0; i < ARM_CB_SLOTS; ++i) {
    if (s_cb_arm[i] == 0) {
      s_cb_arm[i] = even | 1u;
      s_cb_ret8[i] = ret8;
      static char line[96];
      dbgserial_putstr_fmt(line, sizeof(line),
                           "[rv] arm_app: wrap%s fn 0x%" PRIx32 " -> 0x%" PRIx32,
                           ret8 ? " ret8" : "", addr, (uint32_t)(uintptr_t)s_cb_thunks[i]);
      return (uint32_t)(uintptr_t)s_cb_thunks[i];
    }
  }
  dbgserial_putstr("[rv] arm_app: callback slot exhausted");
  return addr;
}

//! Where the guest was, carried across a reboot in .noinit.
//!
//! A wedged guest produces no console output at all -- the watch stops draining its USB endpoint,
//! so the heartbeat below never reaches a host. The same two words written to memory that survives
//! a reset can be read back afterwards, which is the only way to find out where an app that hangs
//! the watch was executing.
#define ARM_CRUMB_MAGIC 0xA124B0DU

static struct {
  uint32_t magic;
  uint32_t pc;
  uint32_t sp;
  uint32_t steps;
  uint32_t last_os_target;
  int32_t app_id;
} s_arm_crumb PBL_SECTION(".noinit");

void arm_interp_crumb_start(int32_t app_id) {
  s_arm_crumb = (__typeof__(s_arm_crumb)) {
    .magic = ARM_CRUMB_MAGIC,
    .app_id = app_id,
  };
}

void arm_interp_report_last_crumb(void) {
  if (s_arm_crumb.magic != ARM_CRUMB_MAGIC) {
    return;
  }
  char line[110];
  dbgserial_putstr_fmt(line, sizeof(line),
                       "[rv] arm_app: last boot ran app %d to pc=0x%" PRIx32 " sp=0x%" PRIx32
                       " steps=%" PRIu32 " last_os=0x%" PRIx32,
                       (int)s_arm_crumb.app_id, s_arm_crumb.pc, s_arm_crumb.sp, s_arm_crumb.steps,
                       s_arm_crumb.last_os_target);
  /* Deliberately not cleared here. Boot diagnostics run about a second before a host that reset
   * the watch can reattach to the console, so the line is easy to miss; it is reported again from
   * the launcher's bring-up, and only a new guest run overwrites it. */
}

static uint32_t prv_wrap_guest_fn(uint32_t addr) {
  return prv_wrap_guest_fn_ex(addr, false);
}

static void prv_wrap_fn_words(uint32_t *words, unsigned n) {
  for (unsigned i = 0; i < n; ++i) {
    words[i] = prv_wrap_guest_fn(words[i]);
  }
}

/* Which arguments of an SDK entry point are guest callbacks: bit N means
 * argument N (r0-r3, then stack words) holds a function pointer needing a
 * thunk. Anything absent from this table gets no wrapping at all.
 *
 * The old rule was "wrap every odd-valued argument", on the grounds that Thumb
 * function pointers have bit 0 set. They do -- but so does any other odd word,
 * and string literals are byte-aligned, so about half of them sit at odd
 * addresses. A watchface calling strftime(buf, n, "%d", t) had its format
 * string replaced by a trampoline whenever "%d" happened to land on an odd
 * address, and silently formatted nothing.
 *
 * Callback-taking APIs that pass their handlers inside a by-value struct are
 * handled separately, further down, by comparing os_target directly. */
static uint32_t prv_callback_arg_mask(uint32_t target) {
  const uintptr_t t = (uintptr_t)target;
#define ARM_CB_ARGS(fn, mask)                 \
  if (t == (uintptr_t)(void *)&(fn)) {        \
    return (mask);                            \
  }
  ARM_CB_ARGS(app_timer_register, 1u << 1);
  ARM_CB_ARGS(tick_timer_service_subscribe, 1u << 1);
  ARM_CB_ARGS(battery_state_service_subscribe, 1u << 0);
  ARM_CB_ARGS(bluetooth_connection_service_subscribe, 1u << 0);
  ARM_CB_ARGS(accel_data_service_subscribe, 1u << 1);
  ARM_CB_ARGS(accel_tap_service_subscribe, 1u << 0);
  ARM_CB_ARGS(app_focus_service_subscribe, 1u << 0);
  ARM_CB_ARGS(layer_set_update_proc, 1u << 1);
  ARM_CB_ARGS(window_set_click_config_provider, 1u << 1);
  ARM_CB_ARGS(window_set_click_config_provider_with_context, 1u << 1);
  ARM_CB_ARGS(window_single_click_subscribe, 1u << 1);
  ARM_CB_ARGS(window_single_repeating_click_subscribe, 1u << 2);
  ARM_CB_ARGS(window_long_click_subscribe, (1u << 2) | (1u << 3));
  ARM_CB_ARGS(window_raw_click_subscribe, (1u << 1) | (1u << 2));
  ARM_CB_ARGS(window_multi_click_subscribe, 1u << 5);
  /* Touch. The app-facing touch service is newer than most of this list, and an app written for a
   * touchscreen watch reaches it as its only input path -- an unwrapped handler here means the
   * firmware calls a guest address directly, which on this core is an instruction fetch from data
   * RAM. Calculator (Time 2 build) is exactly that app. */
  ARM_CB_ARGS(touch_service_subscribe, 1u << 0);
  ARM_CB_ARGS(action_bar_layer_set_click_config_provider, 1u << 1);
  ARM_CB_ARGS(compass_service_subscribe, 1u << 0);
  ARM_CB_ARGS(health_service_events_subscribe, 1u << 0);
  ARM_CB_ARGS(accel_raw_data_service_subscribe, 1u << 1);
  ARM_CB_ARGS(app_worker_message_subscribe, 1u << 0);
  ARM_CB_ARGS(app_wakeup_service_subscribe, 1u << 0);
  ARM_CB_ARGS(backlight_service_subscribe, 1u << 0);
  ARM_CB_ARGS(app_message_register_inbox_received, 1u << 0);
  ARM_CB_ARGS(app_message_register_inbox_dropped, 1u << 0);
  ARM_CB_ARGS(app_message_register_outbox_sent, 1u << 0);
  ARM_CB_ARGS(app_message_register_outbox_failed, 1u << 0);
  /* Callbacks the bridge used to miss entirely. Each of these takes a bare function pointer in a
   * register or on the stack, so a mask entry is all that is needed; without one the firmware
   * stores the guest's ARM address and later calls it as native RISC-V code. Bit N is argument N
   * in AAPCS word order: r0-r3, then stack words. */
  ARM_CB_ARGS(action_menu_hierarchy_destroy, 1u << 1);
  ARM_CB_ARGS(action_menu_level_add_action, 1u << 2);
  ARM_CB_ARGS(animation_set_custom_curve, 1u << 1);
  /* AppFocusHandlers is two pointers, so ARM and RISC-V both pass it in two registers. */
  ARM_CB_ARGS(app_focus_service_subscribe_handlers, (1u << 0) | (1u << 1));
  ARM_CB_ARGS(app_sync_init, (1u << 5) | (1u << 6));
  ARM_CB_ARGS(dict_merge, 1u << 4);
  ARM_CB_ARGS(dict_serialize_tuplets, 1u << 0);
  ARM_CB_ARGS(dictation_session_create, 1u << 1);
  ARM_CB_ARGS(gdraw_command_list_iterate, 1u << 1);
  /* time_t is a 32-bit long here and in the ARM SDK, so start and end are one word each. */
  ARM_CB_ARGS(health_service_activities_iterate, 1u << 4);
  ARM_CB_ARGS(speaker_set_finish_callback, 1u << 0);
  /* The gesture recognizers. A touch app that builds its own gestures reaches these and nothing
   * else, the same way Calculator reaches touch_service_subscribe. */
  ARM_CB_ARGS(pan_recognizer_create, 1u << 0);
  ARM_CB_ARGS(swipe_recognizer_create, 1u << 0);
  ARM_CB_ARGS(tap_recognizer_create, 1u << 0);
  ARM_CB_ARGS(recognizer_set_simultaneous_with, 1u << 1);
#undef ARM_CB_ARGS
  return 0u;
}

static void prv_wrap_guest_fn_args(uint32_t *words, unsigned n, uint32_t mask) {
  for (unsigned i = 0; i < n; ++i) {
    if ((mask & (1u << i)) && (words[i] & 1u)) {
      words[i] = prv_wrap_guest_fn(words[i]);
    }
  }
}

static bool prv_read_guest32(ArmCpu *cpu, uint32_t addr, uint32_t *out) {
  if (!arm_isa_in_mem(cpu, addr, 4)) {
    return false;
  }
  memcpy(out, cpu->image + (addr - cpu->image_base), sizeof(*out));
  return true;
}

static bool prv_resume_lr(ArmCpu *cpu) {
  const uint32_t dest = cpu->r[ARM_LR] & ~1u;
  if (dest == 0) {
    cpu->stop = ARM_INTERP_EXIT;
    return false;
  }
  if (!arm_isa_in_code(cpu, dest, 2)) {
    return false;
  }
  cpu->r[ARM_PC] = dest;
  cpu->stop = ARM_INTERP_LIMIT;
  return true;
}

// ARM AAPCS vs RISC-V ILP32:
//  * 8-byte struct returns: ARM hidden pointer in r0, RISC-V a0:a1
//  * structs > 8 bytes as args: ARM by-value in registers/stack, RISC-V by-ref
// 8-byte args and 4-byte returns (GPoint, GSize, BatteryChargeState) match.

static void prv_collect_arg_words(ArmCpu *cpu, uint32_t first_reg, uint32_t nwords,
                                  uint32_t *out) {
  for (uint32_t i = 0; i < nwords; ++i) {
    const uint32_t reg = first_reg + i;
    if (reg < 4) {
      out[i] = cpu->r[reg];
    } else if (!prv_read_guest32(cpu, cpu->r[ARM_SP] + 4u * (reg - 4u), &out[i])) {
      out[i] = 0;
    }
  }
}

static bool prv_is_ret8(uint32_t dest) {
  static const uint32_t fns[] = {
      (uint32_t)(uintptr_t)layer_get_bounds_by_value,
      (uint32_t)(uintptr_t)layer_get_frame_by_value,
      (uint32_t)(uintptr_t)layer_get_unobstructed_bounds_by_value,
      (uint32_t)(uintptr_t)layer_convert_rect_to_screen,
      (uint32_t)(uintptr_t)grect_crop,
      (uint32_t)(uintptr_t)grect_union,
      (uint32_t)(uintptr_t)grect_inset,
      (uint32_t)(uintptr_t)grect_inset_internal,
      (uint32_t)(uintptr_t)grect_centered_from_polar,
      (uint32_t)(uintptr_t)grect_to_global_coordinates,
      (uint32_t)(uintptr_t)grect_to_local_coordinates,
      (uint32_t)(uintptr_t)gbitmap_get_bounds,
      (uint32_t)(uintptr_t)gbitmap_get_data_row_info,
      (uint32_t)(uintptr_t)gpath_outer_rect,
      (uint32_t)(uintptr_t)animation_get_handlers,
  };
  for (size_t i = 0; i < sizeof(fns) / sizeof(fns[0]); ++i) {
    if (dest == fns[i]) {
      return true;
    }
  }
  return false;
}

static const char *prv_sdk_call_name(uint32_t addr);

static const char *prv_name_or(const char *name) {
  return name ? name : "?";
}

static bool prv_call_ret8(ArmCpu *cpu, ArmSyscallFn8 fn, uint32_t dest, uint32_t a1, uint32_t a2,
                          uint32_t a3, const uint32_t extra[8]) {
  const uint64_t rv = fn(a1, a2, a3, extra[0], extra[1], extra[2], extra[3], extra[4]);
  uint32_t words[2] = {(uint32_t)rv, (uint32_t)(rv >> 32)};
  if (!arm_isa_copy_to(cpu, dest, words, sizeof(words))) {
    cpu->fault_line = (uint16_t)__LINE__;
    cpu->stop = ARM_INTERP_FAULT;
    return false;
  }
  {
    static int s_ret8_log;
    static char line[112];
    if (s_ret8_log < 64) {
      dbgserial_putstr_fmt(line, sizeof(line),
                           "[rv] arm_app: ret8 %s {%d,%d %d,%d}",
                           prv_name_or(prv_sdk_call_name((uint32_t)(uintptr_t)fn)),
                           (int)(int16_t)(words[0] & 0xffffu), (int)(int16_t)(words[0] >> 16),
                           (int)(int16_t)(words[1] & 0xffffu), (int)(int16_t)(words[1] >> 16));
      s_ret8_log++;
    }
  }
  cpu->r[0] = dest;
  cpu->r[1] = words[1];
  return prv_resume_lr(cpu);
}

static bool prv_load_fn_words(ArmCpu *cpu, uint32_t first_reg, uint32_t nwords, uint32_t *out) {
  const uint32_t hint = cpu->r[first_reg];
  if ((hint & 3u) == 0 && arm_isa_in_mem(cpu, hint, nwords * 4u)) {
    for (uint32_t i = 0; i < nwords; ++i) {
      if (!prv_read_guest32(cpu, hint + 4u * i, &out[i])) {
        out[i] = 0;
      }
    }
    return true;
  }
  prv_collect_arg_words(cpu, first_reg, nwords, out);
  return true;
}

static bool prv_call_window_handlers(ArmCpu *cpu) {
  uint32_t fns[4];
  prv_load_fn_words(cpu, 1, 4, fns);
  prv_wrap_fn_words(fns, 4);
  WindowHandlers handlers = {0};
  memcpy(&handlers, fns, sizeof(handlers));
  window_set_window_handlers_by_value((Window *)(uintptr_t)cpu->r[0], handlers);
  cpu->r[0] = 0;
  cpu->r[1] = 0;
  return prv_resume_lr(cpu);
}

static bool prv_call_menu_callbacks(ArmCpu *cpu) {
  uint32_t fns[sizeof(MenuLayerCallbacks) / 4];
  prv_load_fn_words(cpu, 2, (uint32_t)(sizeof(fns) / sizeof(fns[0])), fns);
  prv_wrap_fn_words(fns, (unsigned)(sizeof(fns) / sizeof(fns[0])));
  MenuLayerCallbacks callbacks;
  memcpy(&callbacks, fns, sizeof(callbacks));
  menu_layer_set_callbacks_by_value((MenuLayer *)(uintptr_t)cpu->r[0],
                                    (void *)(uintptr_t)cpu->r[1], callbacks);
  cpu->r[0] = 0;
  cpu->r[1] = 0;
  return prv_resume_lr(cpu);
}

//! animation_set_handlers(Animation *, AnimationHandlers, void *ctx). The handlers ride in a
//! by-value struct, so they arrive in r1/r2 and never pass through the argument wrapping that
//! plain function-pointer arguments get -- the firmware would then call a guest address directly
//! when the animation starts or stops.
static bool prv_call_animation_handlers(ArmCpu *cpu) {
  uint32_t fns[sizeof(AnimationHandlers) / 4];
  prv_load_fn_words(cpu, 1, (uint32_t)(sizeof(fns) / sizeof(fns[0])), fns);
  prv_wrap_fn_words(fns, (unsigned)(sizeof(fns) / sizeof(fns[0])));
  AnimationHandlers handlers;
  memcpy(&handlers, fns, sizeof(handlers));
  animation_set_handlers((Animation *)(uintptr_t)cpu->r[0], handlers,
                         (void *)(uintptr_t)cpu->r[3]);
  cpu->r[0] = 0;
  cpu->r[1] = 0;
  return prv_resume_lr(cpu);
}

static bool prv_call_unobstructed_handlers(ArmCpu *cpu) {
  uint32_t fns[3];
  uint32_t context = cpu->r[3];
  prv_load_fn_words(cpu, 0, 3, fns);
  prv_wrap_fn_words(fns, 3);
  if ((cpu->r[0] & 3u) == 0 && arm_isa_in_mem(cpu, cpu->r[0], sizeof(UnobstructedAreaHandlers))) {
    context = cpu->r[1];
  }
  UnobstructedAreaHandlers handlers = {0};
  memcpy(&handlers, fns, sizeof(handlers));
  app_unobstructed_area_service_subscribe(handlers, (void *)(uintptr_t)context);
  cpu->r[0] = 0;
  cpu->r[1] = 0;
  return prv_resume_lr(cpu);
}

static bool prv_call_selection_callbacks(ArmCpu *cpu) {
  uint32_t fns[sizeof(SelectionLayerCallbacks) / 4];
  prv_load_fn_words(cpu, 2, (uint32_t)(sizeof(fns) / sizeof(fns[0])), fns);
  prv_wrap_fn_words(fns, (unsigned)(sizeof(fns) / sizeof(fns[0])));
  SelectionLayerCallbacks callbacks;
  memcpy(&callbacks, fns, sizeof(callbacks));
  selection_layer_set_callbacks((SelectionLayer *)(uintptr_t)cpu->r[0],
                                (void *)(uintptr_t)cpu->r[1], callbacks);
  cpu->r[0] = 0;
  cpu->r[1] = 0;
  return prv_resume_lr(cpu);
}

static bool prv_call_menu_callbacks_legacy2(ArmCpu *cpu, bool deprecated) {
  /* The SDK 2.x menu callbacks: eleven function pointers, passed by value. Both spellings have
   * the same layout, and at 44 bytes both are over the two-word limit that makes RISC-V pass a
   * struct by reference, so the generic path would read the first callback as the struct's
   * address. An SDK 2.x app with a menu reaches one of these and nothing else. */
  uint32_t fns[sizeof(MenuLayerCallbacksLegacy2) / 4];
  const unsigned nfns = (unsigned)(sizeof(fns) / sizeof(fns[0]));
  prv_load_fn_words(cpu, 2, nfns, fns);
  prv_wrap_fn_words(fns, nfns);
  MenuLayer *menu_layer = (MenuLayer *)(uintptr_t)cpu->r[0];
  void *context = (void *)(uintptr_t)cpu->r[1];
  if (deprecated) {
    MenuLayerCallbacksLegacy2__deprecated callbacks;
    memcpy(&callbacks, fns, sizeof(callbacks));
    menu_layer_legacy2_set_callbacks__deprecated(menu_layer, context, callbacks);
  } else {
    MenuLayerCallbacksLegacy2 callbacks;
    memcpy(&callbacks, fns, sizeof(callbacks));
    menu_layer_legacy2_set_callbacks(menu_layer, context, callbacks);
  }
  cpu->r[0] = 0;
  cpu->r[1] = 0;
  return prv_resume_lr(cpu);
}

static bool prv_call_number_window_create(ArmCpu *cpu) {
  /* NumberWindowCallbacks is three pointers. ARM passes those twelve bytes by value in r1-r3;
   * RISC-V ILP32 passes anything over two words by reference, so the generic path would hand
   * the first callback over as the struct address. Rebuild the struct here. */
  uint32_t fns[sizeof(NumberWindowCallbacks) / 4];
  prv_load_fn_words(cpu, 1, (uint32_t)(sizeof(fns) / sizeof(fns[0])), fns);
  prv_wrap_fn_words(fns, (unsigned)(sizeof(fns) / sizeof(fns[0])));
  NumberWindowCallbacks callbacks;
  memcpy(&callbacks, fns, sizeof(callbacks));
  uint32_t context = 0;
  prv_collect_arg_words(cpu, 4, 1, &context);
  NumberWindow *nw = number_window_create((const char *)(uintptr_t)cpu->r[0], callbacks,
                                          (void *)(uintptr_t)context);
  cpu->r[0] = (uint32_t)(uintptr_t)nw;
  cpu->r[1] = 0;
  return prv_resume_lr(cpu);
}

static bool prv_call_app_glance_slice(ArmCpu *cpu) {
  uint32_t words[sizeof(AppGlanceSlice) / 4];
  prv_collect_arg_words(cpu, 1, (uint32_t)(sizeof(words) / sizeof(words[0])), words);
  AppGlanceSlice slice;
  memcpy(&slice, words, sizeof(slice));
  const AppGlanceResult result =
      app_glance_add_slice((AppGlanceReloadSession *)(uintptr_t)cpu->r[0], slice);
  cpu->r[0] = (uint32_t)result;
  cpu->r[1] = 0;
  return prv_resume_lr(cpu);
}

//! Map a firmware address back to its SDK jump table entry. An app's OS call is otherwise just
//! an address, and which SDK functions a guest actually uses -- and which of them this bridge
//! handles specially -- is the thing worth knowing when one app runs and another does not.
static const char *prv_sdk_call_name(uint32_t addr) {
  for (uint32_t i = 0; i < g_pbl_system_tbl_names_count; i++) {
    if ((uint32_t)(uintptr_t)g_pbl_system_tbl[i] == addr) {
      return g_pbl_system_tbl_names[i];
    }
  }
  return NULL;
}

/* The set of entry points already reported. Reset per guest run: it used to be function-static
 * and never cleared, so the first app to reach 96 distinct entry points silenced the log for
 * every app launched after it until the watch rebooted. */
static int s_cb_log;
enum { ARM_OS_SEEN_MAX = 96 };
static uint32_t s_os_seen[ARM_OS_SEEN_MAX];
static uint8_t s_os_seen_count;

static bool prv_resume_from_os_call_inner(ArmCpu *cpu) {
  bool s_report_this_call = false;
  if (cpu->os_target == 0) {
    cpu->fault_line = (uint16_t)__LINE__;
    cpu->stop = ARM_INTERP_FAULT;
    return false;
  }

#if defined(CONFIG_SOC_ESP32)
  // Anything outside the guest map is assumed to be a firmware function and is
  // called natively. A stray guest pointer therefore becomes a jump to whatever
  // it happens to address: the Calculator app branched into its own heap and
  // took an instruction access fault that killed the watch, not just the app.
  // Executable addresses on this part are ROM, IRAM and XIP flash, all at or
  // above 0x40000000; data RAM is 0x3fc00000-0x3fd00000.
  if (cpu->os_target < 0x40000000u) {
    char fline[96];
    dbgserial_putstr_fmt(fline, sizeof(fline),
                         "[rv] arm_app: bad OS call target 0x%" PRIx32 " from pc=0x%" PRIx32,
                         cpu->os_target, cpu->r[ARM_PC]);
    cpu->fault_line = (uint16_t)__LINE__;
    cpu->stop = ARM_INTERP_FAULT;
    return false;
  }
#endif

  {
    /* Note each firmware entry point the guest reaches, once. Whatever the app does in a loop
     * dominates a raw call log and says nothing about why one app runs and another does not; the
     * set of distinct entry points is the app's actual API surface, and the last one before it
     * dies is the API that killed it. The line itself is emitted below, by name. */
    s_arm_crumb.last_os_target = cpu->os_target;

    bool seen = false;
    for (uint8_t i = 0; i < s_os_seen_count; i++) {
      if (s_os_seen[i] == cpu->os_target) {
        seen = true;
        break;
      }
    }
    if (!seen && s_os_seen_count < ARM_OS_SEEN_MAX) {
      s_os_seen[s_os_seen_count++] = cpu->os_target;
      s_report_this_call = true;   /* named below, once the arguments are marshalled */
    }
  }

  if (cpu->os_target == (uint32_t)(uintptr_t)app_event_loop) {
    static char line[80];
    dbgserial_putstr_fmt(line, sizeof(line),
                         "[rv] arm_app: entering native event_loop windows=%u",
                         (unsigned)app_window_stack_count());
  }

  // LR=0 is the callback/entry sentinel (see arm_interp_invoke). A guest
  // tail-call to the jump table keeps that zero; resume_lr then EXITs.

  if (cpu->os_target == (uint32_t)(uintptr_t)window_set_window_handlers_by_value ||
      cpu->os_target == (uint32_t)(uintptr_t)window_set_window_handlers) {
    return prv_call_window_handlers(cpu);
  }

  if (cpu->os_target == (uint32_t)(uintptr_t)menu_layer_set_callbacks_by_value ||
      cpu->os_target == (uint32_t)(uintptr_t)menu_layer_set_callbacks) {
    return prv_call_menu_callbacks(cpu);
  }

  if (cpu->os_target == (uint32_t)(uintptr_t)animation_set_handlers) {
    return prv_call_animation_handlers(cpu);
  }

  if (cpu->os_target == (uint32_t)(uintptr_t)app_unobstructed_area_service_subscribe) {
    return prv_call_unobstructed_handlers(cpu);
  }

  if (cpu->os_target == (uint32_t)(uintptr_t)app_glance_add_slice) {
    return prv_call_app_glance_slice(cpu);
  }

  if (cpu->os_target == (uint32_t)(uintptr_t)selection_layer_set_callbacks) {
    return prv_call_selection_callbacks(cpu);
  }

  if (cpu->os_target == (uint32_t)(uintptr_t)number_window_create) {
    return prv_call_number_window_create(cpu);
  }

  if (cpu->os_target == (uint32_t)(uintptr_t)menu_layer_legacy2_set_callbacks) {
    return prv_call_menu_callbacks_legacy2(cpu, false);
  }

  if (cpu->os_target == (uint32_t)(uintptr_t)menu_layer_legacy2_set_callbacks__deprecated) {
    return prv_call_menu_callbacks_legacy2(cpu, true);
  }

#if !defined(CONFIG_SOC_ESP32)
  // The Morse path registers a "duration + 2000ms" timer that calls pop_all.
  // Keep the window up while the guest UI is still coming up.
  if (cpu->os_target == (uint32_t)(uintptr_t)app_window_stack_pop_all) {
    static char line[80];
    dbgserial_putstr_fmt(line, sizeof(line),
                         "[rv] arm_app: skip pop_all r0=0x%" PRIx32, cpu->r[0]);
    cpu->r[0] = 0;
    cpu->r[1] = 0;
    return prv_resume_lr(cpu);
  }
#endif

  if (cpu->os_target == (uint32_t)(uintptr_t)app_timer_register) {
    static int s_timer_log;
    static char line[96];
    if (s_timer_log < 4) {
      dbgserial_putstr_fmt(line, sizeof(line),
                           "[rv] arm_app: timer_reg ms=%" PRIu32 " cb=0x%" PRIx32 " ctx=0x%" PRIx32,
                           cpu->r[0], cpu->r[1], cpu->r[2]);
      s_timer_log++;
    }
  }

  uint32_t args[4] = {cpu->r[0], cpu->r[1], cpu->r[2], cpu->r[3]};
  uint32_t extra[8] = {0};
  for (int i = 0; i < 8; ++i) {
    const uint32_t addr = cpu->r[ARM_SP] + 4u * (uint32_t)i;
    if (arm_isa_in_mem(cpu, addr, 4)) {
      memcpy(&extra[i], cpu->image + (addr - cpu->image_base), sizeof(extra[i]));
    }
  }

  const ArmSyscallFn8 fn = (ArmSyscallFn8)(uintptr_t)cpu->os_target;
  const uint32_t cb_mask = prv_callback_arg_mask(cpu->os_target);
  if (prv_is_ret8(cpu->os_target)) {
    /* r0 is the hidden struct-return pointer, so the guest's own arguments
     * start at r1 and the mask is shifted to match. */
    prv_wrap_guest_fn_args(&args[1], 3, cb_mask);
    prv_wrap_guest_fn_args(extra, 8, cb_mask >> 3);
    return prv_call_ret8(cpu, fn, args[0], args[1], args[2], args[3], extra);
  }
  if (s_report_this_call) {
    /* One line per distinct SDK entry point the guest reaches: what it is, and how this bridge
     * treats it. UNBRIDGED-FNPTR means the app handed over a guest function pointer that nothing
     * wraps, so the firmware will eventually call ARM code as if it were native. */
    const char *name = prv_sdk_call_name(cpu->os_target);
    char sline[128];
    dbgserial_putstr_fmt(sline, sizeof(sline), "[rv] sdk %s%s%s dest=0x%" PRIx32,
                         name ? name : "<not-in-jump-table>", (cb_mask != 0) ? " [cb]" : "",
                         prv_is_ret8(cpu->os_target) ? " [ret8]" : "", cpu->os_target);
  }

  prv_wrap_guest_fn_args(args, 4, cb_mask);
  prv_wrap_guest_fn_args(extra, 8, cb_mask >> 4);
  const uint64_t rv = fn(args[0], args[1], args[2], args[3], extra[0], extra[1], extra[2], extra[3]);
  cpu->r[0] = (uint32_t)rv;
  cpu->r[1] = (uint32_t)(rv >> 32);
  return prv_resume_lr(cpu);
}

// Every exit from the guest into firmware goes through here, so this is the one
// place the "in guest code" depth has to be dropped.
static bool prv_resume_from_os_call(ArmCpu *cpu) {
  if (s_guest_stepping > 0u) {
    s_guest_stepping--;
  }
  const bool ok = prv_resume_from_os_call_inner(cpu);
  s_guest_stepping++;
  return ok;
}

bool arm_interp_guest_active(void) {
  return s_cpu_live;
}

bool arm_interp_guest_stepping(void) {
  return s_cpu_live && s_guest_stepping > 0u;
}

uint64_t arm_interp_invoke(uint32_t thumb_fn, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
  if (!s_cpu_live) {
    return 0;
  }

  uint32_t saved[16];
  const uint32_t saved_cpsr = s_cpu.cpsr;
  const ArmInterpStop saved_stop = s_cpu.stop;
  const uint32_t saved_os = s_cpu.os_target;
  memcpy(saved, s_cpu.r, sizeof(saved));

  s_cpu.r[0] = r0;
  s_cpu.r[1] = r1;
  s_cpu.r[2] = r2;
  s_cpu.r[3] = r3;
  s_cpu.r[ARM_LR] = 0;
  s_cpu.r[ARM_PC] = thumb_fn & ~1u;
  s_cpu.r[ARM_SP] = s_cpu.image_base + s_cpu.code_bytes + (ARM_INTERP_GUEST_STACK / 2);
  s_cpu.stop = ARM_INTERP_LIMIT;

  {
    static char line[96];
    if (s_cb_log < 40) {
      s_cb_log++;
      dbgserial_putstr_fmt(line, sizeof(line),
                           "[rv] arm_app: OS→ARM cb pc=0x%" PRIx32 " r0=0x%" PRIx32
                           " r1=0x%" PRIx32,
                           s_cpu.r[ARM_PC], r0, r1);
    }
  }

  if (!arm_isa_in_code(&s_cpu, s_cpu.r[ARM_PC], 2)) {
    memcpy(s_cpu.r, saved, sizeof(saved));
    s_cpu.cpsr = saved_cpsr;
    s_cpu.stop = saved_stop;
    s_cpu.os_target = saved_os;
    return 0;
  }

  s_guest_stepping++;
  for (uint32_t steps = 0; steps < UINT32_MAX && s_cpu.stop == ARM_INTERP_LIMIT; ++steps) {
    arm_isa_step(&s_cpu);
    if (s_cpu.stop == ARM_INTERP_OS_CALL) {
      if (!prv_resume_from_os_call(&s_cpu)) {
        break;
      }
    }
  }
  s_guest_stepping--;

  if (s_cpu.stop == ARM_INTERP_UNDEF || s_cpu.stop == ARM_INTERP_FAULT) {
    static char line[128];
    dbgserial_putstr_fmt(line, sizeof(line),
                         "[rv] arm_app: callback %s line %u addr=0x%" PRIx32 " pc=0x%" PRIx32
                         " sp=0x%" PRIx32,
                         arm_interp_stop_str(s_cpu.stop), (unsigned)s_cpu.fault_line,
                         s_cpu.fault_addr, s_cpu.r[ARM_PC], s_cpu.r[ARM_SP]);
    /* Which callback, and what it was handed. A refused address says only that the guest
     * computed a bad pointer; the entry point says which of the wrapped APIs produced it, and
     * the arguments say whether we passed it something wrong on the way in. */
    dbgserial_putstr_fmt(line, sizeof(line),
                         "[rv] arm_app: cb fn=0x%" PRIx32 " in=%" PRIx32 ",%" PRIx32 ",%" PRIx32
                         ",%" PRIx32,
                         thumb_fn & ~1u, r0, r1, r2, r3);
    /* A 16-bit ldrb/ldr can only base off r0-r7, so the bad pointer is one of these. */
    dbgserial_putstr_fmt(line, sizeof(line),
                         "[rv] arm_app: cb r0-7 %" PRIx32 ",%" PRIx32 ",%" PRIx32 ",%" PRIx32
                         ",%" PRIx32 ",%" PRIx32 ",%" PRIx32 ",%" PRIx32,
                         s_cpu.r[0], s_cpu.r[1], s_cpu.r[2], s_cpu.r[3],
                         s_cpu.r[4], s_cpu.r[5], s_cpu.r[6], s_cpu.r[7]);
  }

  const uint64_t rv = ((uint64_t)s_cpu.r[1] << 32) | s_cpu.r[0];
  memcpy(s_cpu.r, saved, sizeof(saved));
  s_cpu.cpsr = saved_cpsr;
  s_cpu.stop = saved_stop;
  s_cpu.os_target = saved_os;
  return rv;
}

uint64_t arm_interp_invoke_ret8(uint32_t thumb_fn, uint32_t r0, uint32_t r1, uint32_t r2,
                                uint32_t r3) {
  arm_isa_ret8_hidden[0] = 0;
  arm_isa_ret8_hidden[1] = 0;
  (void)arm_interp_invoke(thumb_fn, (uint32_t)(uintptr_t)arm_isa_ret8_hidden, r0, r1, r2);
  (void)r3;
  return ((uint64_t)arm_isa_ret8_hidden[1] << 32) | arm_isa_ret8_hidden[0];
}

bool arm_interp_is_guest_fn(uint32_t addr) {
  return s_cpu_live && addr != 0 && arm_isa_in_code(&s_cpu, addr & ~1u, 2);
}

bool arm_interp_call_if_guest(uint32_t addr, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
  if (!s_cpu_live || addr == 0) {
    return false;
  }
  const uint32_t even = addr & ~1u;
  if (!arm_isa_in_code(&s_cpu, even, 2)) {
    return false;
  }
  arm_interp_invoke(even | 1u, r0, r1, r2, r3);
  return true;
}

MenuLayerCallbacks arm_interp_wrap_menu_callbacks(MenuLayerCallbacks cb) {
  /* MenuLayer takes its callbacks as a by-value struct, so the generic
   * argument wrapping in the OS-call path never sees them -- each field has to
   * be wrapped where it is stored. Done here rather than in menu_layer.c so
   * that file keeps a single changed line. */
  cb.get_num_sections = ARM_INTERP_WRAP_FP(cb.get_num_sections);
  cb.get_num_rows = ARM_INTERP_WRAP_FP(cb.get_num_rows);
  cb.get_cell_height = ARM_INTERP_WRAP_FP(cb.get_cell_height);
  cb.get_header_height = ARM_INTERP_WRAP_FP(cb.get_header_height);
  cb.draw_row = ARM_INTERP_WRAP_FP(cb.draw_row);
  cb.draw_header = ARM_INTERP_WRAP_FP(cb.draw_header);
  cb.select_click = ARM_INTERP_WRAP_FP(cb.select_click);
  cb.select_long_click = ARM_INTERP_WRAP_FP(cb.select_long_click);
  cb.selection_changed = ARM_INTERP_WRAP_FP(cb.selection_changed);
  cb.get_separator_height = ARM_INTERP_WRAP_FP(cb.get_separator_height);
  cb.draw_separator = ARM_INTERP_WRAP_FP(cb.draw_separator);
  cb.selection_will_change = ARM_INTERP_WRAP_FP(cb.selection_will_change);
  cb.draw_background = ARM_INTERP_WRAP_FP(cb.draw_background);
  return cb;
}

uint32_t arm_interp_wrap_fn(uint32_t addr) {
  return prv_wrap_guest_fn(addr);
}

uint32_t arm_interp_wrap_fn_ret8(uint32_t addr) {
  return prv_wrap_guest_fn_ex(addr, true);
}

bool arm_thumb_interp_run(void *image, size_t image_bytes, size_t code_bytes,
                          uint32_t entry_offset, uint32_t max_steps,
                          uint32_t max_os_calls, ArmInterpResult *out) {
  if (!image || !out || image_bytes < 8 || code_bytes > image_bytes ||
      entry_offset + 2 > code_bytes) {
    return false;
  }

  memset(s_cb_arm, 0, sizeof(s_cb_arm));
  memset(s_cb_ret8, 0, sizeof(s_cb_ret8));
  s_os_seen_count = 0;
  s_cb_log = 0;
  s_cpu = (ArmCpu){
      .image = image,
      .image_base = (uint32_t)(uintptr_t)image,
      .image_bytes = (uint32_t)image_bytes,
      .code_bytes = (uint32_t)code_bytes,
      .stop = ARM_INTERP_LIMIT,
  };
  s_cpu.r[ARM_SP] = s_cpu.image_base + s_cpu.code_bytes + ARM_INTERP_GUEST_STACK;
  s_cpu.r[ARM_PC] = s_cpu.image_base + entry_offset;
  s_cpu_live = true;

  {
    /* The ranges a guest access is checked against, so a refused address in a fault report can be
     * placed: inside its own image, inside the app's RAM, or somewhere else entirely. */
    const struct pbl_mpu_region *app = process_region_app();
    char line[112];
    dbgserial_putstr_fmt(line, sizeof(line),
                         "[rv] arm_app: image 0x%" PRIx32 "+0x%" PRIx32 " code=0x%" PRIx32
                         " appram 0x%" PRIx32 "+0x%" PRIx32,
                         s_cpu.image_base, s_cpu.image_bytes, s_cpu.code_bytes,
                         app ? (uint32_t)app->base : 0u, app ? (uint32_t)app->size : 0u);
  }

  uint32_t steps = 0;
  uint32_t os_calls = 0;
  s_guest_stepping++;
  for (; steps < max_steps && s_cpu.stop == ARM_INTERP_LIMIT; ++steps) {
#if defined(CONFIG_SOC_ESP32)
    // A guest that stops making OS calls looks identical to a hang from
    // outside. Report where it is every few million steps.
    if ((steps & 0xFFFFu) == 0xFFFFu) {
      // Cheap enough to sample often: three stores, no I/O, and it is all that is left to read
      // after a wedge.
      s_arm_crumb.pc = s_cpu.r[ARM_PC];
      s_arm_crumb.sp = s_cpu.r[ARM_SP];
      s_arm_crumb.steps = steps;
    }
    if ((steps & 0x3FFFFFu) == 0x3FFFFFu) {
      char hb[96];
      dbgserial_putstr_fmt(hb, sizeof(hb), "[rv] arm_app: alive steps=%u pc=0x%x sp=0x%x",
                           (unsigned)steps, (unsigned)s_cpu.r[ARM_PC], (unsigned)s_cpu.r[ARM_SP]);
    }
#endif
    arm_isa_step(&s_cpu);
    if (s_cpu.stop == ARM_INTERP_OS_CALL && os_calls < max_os_calls) {
      os_calls++;
      if (!prv_resume_from_os_call(&s_cpu)) {
        break;
      }
    }
  }
  s_guest_stepping--;

  s_cpu_live = false;
  *out = (ArmInterpResult){
      .stop = (s_cpu.stop == ARM_INTERP_LIMIT) ? ARM_INTERP_LIMIT : s_cpu.stop,
      .cpsr = s_cpu.cpsr,
      .os_target = s_cpu.os_target,
      .steps = steps,
      .os_calls = os_calls,
      .undef_insn = s_cpu.undef_insn,
      .undef_insn2 = s_cpu.undef_insn2,
  };
  memcpy(out->r, s_cpu.r, sizeof(out->r));
  return true;
}
