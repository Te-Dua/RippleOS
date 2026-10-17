/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

// Included from board/board_esp32.h once the pin types are defined.

//! Pin access for the ESP32 drivers (drivers/gpio/esp32c3.c, esp32c6.c).

void gpio_output_init(const OutputConfig *pin_config, GPIOOType_TypeDef otype);

void gpio_output_set(const OutputConfig *pin_config, bool asserted);

void gpio_input_init(const InputConfig *input_cfg);

void gpio_input_init_pull_up_down(const InputConfig *input_cfg, GPIOPuPd_TypeDef pupd);

bool gpio_input_read(const InputConfig *input_cfg);
