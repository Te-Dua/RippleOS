/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <board_esp32.h>

#include <pbl/drivers/i2c/esp32c3.h>
#include <pbl/drivers/uart.h>

#include <pbl/drivers/touch/cst816_esp32c3/touch_sensor_definitions.h>

// Core Devices' assigned Bluetooth SIG company identifier. This is the company
// ID in the manufacturer-specific AD structure that carries hw_platform, colour
// and firmware version, so the phone app reads it before connecting. 0x0000
// belongs to Ericsson and was a placeholder. BT_VENDOR_NAME also becomes the
// Device Information Service manufacturer string.
#define BT_VENDOR_ID 0x0EEA
#define BT_VENDOR_NAME "Core Devices LLC"

//! The I2C bus the touch controller sits on.
extern const struct pbl_i2c_esp32c3 esp32c3_i2c0;
extern const BoardConfigPower BOARD_CONFIG_POWER;
extern const BoardConfig BOARD_CONFIG;
extern const BoardConfigButton BOARD_CONFIG_BUTTON;
extern const TouchSensor *CST816;

static const BoardConfigAccel BOARD_CONFIG_ACCEL = {
  .default_motion_sensitivity = 85U,
};

static const BoardConfigMag BOARD_CONFIG_MAG = {
  .mag_config = {{0}},
};

//! Devices the board defines, for its roles.yml.
#include <pbl/drivers/charger.h>
#include <pbl/drivers/uart/esp32_usj.h>

extern const struct pbl_uart_esp32_usj esp32c3_usj;
extern const struct pbl_charger esp32c3_charger;
#define ESP32C3_CONSOLE_UART (&esp32c3_usj.uart)
#define ESP32C3_CHARGER (&esp32c3_charger)
