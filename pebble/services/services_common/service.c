/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! @file services.c
//!
//! This file should control the initialization of the various services in the right order.
//! I'll slowly move initialization routines into here as we continue to refactor services.
//! For now this will just be woefully incomplete.

#include <pbl/bluetooth/prf_store.h>
#include <pbl/cron/cron.h>
#include <pbl/services/accel_manager.h>
#include <pbl/services/app_session.h>
#include <pbl/services/bluetooth/bonding.h>
#include <pbl/services/firmware_update.h>
#include <pbl/services/hrm/hrm_manager.h>
#include <pbl/services/light.h>
#include <pbl/services/poll_remote.h>
#include <pbl/services/put_bytes/put_bytes.h>
#include <pbl/services/runlevel_impl.h>
#include <pbl/services/services_common.h>
#include <pbl/services/touch/touch.h>
#include <pbl/services/vibe_pattern.h>
#include <pbl/util/size.h>

#include <kernel/remote_input.h>
#include <mfg/mfg_info.h>

void services_common_init(void) {
  firmware_update_init();
  put_bytes_init();
  poll_remote_init();
#if !defined(CONFIG_RISCV) || !defined(CONFIG_ACCEL_POSIX)
  // RISC-V boards without an accelerometer (QEMU virt, the ESP32-C3) build the
  // host stub and skip the manager; the ESP32-C6 has a real one.
  accel_manager_init();
#endif
  // Needed even where the backlight is stubbed out: light_init() creates the
  // service's timers, and light_enable_interaction() -- which the pairing
  // dialog calls -- stops and starts them by id.
  light_init();

  pbl_cron_init();

#if !defined(CONFIG_RISCV) || defined(CONFIG_SOC_ESP32)
  // Skipped only on QEMU RISC-V, which has no Bluetooth to keep settings for.
  pbl_bt_prf_store_init();
  bt_bonding_init();
#endif

#if !defined(CONFIG_RECOVERY_FW)
  app_session_capabilities_init();
#endif

  remote_input_init();

#if !defined(CONFIG_RISCV)
  // RISC-V: the ESP32-C3 brings its controller up from launcher_main_loop()
  // instead, because esp-radio needs the PLL and a running scheduler;
  // bt_ctl_init() has to follow it, since it is what calls bt_driver_start().
  bt_ctl_init();
#endif

#ifdef CONFIG_SERVICE_TOUCH
  // Gate on the same symbol that compiles touch.c and its consumers (e.g. the remote input
  // endpoint), so no configuration can reach the touch service before touch_init() has run.
  touch_init();
#endif

#ifdef CONFIG_HRM
  hrm_manager_init();
#endif
}

static struct ServiceRunLevelSetting s_runlevel_settings[] = {
#if !defined(CONFIG_RISCV) || !defined(CONFIG_ACCEL_POSIX)
  {
    .set_enable_fn = accel_manager_enable,
    .enable_mask = R_Stationary | R_FirmwareUpdate | R_Normal,
  },
#endif
#if !defined(CONFIG_RISCV)
  // RISC-V: light, vibe, and BT services are not initialized, so their
  // enable/disable functions must be excluded from runlevel control.
  {
    .set_enable_fn = light_allow,
    .enable_mask = R_LowPower | R_FirmwareUpdate | R_Normal,
  },
  {.set_enable_fn = vibe_service_set_enabled,
   .enable_mask = R_LowPower | R_FirmwareUpdate | R_Normal},
  {
    .set_enable_fn = bt_ctl_set_enabled,
    .enable_mask = R_FirmwareUpdate | R_Normal,
  },
#endif
#ifdef CONFIG_HRM
  {
    .set_enable_fn = hrm_manager_enable,
    .enable_mask = R_Normal,
  },
#endif
};

void services_common_set_runlevel(RunLevel runlevel) {
  // A variable, as the table is empty on RISC-V.
  const size_t count = PBL_ARRAY_SIZE(s_runlevel_settings);
  for (size_t i = 0; i < count; ++i) {
    struct ServiceRunLevelSetting *service = &s_runlevel_settings[i];
    service->set_enable_fn(((1 << runlevel) & service->enable_mask) != 0);
  }
}
