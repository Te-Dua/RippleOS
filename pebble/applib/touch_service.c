/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "touch_service.h"

#include "touch_service_private.h"

#include <pbl/kernel/fatal.h>

#include <applib/event_service_client.h>
#include <kernel/events.h>
#include <kernel/kernel_applib_state.h>
#include <kernel/pebble_tasks.h>
#include <process_state/app_state/app_state.h>
#include <syscall/syscall.h>
#include <applib/graphics/framebuffer.h>
#include <pbl/services/touch/touch.h>
#include <applib/platform.h>
#include <pbl/logging/logging.h>

//! @return the per-task touch service state, or NULL if the current task is
//! not permitted to use the touch service (e.g. background workers, or
//! watchfaces). Callers must no-op when this returns NULL.
static TouchServiceState *prv_get_state(void) {
  PebbleTask task = pebble_task_get_current();
  switch (task) {
    case PebbleTask_App:
      // Touch is reserved for watchapps; watchfaces must not consume it.
      if (sys_app_is_watchface()) {
        return nullptr;
      }
      return app_state_get_touch_service_state();
    case PebbleTask_KernelMain:
      return kernel_applib_get_touch_service_state();
    case PebbleTask_Worker:
      // Touch is not available to background workers — they have no UI.
      return nullptr;
    default:
      pbl_panic();
  }
}

static void prv_handle_touch_event(PebbleEvent *e, void *context) {
  TouchServiceState *state = prv_get_state();
  if (!state || e->type != PEBBLE_TOUCH_EVENT) {
    return;
  }
  const TouchEvent touch = e->touch.event;
  // The system slot sees each event first, then the app-facing raw slot.
  if (state->system_handler) {
    state->system_handler(&touch, state->system_context);
  }
  if (state->raw_handler) {
    TouchEvent event = touch;
    /* Put the tap where the app drew the control the user aimed at. An app built for a larger
     * screen than this panel is not shown at native size, and the tap has to make the same trip
     * the framebuffer made -- scaled if the compositor scaled it, shifted by the margin if it
     * centred it. Reading the geometry from the app's own framebuffer rather than a fixed width
     * keeps this right for every platform an app may have been built for.
     *
     * Navigation gestures and apps that never subscribe to touch do not come through here. */
    const GSize app_size = framebuffer_get_size(app_state_get_framebuffer());
    if ((app_size.w != PBL_DISPLAY_WIDTH) || (app_size.h != PBL_DISPLAY_HEIGHT)) {
      switch ((TouchAppCoordMap)sys_touch_app_coord_map()) {
        case TouchAppCoordMap_Scale: {
          // The compositor letterboxes the app, and keeps it off the rounded corners
          GRect frame;
          sys_touch_app_scaled_frame(app_size.w, app_size.h, &frame);
          if ((frame.size.w > 0) && (frame.size.h > 0)) {
            event.x = (int16_t)(((int32_t)(event.x - frame.origin.x) * app_size.w) / frame.size.w);
            event.y = (int16_t)(((int32_t)(event.y - frame.origin.y) * app_size.h) / frame.size.h);
          }
          break;
        }
        case TouchAppCoordMap_Center:
          event.x = (int16_t)(event.x + (app_size.w - PBL_DISPLAY_WIDTH) / 2);
          event.y = (int16_t)(event.y + (app_size.h - PBL_DISPLAY_HEIGHT) / 2);
          break;
        case TouchAppCoordMap_None:
          break;
      }
    }
    state->raw_handler(&event, state->raw_context);
  }
}

//! Bring the shared event-service subscription in line with the slots: keep it
//! while either slot is occupied, drop it once both are empty.
static void prv_update_subscription(TouchServiceState *state) {
  const bool want = (state->system_handler != nullptr) || (state->raw_handler != nullptr);
  if (want && !state->subscribed) {
    state->event_info = (EventServiceInfo){
      .type = PEBBLE_TOUCH_EVENT,
      .handler = prv_handle_touch_event,
    };
    event_service_client_subscribe(&state->event_info);
    state->subscribed = true;
  } else if (!want && state->subscribed) {
    event_service_client_unsubscribe(&state->event_info);
    state->subscribed = false;
  }
}

void touch_service_set_system_handler(TouchServiceHandler handler, void *context) {
  TouchServiceState *state = prv_get_state();
  if (!state) {
    return;
  }
  state->system_handler = handler;
  state->system_context = context;
  prv_update_subscription(state);
}

void touch_service_subscribe(TouchServiceHandler handler, void *context) {
  TouchServiceState *state = prv_get_state();
  if (!state) {
    return;
  }
  state->raw_handler = handler;
  state->raw_context = context;
  sys_touch_reset();
  sys_touch_set_raw_subscribed(handler != nullptr);
  prv_update_subscription(state);
}

void touch_service_unsubscribe(void) {
  TouchServiceState *state = prv_get_state();
  if (!state) {
    return;
  }
  // Clear only the app-facing raw slot; the system slot persists.
  state->raw_handler = nullptr;
  state->raw_context = nullptr;
  sys_touch_set_raw_subscribed(false);
  prv_update_subscription(state);
}

bool touch_service_is_enabled(void) {
  return sys_touch_service_is_enabled();
}

void app_touch_navigation_enable(bool enable) {
  if (pebble_task_get_current() != PebbleTask_App) {
    return;
  }
  app_touch_nav_set_participating(enable);
}

void touch_service_state_init(TouchServiceState *state) {
  *state = (TouchServiceState){};
}
