/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Microphone input on the ESP32-C6 AMOLED board: the ES7210 delivers MIC1 and
 * MIC2 as the two I2S slots; the left slot is handed up as 16 kHz mono.
 *
 * The I2S layer calls the receive hook from the timer task with its own lock
 * held. The consumer's handler must not run there: the voice service encodes
 * Speex in it, which the timer task's stack cannot hold, and it takes locks of
 * its own that it also holds while calling mic_stop(). So the hook only copies
 * samples into a ring, and the handler runs on the system task, as on SF32LB52.
 */

#include <pbl/drivers/mic.h>
#include <pbl/drivers/mic/esp32c6/mic_definitions.h>
#include "board/board.h"

#include <pbl/drivers/audio_i2s/esp32c6_i2s.h>
#include <pbl/shell/shell.h>
#include <pbl/util/size.h>
#include <pbl/kernel/delay.h>
#include "pbl/kernel/mutex.h"
#include "pbl/services/system_task.h"
#include <pbl/kernel/assert.h>
#include <pbl/kernel/fatal.h>

#include <stdlib.h>

#define RING_SAMPLES 2048u  /* 128 ms */

static int16_t s_ring[RING_SAMPLES];
static uint32_t s_ring_head;   /* next sample to hand up */
static uint32_t s_ring_count;
static bool s_dispatch_pending;
static PBL_MUTEX_DEFINE(s_ring_lock);
volatile uint32_t g_mic_dropped_samples;

//! System task: hand up whole buffers while there are samples for them.
static void prv_dispatch(void *data) {
  MicDevice *this = data;
  MicDeviceState *state = this->state;

  pbl_mutex_lock(&s_ring_lock, PBL_FOREVER);
  s_dispatch_pending = false;
  pbl_mutex_unlock(&s_ring_lock);

  while (state->is_running) {
    const size_t want = state->audio_buffer_len - state->filled;
    pbl_mutex_lock(&s_ring_lock, PBL_FOREVER);
    const size_t n = (s_ring_count < want) ? s_ring_count : want;
    for (size_t i = 0; i < n; i++) {
      state->audio_buffer[state->filled + i] = s_ring[s_ring_head];
      s_ring_head = (s_ring_head + 1u) % RING_SAMPLES;
    }
    s_ring_count -= n;
    pbl_mutex_unlock(&s_ring_lock);

    state->filled += n;
    if (state->filled < state->audio_buffer_len) {
      return;
    }
    state->filled = 0;
    state->data_handler(state->audio_buffer, state->audio_buffer_len, state->handler_context);
  }
}

//! Timer task, I2S lock held: copy the left slot and wake the system task.
static void prv_rx_hook(const int16_t *stereo, void *context) {
  MicDevice *this = context;
  bool wake = false;

  if (!this->state->is_running) {
    return;
  }
  pbl_mutex_lock(&s_ring_lock, PBL_FOREVER);
  for (uint32_t i = 0; i < AUDIO_I2S_BLOCK_FRAMES; i++) {
    if (s_ring_count == RING_SAMPLES) {
      g_mic_dropped_samples += AUDIO_I2S_BLOCK_FRAMES - i;
      break;
    }
    s_ring[(s_ring_head + s_ring_count) % RING_SAMPLES] = stereo[2 * i];
    s_ring_count++;
  }
  if (!s_dispatch_pending) {
    s_dispatch_pending = true;
    wake = true;
  }
  pbl_mutex_unlock(&s_ring_lock);

  if (wake && !system_task_add_callback(prv_dispatch, (void *)this)) {
    pbl_mutex_lock(&s_ring_lock, PBL_FOREVER);
    s_dispatch_pending = false;
    pbl_mutex_unlock(&s_ring_lock);
  }
}

void mic_init(MicDevice *this) {
  PBL_ASSERTN(this && this->state);
  this->state->is_initialized = true;
}

void mic_set_volume(MicDevice *this, uint16_t volume) {
  /* The service passes a raw gain; clamp to what the ADC can do. */
  audio_i2s_set_mic_gain(volume > 37 ? 37 : (int)volume);
}

bool mic_start(MicDevice *this, MicDataHandlerCB data_handler, void *context,
               int16_t *audio_buffer, size_t audio_buffer_len) {
  MicDeviceState *state = this->state;
  if (state->is_running) {
    return false;
  }
  state->data_handler = data_handler;
  state->handler_context = context;
  state->audio_buffer = audio_buffer;
  state->audio_buffer_len = audio_buffer_len;
  state->filled = 0;
  pbl_mutex_lock(&s_ring_lock, PBL_FOREVER);
  s_ring_head = 0;
  s_ring_count = 0;
  pbl_mutex_unlock(&s_ring_lock);
  state->is_running = true;
  if (!audio_i2s_start(AudioI2SDirRx, prv_rx_hook, (void *)this)) {
    state->is_running = false;
    return false;
  }
  return true;
}

void mic_stop(MicDevice *this) {
  this->state->is_running = false;
  audio_i2s_stop(AudioI2SDirRx);
}

bool mic_is_running(MicDevice *this) {
  return this->state->is_running;
}

uint32_t mic_get_channels(MicDevice *this) {
  return this->channels;
}

/* Console capture: reports level statistics rather than the samples, which
 * are too many for a prompt. Speak or tap near the board while it runs. */
static struct {
  uint32_t samples;
  uint32_t peak;
  uint64_t sum_sq;
  int32_t dc_sum;
} s_stats;
static int16_t s_stats_buf[160];

static void prv_stats_handler(int16_t *samples, size_t count, void *context) {
  for (size_t i = 0; i < count; i++) {
    const int32_t v = samples[i];
    const uint32_t a = (uint32_t)(v < 0 ? -v : v);
    if (a > s_stats.peak) {
      s_stats.peak = a;
    }
    s_stats.sum_sq += (uint64_t)v * (uint64_t)v;
    s_stats.dc_sum += v;
  }
  s_stats.samples += count;
}

static void prv_print_stats(const struct pbl_shell *sh) {
  uint32_t rms = 0;
  int32_t dc = 0;
  if (s_stats.samples) {
    uint64_t mean = s_stats.sum_sq / s_stats.samples;
    uint32_t r = 0;
    while ((uint64_t)(r + 1) * (r + 1) <= mean) {
      r++;
    }
    rms = r;
    dc = s_stats.dc_sum / (int32_t)s_stats.samples;
  }
  pbl_shell_print(sh, "samples %lu peak %lu rms %lu dc %ld", (unsigned long)s_stats.samples,
                  (unsigned long)s_stats.peak, (unsigned long)rms, (long)dc);
}

//! mic_level [seconds]: capture and report level statistics.
static int prv_cmd_mic_level(const struct pbl_shell *sh, size_t argc, char **argv) {
  const int secs = (argc > 1) ? atoi(argv[1]) : 1;
  memset(&s_stats, 0, sizeof(s_stats));
  if (!mic_start(MIC, prv_stats_handler, nullptr, s_stats_buf, ARRAY_LENGTH(s_stats_buf))) {
    pbl_shell_print(sh, "mic did not start");
    return -1;
  }
  pbl_sleep_ms((secs > 0 ? secs : 1) * 1000);
  mic_stop(MIC);
  prv_print_stats(sh);
  return 0;
}

PBL_SHELL_CMD_ARG_REGISTER(mic_level, nullptr, "Capture and report mic levels [seconds]",
                           prv_cmd_mic_level, 1, 1);
