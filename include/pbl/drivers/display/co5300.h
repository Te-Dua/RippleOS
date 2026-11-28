/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#include <pbl/drivers/display.h>

/** @brief The ESP32-C6 board's CO5300 AMOLED panel, driven over QSPI. */
extern const struct pbl_display pbl_display_co5300;

/** @brief Set the panel's own brightness, 0 to 255; at 0 the panel sleeps. */
void co5300_set_brightness(uint8_t brightness);
