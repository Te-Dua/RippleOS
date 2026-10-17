/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once
#include <stddef.h>
#include <stdint.h>

#include <system/reboot_reason.h>

#include <stdbool.h>

#ifdef CONFIG_SOC_ESP32C3
//! Set when this boot follows repeated brownouts, so the rest of the system can keep the load
//! down until the supply has recovered. Defined in soc/esp32c3/fault_report.c.
extern bool g_esp32c3_brownout_backoff;
#endif
[[noreturn]] void trigger_fault(RebootReasonCode reason_code, uint32_t lr);
