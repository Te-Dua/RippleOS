/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <pbl/drivers/audio.h>

typedef struct AudioState {
  AudioTransCB trans_cb;
  bool refill_pending;
} AudioDeviceState;

struct AudioDevice {
  AudioDeviceState *state;
};
