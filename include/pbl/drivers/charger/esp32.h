/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/drivers/charger.h>

/** @brief The ESP32-C6 board's AXP2101 PMU, for PBL_CHARGER_INIT(). */
extern const struct pbl_charger_ops pbl_charger_axp2101_ops;

/** @brief The ESP32-C3 board's charge IC, seen only through USB presence. */
extern const struct pbl_charger_ops pbl_charger_esp32c3_ops;
