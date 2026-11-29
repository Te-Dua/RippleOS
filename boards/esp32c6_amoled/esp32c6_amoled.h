/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <board_esp32.h>

#include <pbl/device.h>
#include <pbl/drivers/audio.h>
#include <pbl/drivers/charger.h>
#include <pbl/drivers/imu/qmi8658/qmi8658.h>
#include <pbl/drivers/uart.h>
#include <pbl/drivers/uart/esp32_usj.h>

#include <pbl/drivers/touch/ft3168/touch_sensor_definitions.h>

// Core Devices' assigned Bluetooth SIG company identifier, carried in the
// manufacturer-specific AD structure alongside hw_platform, colour and
// firmware version, so the phone app reads it before connecting.
#define BT_VENDOR_ID 0x0EEA
#define BT_VENDOR_NAME "Core Devices LLC"

//! The CO5300's QSPI pins and the two it needs driven by hand. SCLK and D0..D3
//! are claimed by SPI2 through IO_MUX and never appear here; CS stays plain
//! GPIO because holding it across a whole frame is cheaper than per-transaction
//! hardware CS, and RST is a one-shot at init.
typedef struct {
  OutputConfig cs;
  OutputConfig reset;
} DisplayPins;

//! The AXP2101 rails the panel and touch controller run off.
extern const struct pbl_device esp32c6_panel_rails;
extern const DisplayPins *const DISPLAY_PINS;
extern const BoardConfigPower BOARD_CONFIG_POWER;
extern const BoardConfig BOARD_CONFIG;
extern const BoardConfigButton BOARD_CONFIG_BUTTON;
extern const TouchSensor *FT3168;

//! The AXP2101 is the PMU, the charger and the battery gauge in one part, so
//! the battery driver reaches it over I2C rather than through an ADC channel.
typedef struct {
  const struct pbl_i2c_dev *i2c;
} PmuDevice;

extern const PmuDevice *const AXP2101;

static const BoardConfigAccel BOARD_CONFIG_ACCEL = {
  .default_motion_sensitivity = 85U,
};

static const BoardConfigMag BOARD_CONFIG_MAG = {
  .mag_config = {{0}},
};

//! Devices the board defines, for its roles.yml.
extern const struct pbl_uart_esp32_usj esp32c6_usj;
extern const struct pbl_qmi8658 esp32c6_qmi8658;
extern const struct pbl_audio esp32c6_speaker;
extern const struct pbl_audio esp32c6_mic;
extern const struct pbl_charger esp32c6_charger;
#define ESP32C6_CONSOLE_UART (&esp32c6_usj.uart)
#define ESP32C6_ACCEL (&esp32c6_qmi8658.accel)
#define ESP32C6_SPEAKER (&esp32c6_speaker)
#define ESP32C6_MIC (&esp32c6_mic)
#define ESP32C6_CHARGER (&esp32c6_charger)
