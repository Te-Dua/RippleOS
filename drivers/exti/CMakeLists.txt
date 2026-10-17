# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

# ESP32 GPIO interrupts. Upstream moved its SoCs onto the GPIO port's
# interrupt controller; the ESP32 ones still use the EXTI shims.
pbl_library()
pbl_library_sources_ifdef(CONFIG_EXTI_ESP32C3 esp32c3.c)
pbl_library_sources_ifdef(CONFIG_EXTI_ESP32C6 esp32c6.c)
