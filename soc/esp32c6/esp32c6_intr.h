/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Runtime interrupt allocation for the ESP32-C6. Same API as
 * soc/esp32c3/esp32c3_intr.h -- only the register plumbing behind it differs,
 * so third_party/esp_radio_rs/glue.c can select between the two with one
 * #ifdef instead of a second code path.
 *
 * The C6 does not have the C3's flat matrix-plus-priority arrangement: the
 * matrix maps a source onto one of 28 external lines, and a PLIC decides which
 * line the core sees. See intr.c.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef void (*esp32c6_intr_handler_t)(void *arg);

/*
 * Route a peripheral source to a free CPU line and register its handler.
 *
 * Priority is 1..15. Every ISR on this port runs with MIE clear, so priority
 * only breaks ties between simultaneously pending lines -- it does not give
 * pre-emption. Returns 0 and stores the chosen line in line_out on success.
 */
int esp32c6_intr_alloc(int source, int priority, bool edge_triggered,
                       esp32c6_intr_handler_t handler, void *arg, int *line_out);

void esp32c6_intr_free(int line);

/* Set default line priorities and the PLIC threshold. Call before interrupts
 * are enabled. */
void esp32c6_intr_init(void);

/* Bind a handler onto a line whose routing was programmed elsewhere -- the
 * esp-radio controller enables its own matrix entry. */
int esp32c6_intr_attach(int line, esp32c6_intr_handler_t handler, void *arg);

void esp32c6_intr_enable(int line);
void esp32c6_intr_disable(int line);

/* Log matrix + PLIC state for an allocated line (bring-up diagnostics). */
void esp32c6_intr_dump(int line);

/* Bring-up diagnostic: OR of PLIC pending bits over a sampling loop. */
uint32_t esp32c6_intr_sample_pending(uint32_t iterations);

/* Called from the shared trampoline in kernel/arch/riscv. Not for driver use. */
void esp32c6_intr_dispatch(uint32_t line);
