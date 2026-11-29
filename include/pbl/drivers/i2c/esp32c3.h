/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#include <pbl/drivers/i2c.h>

//! ESP32C3 I2C_EXT0 controller, routed to a CPU interrupt line by the driver.
struct pbl_i2c_esp32c3 {
  /** I2C bus. */
  struct pbl_i2c_bus bus;
  /** SDA GPIO. */
  uint8_t sda_gpio;
  /** SCL GPIO. */
  uint8_t scl_gpio;
  /** CPU interrupt line the controller is mapped to. */
  uint8_t cpu_int_line;
  /** Priority of that line. */
  uint8_t irq_priority;
};

extern const struct pbl_i2c_bus_ops pbl_i2c_esp32c3_ops;

//! Call from the CPU line's interrupt handler.
void pbl_i2c_esp32c3_irq_handler(const struct pbl_i2c_bus *bus);

#define PBL_I2C_ESP32C3_DEFINE(sym, _name, _sda, _scl, _line, _prio) \
  PBL_I2C_BUS_STATE_DEFINE(sym);                                    \
  const struct pbl_i2c_esp32c3 sym = {                              \
    .bus = PBL_I2C_BUS_INIT(sym, _name, nullptr, &pbl_i2c_esp32c3_ops), \
    .sda_gpio = (_sda),                                             \
    .scl_gpio = (_scl),                                             \
    .cpu_int_line = (_line),                                        \
    .irq_priority = (_prio),                                        \
  };                                                                \
  PBL_DEVICE_REGISTER(sym, &sym.bus.dev)
