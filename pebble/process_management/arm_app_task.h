/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "process_management/process_manager.h"

//! Interpret the app \a ctx loaded, starting at \a entry_point. Exits the
//! task through sys_exit() if the app stops anywhere but its own return.
void arm_app_task_run(const ProcessContext *ctx, void *entry_point);
