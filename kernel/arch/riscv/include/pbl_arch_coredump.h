/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

// No ARM exception frame to capture: RISC-V faults enter through the trap
// handler, and the shared Cortex-M fault handlers are stubs here.
#define PBL_ARCH_COREDUMP_FAULT_ENTRY ""
