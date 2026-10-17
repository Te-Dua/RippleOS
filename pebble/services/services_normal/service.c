/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <string.h>

#include <pbl/fs/fs.h>
#include <pbl/fs/pfs.h>
#include <pbl/kernel/assert.h>
#include <pbl/kernel/time.h>
#include <pbl/services/activity/activity.h>
#include <pbl/services/alarms/alarm.h>
#include <pbl/services/app_cache.h>
#include <pbl/services/app_glances/app_glance_service.h>
#include <pbl/services/blob_db/api.h>
#include <pbl/services/blob_db/endpoint_private.h>
#include <pbl/services/clock.h>
#include <pbl/services/data_logging/data_logging_service.h>
#include <pbl/services/mic_capture.h>
#include <pbl/services/mic_manager.h>
#include <pbl/services/mic_stream.h>
#include <pbl/services/music_internal.h>
#include <pbl/services/notifications/alerts_private.h>
#include <pbl/services/notifications/notifications.h>
#include <pbl/services/persist.h>
#include <pbl/services/phone_call.h>
#include <pbl/services/process_management/app_order_storage.h>
#include <pbl/services/protobuf_log/protobuf_log.h>
#include <pbl/services/runlevel_impl.h>
#include <pbl/services/send_text_service.h>
#include <pbl/services/services_normal.h>
#include <pbl/services/speaker/speaker_service.h>
#include <pbl/services/stationary.h>
#include <pbl/services/timeline/event.h>
#include <pbl/services/wakeup.h>
#include <pbl/services/weather/weather_service.h>

#include <applib/event_service_client.h>
#include <kernel/events.h>
#include <process_management/app_install_manager.h> // FIXME: This should really be in services/
#if defined(CONFIG_RISCV) && !defined(CONFIG_RECOVERY_FW)
#include <process_management/arm_app_sideload.h>
#endif

#ifdef CONFIG_ORIENTATION_MANAGER
#include <pbl/services/orientation_manager.h>
#endif

#include <pbl/services/activity/activity.h>
#include <pbl/services/voice/voice.h>
#include <pbl/util/size.h>

// Minimum valid time: January 1, 2020 00:00:00 UTC (timestamp: 1577836800)
// This represents the minimum time we consider valid for activity initialization
#define MIN_VALID_TIME_TIMESTAMP 1577836800

// State for deferred activity initialization
static bool s_activity_init_deferred = false;
static EventServiceInfo s_time_event_info;

// RISC-V: marked unused — activity init may be skipped depending on RTC state
static void __attribute__((unused)) prv_time_set_event_handler(PebbleEvent *e, void *context) {
  // Check if time is now valid and activity init was deferred
  if (s_activity_init_deferred && pbl_realtime() >= MIN_VALID_TIME_TIMESTAMP) {
    // Time is now valid, initialize activity
    s_activity_init_deferred = false;

    // Unsubscribe from time events
    event_service_client_unsubscribe(&s_time_event_info);

    activity_init();
    // If the user had tracking enabled before init was deferred, start tracking now so we
    // don't miss steps when initialization happens after boot.
    if (activity_prefs_tracking_is_enabled()) {
      // Ensure the runlevel-enabled flag is set for the activity service so the usual
      // enable/disable machinery will attempt to start tracking. This covers the case
      // where services_set_runlevel() already ran before activity was initialized.
      activity_set_enabled(true);
      activity_start_tracking(false /* test_mode */);
    }
  }
}

static bool __attribute__((unused)) prv_is_time_valid_for_activity_init(void) {
  return pbl_realtime() >= MIN_VALID_TIME_TIMESTAMP;
}

void services_normal_early_init(void) {
  static struct pbl_fs_mount s_pfs_mount = {.mnt_point = "/", .ops = &pbl_fs_pfs_ops};
  int ret = pbl_fs_mount(&s_pfs_mount);
  PBL_ASSERTN(ret == 0);
}

