/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

//! Raw console lines for the RISC-V port's interpreter traces and fault
//! reports, which have to reach the console when logging cannot: during
//! bring-up, and from a fault. Written through the console, so they keep its
//! lock and line handling.

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <pbl/console/console.h>

static inline void dbgserial_putstr(const char *str) {
  pbl_console_write(str, strlen(str));
  pbl_console_write("\r\n", 2);
}

static inline void dbgserial_putstr_fmt(char *buffer, unsigned int buffer_size, const char *fmt,
                                        ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buffer, buffer_size, fmt, ap);
  va_end(ap);
  dbgserial_putstr(buffer);
}

static inline void dbgserial_flush(void) {
  pbl_console_flush();
}
