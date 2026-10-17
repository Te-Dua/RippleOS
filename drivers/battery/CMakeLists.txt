# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_library_sources_ifdef(CONFIG_BATTERY_AXP2101 axp2101.c)
pbl_library_sources_ifdef(CONFIG_BATTERY_ESP32C3 esp32c3.c)
pbl_library()
pbl_library_sources(simple_battery.c)