void services_normal_init(void) {
  clock_init_prev_dst();

  /* Each service is gated by the same CONFIG_SERVICE_* symbol that selects its
   * sources in services/wscript_build, so a board that cannot run one turns it
   * off in its defconfig and neither the code nor this call is built.
   *
   * This replaced a blanket `#if defined(CONFIG_RISCV) return;`, which skipped
   * every service below it at runtime while still compiling them all in. That
   * left services half-alive -- built, never initialised -- and each one was
   * discovered by a NULL-mutex hang on hardware, then patched with a defensive
   * check in the service itself. Gating them properly lets those checks go. */
#ifdef CONFIG_SERVICE_PERSIST
  persist_service_init();
#endif

  app_install_manager_init();
  app_order_storage_init();

#ifdef CONFIG_SERVICE_BLOB_DB
  blob_db_init_dbs();
#endif
#ifdef CONFIG_SERVICE_APP_CACHE
  app_cache_init();
#endif
#ifdef CONFIG_SERVICE_PHONE_CALL
  phone_call_service_init();
#endif
#ifdef CONFIG_SERVICE_MUSIC
  music_init();
#endif
#ifdef CONFIG_SERVICE_ALARMS
  alarm_init();
#endif
#ifdef CONFIG_SERVICE_TIMELINE
  timeline_event_init();
#endif
#ifdef CONFIG_SERVICE_DATA_LOGGING
  dls_init();
#endif
#ifdef CONFIG_SERVICE_WAKEUP
  wakeup_init();
#endif

#ifdef CONFIG_SERVICE_ACTIVITY
  // Check if time is valid before initializing activity
  if (prv_is_time_valid_for_activity_init()) {
    activity_init();
  } else {
    // Defer activity initialization until time is set properly
    s_activity_init_deferred = true;

    // Subscribe to time set events
    s_time_event_info = (EventServiceInfo){
      .type = PEBBLE_SET_TIME_EVENT,
      .handler = prv_time_set_event_handler,
    };
    event_service_client_subscribe(&s_time_event_info);
  }
#endif

#ifdef CONFIG_SERVICE_NOTIFICATIONS
  notifications_init();
  alerts_init();
#endif
#ifdef CONFIG_SERVICE_SEND_TEXT_SERVICE
  send_text_service_init();
#endif
#ifdef CONFIG_SERVICE_PROTOBUF_LOG
  protobuf_log_init();
#endif
#ifdef CONFIG_SERVICE_WEATHER
  weather_service_init();
#endif
#ifdef CONFIG_SERVICE_SPEAKER
  speaker_service_init();
#endif

#ifdef CONFIG_SERVICE_MIC_MANAGER
  mic_manager_init();
#endif
#ifdef CONFIG_SERVICE_MIC_STREAM
  mic_stream_service_init();
#endif
#ifdef CONFIG_SERVICE_MIC_CAPTURE
  mic_capture_service_init();
#endif
#ifdef CONFIG_MIC
  voice_init();
#endif

#ifdef CONFIG_SERVICE_APP_GLANCES
  app_glance_service_init();
#endif

#ifdef CONFIG_SERVICE_POWERMODE_SERVICE
  powermode_service_init();
#ifndef CONFIG_SHELL_SDK
  powermode_service_set_enabled(shell_prefs_get_power_mode() == PowerMode_LowPower);
#endif
#endif

#if defined(CONFIG_SOC_ESP32) && !defined(CONFIG_RECOVERY_FW)
  /* Installs the ARM pebble-app.bin fixture into app_db. Apps built for ARM are
   * interpreted rather than executed -- see arm_thumb_interp.c. */
  arm_app_sideload_init();
#endif
}

static struct ServiceRunLevelSetting s_runlevel_settings[] = {
#ifdef CONFIG_SERVICE_WAKEUP
  {
    .set_enable_fn = wakeup_enable,
    .enable_mask = R_Stationary | R_Normal,
  },
#endif
#ifdef CONFIG_SERVICE_ALARMS
  {
    .set_enable_fn = alarm_service_enable_alarms,
    .enable_mask = R_LowPower | R_Stationary | R_Normal,
  },
#endif
#ifdef CONFIG_SERVICE_ACTIVITY
  {
    .set_enable_fn = activity_set_enabled,
    .enable_mask = R_Stationary | R_Normal,
  },
#endif
#ifdef CONFIG_SERVICE_STATIONARY
  {
    .set_enable_fn = stationary_run_level_enable,
    .enable_mask = R_Stationary | R_Normal,
  },
#endif
#ifdef CONFIG_SERVICE_DATA_LOGGING
  {
    .set_enable_fn = dls_set_send_enable_run_level,
    .enable_mask = R_Normal,
  },
#endif
#ifdef CONFIG_SERVICE_BLOB_DB
  {
    .set_enable_fn = blob_db_enabled,
    .enable_mask = R_Normal,
  },
#endif
#ifdef CONFIG_ORIENTATION_MANAGER
  {
    .set_enable_fn = orientation_manager_enable,
    // FirmwareUpdate would otherwise call enable(false) and un-rotate the
    // display, so the progress UI looks inverted in Left-Handed Mode.
    .enable_mask = R_LowPower | R_Stationary | R_FirmwareUpdate | R_Normal,
  }
#endif
};

void services_normal_set_runlevel(RunLevel runlevel) {
  for (size_t i = 0; i < PBL_ARRAY_SIZE(s_runlevel_settings); ++i) {
    struct ServiceRunLevelSetting *service = &s_runlevel_settings[i];
    service->set_enable_fn(((1 << runlevel) & service->enable_mask) != 0);
  }
}
