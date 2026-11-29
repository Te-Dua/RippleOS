/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * No-op drivers for peripherals none of the RISC-V boards has: vibration motor
 * and OTP. Shared by every RISC-V SoC; what differs between them (the cycle
 * counter, buttons) stays in the SoC.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include <pbl/drivers/vibe.h>
#include <pbl/drivers/otp.h>
#include <pbl/drivers/mcu.h>

/* ── Vibration ─────────────────────────────────────────────────────── */

void vibe_ctl(bool on) { (void)on; }
int8_t vibe_get_braking_strength(void) { return 0; }
void vibe_set_strength(int8_t s) { (void)s; }

/* ── OTP ───────────────────────────────────────────────────────────── */

bool otp_is_locked(const uint8_t index) { (void)index; return false; }
char *otp_get_slot(const uint8_t index) { (void)index; return NULL; }

/* ── MCU ──────────────────────────────────────────────────────────── */

int mcu_get_serial(void *buf, size_t *buf_sz) {
  (void)buf;
  if (buf_sz) *buf_sz = 0;
  return 0;
}

/* ── Driver init stubs ────────────────────────────────────────────── */

void vibe_apply_calibration(uint8_t cali) { (void)cali; }

/* ── Vibration (additional) ───────────────────────────────────────── */

void vibe_init(void) {}
