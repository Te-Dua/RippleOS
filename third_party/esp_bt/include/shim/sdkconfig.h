/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Stands in for ESP-IDF's generated sdkconfig.h, supplying only what the
 * vendored esp_bt.h reads. The values pick out a BLE-only peripheral with no
 * Wi-Fi coexistence and no modem sleep, driven over VHCI by the NimBLE host.
 *
 * These feed BT_CONTROLLER_INIT_CONFIG_DEFAULT(), which is handed straight to
 * a binary compiled against ESP-IDF v5.4.4, so they must stay within the
 * ranges that release accepts. Values are v5.4.4's own defaults unless noted;
 * see components/bt/controller/esp32c3/Kconfig.in.
 *
 * IMPORTANT: esp_bt.h tests boolean options with #ifdef, mirroring Kconfig,
 * where a disabled bool is *absent* rather than defined to 0. Disabled options
 * are therefore commented out below, not set to zero -- defining one to 0 still
 * reads as enabled. Integer options are always defined.
 *
 * CONFIG_ESP32C3_REV_MIN_FULL is deliberately absent: it is a real PebbleOS
 * Kconfig symbol (third_party/esp_bt/Kconfig) and arrives through the normal
 * build configuration.
 */

#pragma once

#define CONFIG_IDF_TARGET_ESP32C3 1

/* dBm, IDF default; scaled by 4 into the PHY init table. */
#define CONFIG_ESP_PHY_MAX_TX_POWER 20
#define CONFIG_BT_ENABLED         1
#define CONFIG_BT_NIMBLE_ENABLED  1
/* #define CONFIG_BT_BLUEDROID_ENABLED -- NimBLE is the host. */

#define CONFIG_BT_CTRL_PINNED_TO_CORE 0 /* unicore part */

/* 1 = BLE only (ESP_BT_MODE_BLE). */
#define CONFIG_BT_CTRL_MODE_EFF 1

/* Peripheral role: advertise and accept one connection. IDF defaults to 6;
 * each activity costs controller RAM. */
#define CONFIG_BT_CTRL_BLE_MAX_ACT_EFF 6 /* matches stock IDF */

/* Modem sleep off. Sleep needs a 32 kHz clock and the MAC/BB power-down
 * retention path, neither of which this port has, and full PHY calibration is
 * redone on every boot. */
#define CONFIG_BT_CTRL_SLEEP_MODE_EFF  0
#define CONFIG_BT_CTRL_SLEEP_CLOCK_EFF 0

/* 1 = virtual HCI, i.e. function calls rather than a UART. */
#define CONFIG_BT_CTRL_HCI_TL_EFF 1

#define CONFIG_BT_CTRL_BLE_STATIC_ACL_TX_BUF_NB 0
#define CONFIG_BT_CTRL_ADV_DUP_FILT_MAX         30
#define CONFIG_BT_CTRL_CE_LENGTH_TYPE_EFF       0  /* original method */
#define CONFIG_BT_CTRL_TX_ANTENNA_INDEX_EFF     0
#define CONFIG_BT_CTRL_RX_ANTENNA_INDEX_EFF     0
#define CONFIG_BT_CTRL_DFT_TX_POWER_LEVEL_EFF   11 /* ESP_PWR_LVL_P9, +9 dBm */

/* Hardware CCA off (IDF default). */
#define CONFIG_BT_CTRL_HW_CCA_EFF 0
#define CONFIG_BT_CTRL_HW_CCA_VAL 75 /* matches stock IDF */
/* #define CONFIG_BT_BLE_CCA_MODE -- disabled. */

/* Scan duplicate filtering. Unused while we only advertise, but the controller
 * still validates the fields. */
#define CONFIG_BT_CTRL_SCAN_DUPL_TYPE                 0
#define CONFIG_BT_CTRL_SCAN_DUPL_CACHE_SIZE           100
#define CONFIG_BT_CTRL_MESH_DUPL_SCAN_CACHE_SIZE      100
#define CONFIG_BT_CTRL_DUPL_SCAN_CACHE_REFRESH_PERIOD 0
/* #define CONFIG_BT_CTRL_BLE_MESH_SCAN_DUPL_EN     -- disabled. */
/* #define CONFIG_BT_CTRL_SCAN_BACKOFF_UPPERLIMITMAX -- disabled. */

/* No Wi-Fi in this build, so no coexistence time limit. */
#define CONFIG_BT_CTRL_COEX_PHY_CODED_TX_RX_TLIM_EFF 0

/* Link-layer procedures. Enabled ones only. */
#define CONFIG_BT_CTRL_CHAN_ASS_EN 1
#define CONFIG_BT_CTRL_LE_PING_EN  1
/* #define CONFIG_BT_CTRL_BLE_LLCP_CONN_UPDATE     -- disabled. */
/* #define CONFIG_BT_CTRL_BLE_LLCP_CHAN_MAP_UPDATE -- disabled. */
/* #define CONFIG_BT_CTRL_BLE_LLCP_PHY_UPDATE      -- disabled. */
/* #define CONFIG_BT_CTRL_AGC_RECORRECT_EN         -- disabled. */
/* #define CONFIG_BT_CTRL_CODED_AGC_RECORRECT_EN   -- disabled. */
/* #define CONFIG_BT_CTRL_CHECK_CONNECT_IND_ACCESS_ADDRESS -- disabled. */

/*
 * Roles and features. These must match the set of ROM linker scripts that are
 * linked, and the relationship is inverted: ESP-IDF pulls in
 * esp32c3.rom.ble_<feature>.ld only when the feature is DISABLED, replacing the
 * archive's implementation with a ROM stub. We link the archive's full
 * implementations, so every feature it implements has to be declared enabled --
 * otherwise the controller is configured for a build it was not linked as.
 *
 * This mirrors a working stock ESP-IDF bleprph build on this board, which
 * reports: ADV:1, BLE_50:1, DTM:1, SCAN:1, CCA:0, SMP:1, CONNECT:1.
 */
#define CONFIG_BT_CTRL_BLE_ADV             1
#define CONFIG_BT_CTRL_BLE_SECURITY_ENABLE 1
#define CONFIG_BT_CTRL_BLE_SCAN            1
#define CONFIG_BT_CTRL_BLE_MASTER          1
#define CONFIG_BT_CTRL_DTM_ENABLE          1
/* #define CONFIG_BT_CTRL_BLE_TEST   -- stock leaves QA test off. */

/* BLE 5.0 on, matching stock. Same reasoning as above: the archive implements
 * the 5.0 features, so declaring them off would contradict what is linked. */
#define CONFIG_BT_BLE_50_FEATURES_SUPPORTED 1
/* CONFIG_BT_NIMBLE_50_FEATURE_SUPPORT is the host's view; left to NimBLE. */
/* #define CONFIG_BT_BLE_ADV_DATA_LENGTH_ZERO_AUX -- stock default off. */

/* Controller runs from ROM/IRAM, not flash. See README.md for why.
 * #define CONFIG_BT_CTRL_RUN_IN_FLASH_ONLY */

/* Controller logging off.
 * #define CONFIG_BT_CTRL_LE_LOG_EN
 * #define CONFIG_BT_CTRL_LE_LOG_MODE_EN
 * #define CONFIG_BT_CTRL_LE_LOG_LEVEL */
