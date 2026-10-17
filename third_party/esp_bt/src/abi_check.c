/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Compile-time guard on the layout of the struct we hand to the prebuilt
 * controller. esp_bt.h is vendored verbatim from ESP-IDF v5.4.4, so the layout
 * is right by construction -- these assertions exist to make an accidental
 * edit, a toolchain ABI difference, or a careless IDF bump fail the build
 * instead of silently corrupting memory inside a binary we cannot debug.
 *
 * The numbers below were measured with this toolchain against the vendored
 * header; if one trips, re-derive it rather than adjusting it to taste.
 *
 * Emits no code.
 */

#include <stddef.h>

#include "esp_bt.h"

/* rv32: 46 fields packed to 72 bytes with the natural padding. */
_Static_assert(sizeof(esp_bt_controller_config_t) == 72,
               "esp_bt_controller_config_t layout changed -- the controller "
               "binary will misread its configuration");

/* Spot-check the fields whose misplacement would be least obvious at runtime:
 * the magic/version the controller validates, and the pointer-aligned hole
 * after hci_tl_type. */
_Static_assert(offsetof(esp_bt_controller_config_t, magic) == 0, "magic moved");
_Static_assert(offsetof(esp_bt_controller_config_t, version) == 4, "version moved");
_Static_assert(offsetof(esp_bt_controller_config_t, controller_task_stack_size) == 8,
               "controller_task_stack_size moved");
_Static_assert(offsetof(esp_bt_controller_config_t, hci_tl_funcs) == 24,
               "hci_tl_funcs moved");
_Static_assert(offsetof(esp_bt_controller_config_t, cfg_mask) == 32, "cfg_mask moved");

/* The controller checks these two before anything else. */
_Static_assert(ESP_BT_CTRL_CONFIG_MAGIC_VAL == 0x5A5AA5A5, "config magic changed");
_Static_assert(ESP_BT_CTRL_CONFIG_VERSION == 0x02509280, "config version changed");
