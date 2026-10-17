/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/* Bring-up entry points for the prebuilt ESP32-C3 BLE controller. */

#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Power the radio, register the OS interface and initialise the controller.
 * Safe to call more than once. Returns 0 on success.
 */
int esp32c3_bt_controller_init(void);

/* Calibrate the PHY and start the link layer. Returns 0 on success. */
int esp32c3_bt_controller_enable(void);

bool esp32c3_bt_controller_is_enabled(void);

/* PHY, driven by the controller bring-up above. */
void esp32c3_bt_phy_modem_init(void);
void esp32c3_bt_phy_enable(void);
void esp32c3_bt_phy_disable(void);

/* Init, enable and start advertising from the boot path. Gated by
 * CONFIG_ESP_BT_AUTOSTART; see esp32c3_bt_console.c. */
void esp32c3_bt_autostart(void);
