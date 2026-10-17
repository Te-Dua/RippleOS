/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Stands in for ESP-IDF's esp_attr.h. Only the attributes the vendored PHY
 * headers use. Placement attributes are deliberately empty: our linker script
 * decides where things land, not IDF's.
 */

#pragma once

/* Marks a char array that is not a NUL-terminated string. */
#ifndef NONSTRING_ATTR
#if defined(__has_attribute)
#if __has_attribute(nonstring)
#define NONSTRING_ATTR __attribute__((nonstring))
#else
#define NONSTRING_ATTR
#endif
#else
#define NONSTRING_ATTR
#endif
#endif

#ifndef IRAM_ATTR
#define IRAM_ATTR
#endif

#ifndef DRAM_ATTR
#define DRAM_ATTR
#endif

#ifndef RTC_DATA_ATTR
#define RTC_DATA_ATTR
#endif
