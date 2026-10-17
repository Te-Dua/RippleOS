/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/drivers/mic.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
  MicDataHandlerCB data_handler;
  void *handler_context;
  int16_t *audio_buffer;
  size_t audio_buffer_len;
  size_t filled;
  bool is_initialized;
  bool is_running;
} MicDeviceState;

typedef const struct MicDevice {
  MicDeviceState *state;
  uint32_t channels;
} MicDevice;
