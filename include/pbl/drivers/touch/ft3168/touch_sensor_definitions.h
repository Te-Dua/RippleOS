/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include "board/board.h"

/*
 * Same shape as the CST816's definition, minus i2c_boot: that port exists so
 * the CST816 driver can talk to the chip's bootloader at a second address
 * during a firmware update, and nothing updates this part's firmware.
 */
typedef struct {
  const struct pbl_i2c_dev *i2c;
  ExtiConfig int_exti;
  OutputConfig reset;
  uint16_t max_x;
  uint16_t max_y;
  bool invert_x_axis;
  bool invert_y_axis;
} TouchSensor;
