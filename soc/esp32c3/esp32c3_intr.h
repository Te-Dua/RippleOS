/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Runtime interrupt allocation for the ESP32-C3 interrupt matrix. Drivers with
 * a compile-time trampoline in portASM.S do not need this; it exists for the
 * BLE controller, which allocates its lines at runtime.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef void (*esp32c3_intr_handler_t)(void *arg);

/*
 * Route a peripheral source to a free CPU line and register its handler.
 *
 * Priority is 1..15. Every ISR on this port runs with MIE clear, so priority
 * only breaks ties between simultaneously pending lines -- it does not give
 * pre-emption. Returns 0 and stores the chosen line in line_out on success.
 */
int esp32c3_intr_alloc(int source, int priority, bool edge_triggered,
                       esp32c3_intr_handler_t handler, void *arg, int *line_out);

void esp32c3_intr_free(int line);
/* Set default line priorities and the matrix threshold. Call before
 * interrupts are enabled. */
void esp32c3_intr_init(void);

/* Bind a handler onto a line whose routing was programmed elsewhere -- the
 * esp-radio controller enables its own matrix entry. */
int esp32c3_intr_attach(int line, esp32c3_intr_handler_t handler, void *arg);

void esp32c3_intr_enable(int line);

/* Log matrix + core state for an allocated line (bring-up diagnostics). */
void esp32c3_intr_dump(int line);

/* Bring-up diagnostic: OR of matrix pending bits over a sampling loop. */
uint32_t esp32c3_intr_sample_pending(uint32_t iterations);
void esp32c3_intr_disable(int line);

/* Called from the shared trampoline in portASM.S. Not for driver use. */
void esp32c3_intr_dispatch(uint32_t line);
