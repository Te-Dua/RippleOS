/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#include <pbl/drivers/uart.h>

/**
 * @defgroup drivers_uart_esp32_usj ESP32 USB Serial/JTAG
 * @ingroup drivers_uart
 * @brief The ESP32-C3 and ESP32-C6 USB Serial/JTAG controller, as the console's serial port.
 * @{
 */

/** @brief USB Serial/JTAG serial port. */
struct pbl_uart_esp32_usj {
  /** Serial port. */
  struct pbl_uart uart;
  /** Register base address. */
  uintptr_t base;
};

/** @cond INTERNAL_HIDDEN */
extern const struct pbl_uart_ops pbl_uart_esp32_usj_ops;
/** @endcond */

/**
 * @brief Define the USB Serial/JTAG serial port.
 *
 * @param sym Symbol name.
 * @param _name Device name.
 * @param _base Register base address.
 */
#define PBL_UART_ESP32_USJ_DEFINE(sym, _name, _base)                                \
  PBL_UART_STATE_DEFINE(sym);                                                      \
  const struct pbl_uart_esp32_usj sym = {                                          \
    .uart = PBL_UART_INIT(sym, _name, nullptr, &pbl_uart_esp32_usj_ops, 115200),     \
    .base = (_base),                                                               \
  };                                                                               \
  PBL_DEVICE_REGISTER(sym, &sym.uart.dev)

/** @brief Call from the USB Serial/JTAG interrupt. */
void pbl_uart_esp32_usj_irq_handler(const struct pbl_uart_esp32_usj *usj);

/** @} */
