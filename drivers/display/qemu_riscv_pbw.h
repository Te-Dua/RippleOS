/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stddef.h>
#include <stdint.h>

//! Snapshot of QEMU fw_cfg file "opt/pebble/pbw", captured during display_init
//! while the fw_cfg MMIO window is known to work (same path as etc/ramfb).
void qemu_riscv_fwcfg_capture_pbw(void);

//! Returns NULL / *len_out=0 if no .pbw was passed on the QEMU command line.
const uint8_t *qemu_riscv_fwcfg_pbw(size_t *len_out);
