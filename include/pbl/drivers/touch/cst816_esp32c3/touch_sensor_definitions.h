/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <pbl/drivers/i2c.h>

#include <board/board.h>

//! CST816 wiring on the ESP32-C3 board. The pins are driven directly by the
//! ESP32 GPIO driver rather than through the GPIO device model.
typedef struct {
  //! I2C device in normal operation.
  const struct pbl_i2c_dev *i2c;
  //! Interrupt line.
  ExtiConfig int_exti;
  //! Reset line.
  OutputConfig reset;
  //! Maximum X coordinate.
  uint16_t max_x;
  //! Maximum Y coordinate.
  uint16_t max_y;
  //! Mirror the X axis.
  bool invert_x_axis;
  //! Mirror the Y axis.
  bool invert_y_axis;
} TouchSensor;
