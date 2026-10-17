/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "process_management/app_install_types.h"

//! Install ARM pebble-app.bin images into app_db. On RISC-V the app task
//! interprets Thumb. qemu_riscv can also take a .pbw from fw_cfg
//! (opt/pebble/pbw) and install the Flint/Diorite slice.

void arm_app_sideload_init(void);

AppInstallId arm_app_sideload_install_id(void);

void command_arm_load(void);

#if defined(CONFIG_BOARD_QEMU_RISCV)
void command_arm_install(void);
#endif
