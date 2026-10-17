/* SPDX-FileCopyrightText: 2025 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/bluetooth/bas.h>
#include <pbl/services/bluetooth/battery_level.h>

#include <applib/event_service_client.h>
#include <kernel/event_loop.h>
#include <kernel/pebble_tasks.h>
#include <syscall/syscall.h>

static EventServiceInfo s_battery_evt;

static void prv_execute_on_kernel_main(CallbackEventCallback cb) {
  if (pebble_task_get_current() != PebbleTask_KernelMain) {
    launcher_task_add_callback(cb, nullptr);
  } else {
    cb(nullptr);
  }
}

static void prv_battery_state_event_handler(PebbleEvent *e, void *context) {
  const PebbleBatteryStateChangeEvent *const battery_state_event = &e->battery_state;

  pbl_bt_bas_handle_update(battery_state_event->new_state.pct);
}

static void prv_start_kernel_main(void *unused) {
  BatteryChargeState battery_state;

  // Note this is not the same figure as the updates below. This is the display
  // percentage, which on a platform estimating from the voltage curve is binned
  // to 10% with the low-power reserve taken off, whereas every later update
  // sends the precise percentage from the battery event. So on those platforms
  // the reported level changes once the first event arrives, for no reason the
  // phone can see.
  //
  // It stays as it is because the precise value is not reachable here: it is
  // carried by PEBBLE_BATTERY_STATE_CHANGE_EVENT and nothing exports it for a
  // one-off read. Fixing it properly means adding that accessor, which is a lot
  // of surface for a level that self-corrects on the next event. Platforms with
  // a fuel gauge do not have the discrepancy at all, since the display figure
  // is the precise one there.
  battery_state = sys_battery_get_charge_state();
  pbl_bt_bas_handle_update(battery_state.charge_percent);

  s_battery_evt = (EventServiceInfo){
    .type = PEBBLE_BATTERY_STATE_CHANGE_EVENT,
    .handler = prv_battery_state_event_handler,
  };

  event_service_client_subscribe(&s_battery_evt);
}

static void prv_stop_kernel_main(void *unused) {
  event_service_client_unsubscribe(&s_battery_evt);
}

void bt_battery_level_start(void) {
  prv_execute_on_kernel_main(prv_start_kernel_main);
}

void bt_battery_level_stop(void) {
  prv_execute_on_kernel_main(prv_stop_kernel_main);
}
