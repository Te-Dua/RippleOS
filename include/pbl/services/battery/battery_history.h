/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

/**
 * @defgroup services_battery_history Battery history
 * @ingroup services
 * @brief Persistent log of battery level and charger events.
 *
 * Records survive reboots, so drain and runtime can be read back after a
 * battery test with `battery log` on the console.
 * @{
 */

/** @brief What a battery history record marks. */
typedef enum BatteryHistoryEvent {
  /** The battery level changed. */
  BatteryHistoryEvent_Level = 0,
  /** First sample after boot. */
  BatteryHistoryEvent_Boot = 1,
  /** The charger was disconnected. */
  BatteryHistoryEvent_Unplugged = 2,
  /** The charger was connected and charging started. */
  BatteryHistoryEvent_ChargingStarted = 3,
  /** Charging finished while still plugged in. */
  BatteryHistoryEvent_ChargeComplete = 4,
} BatteryHistoryEvent;

/**
 * @brief Append a record to the battery history.
 *
 * Writes to flash, so call it from a task that may block, e.g. KernelBG. Until
 * the wall clock has been set after boot, the record is held in RAM.
 *
 * @param event What the record marks.
 * @param percent Battery level, 0-100.
 * @param millivolts Battery voltage.
 */
void battery_history_record(BatteryHistoryEvent event, uint8_t percent, uint16_t millivolts);

/**
 * @brief Write records that were waiting for the wall clock to be set.
 *
 * Call it periodically, e.g. on each battery sample.
 */
void battery_history_poll(void);

/** @} */
