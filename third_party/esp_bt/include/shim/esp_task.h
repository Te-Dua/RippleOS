/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Stands in for ESP-IDF's esp_task.h. Only the controller task's stack and
 * priority are needed, both consumed by BT_CONTROLLER_INIT_CONFIG_DEFAULT().
 */

#pragma once

#include "FreeRTOS.h"

/*
 * IDF uses ESP_TASK_PRIO_MAX - 2, which is 23 of its 25 priority levels: the
 * link layer expects to outrank everything else in the system. PebbleOS builds
 * FreeRTOS with configMAX_PRIORITIES = 5, and KernelMain already sits at 3 with
 * the timer task at 4, so there is no room for that.
 *
 * Sitting just under the timer task is the closest available fit. Watch this
 * if advertising proves unstable -- the honest fix is more priority levels, not
 * a different number here.
 */
#define ESP_TASK_BT_CONTROLLER_PRIO (configMAX_PRIORITIES - 1)

/*
 * IDF: 3584 + TASK_EXTRA_STACK_SIZE. Rounded up; the controller rejects a
 * config whose stack is smaller than this (bt.c validates it at init).
 */
/*
 * IDF uses 4096. The VHCI receive callback runs on this task, and our logging
 * path (hex-formatting each HCI packet) needs more headroom than IDF's, so 4096
 * overflows during bring-up.
 */
#define ESP_TASK_BT_CONTROLLER_STACK 16384
