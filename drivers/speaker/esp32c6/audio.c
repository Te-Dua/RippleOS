/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Speaker output on the ESP32-C6 AMOLED board: 16 kHz mono from the speaker
 * service, played as duplicated stereo through the ES8311.
 *
 * audio_write() fills a mono FIFO; the I2S layer drains it one block at a
 * time and asks the service for more once there is room. An empty FIFO plays
 * silence rather than repeating old data.
 */

#include <pbl/drivers/speaker/esp32c6/audio.h>

#include <pbl/drivers/audio_i2s/esp32c6_i2s.h>
#include "pbl/kernel/mutex.h"
#include <pbl/kernel/assert.h>
#include <pbl/kernel/fatal.h>

#include <string.h>

#define FIFO_SAMPLES 2048u  /* 128 ms */
/* The service refills 512 samples at a time; ask again once that fits. */
#define REFILL_SAMPLES 512u

/*
 * Two cascaded high-pass biquads, 600 Hz, Q 0.707. The speaker is small enough that below about 400 Hz it buzzes: a
 * 300 Hz tone is audibly distorted while 500 Hz and up are clean, with the
 * I2S data and the codec shown to be exact. Q14 coefficients, 16 kHz.
 */
#define HPF_B0  13868
#define HPF_B1 (-27737)
#define HPF_A1 (-27348)
#define HPF_A2  11741

typedef struct {
  int32_t x1, x2, y1, y2;
} Biquad;
static Biquad s_hpf[2];

static int32_t prv_biquad(Biquad *f, int32_t x) {
  const int64_t acc = (int64_t)HPF_B0 * x + (int64_t)HPF_B1 * f->x1 + (int64_t)HPF_B0 * f->x2 -
                      (int64_t)HPF_A1 * f->y1 - (int64_t)HPF_A2 * f->y2;
  int32_t y = (int32_t)((acc + (1 << 13)) >> 14);
  if (y > 32767) {
    y = 32767;
  } else if (y < -32768) {
    y = -32768;
  }
  f->x2 = f->x1;
  f->x1 = x;
  f->y2 = f->y1;
  f->y1 = y;
  return y;
}

static int16_t s_fifo[FIFO_SAMPLES];
static uint32_t s_head;  /* next sample to play */
static uint32_t s_count;
static PBL_MUTEX_DEFINE(s_fifo_lock);
static AudioDevice *s_dev;

static void prv_tx_hook(int16_t *stereo, void *context) {
  bool ask = false;

  pbl_mutex_lock(&s_fifo_lock, PBL_FOREVER);
  for (uint32_t i = 0; i < AUDIO_I2S_BLOCK_FRAMES; i++) {
    int16_t s = 0;
    if (s_count > 0) {
      s = s_fifo[s_head];
      s_head = (s_head + 1u) % FIFO_SAMPLES;
      s_count--;
    }
    s = (int16_t)prv_biquad(&s_hpf[1], prv_biquad(&s_hpf[0], s));
    stereo[2 * i] = s;
    stereo[2 * i + 1] = s;
  }
  AudioDeviceState *state = s_dev ? s_dev->state : NULL;
  if (state && state->trans_cb && !state->refill_pending &&
      (FIFO_SAMPLES - s_count) >= REFILL_SAMPLES) {
    state->refill_pending = true;
    ask = true;
  }
  pbl_mutex_unlock(&s_fifo_lock);

  if (ask) {
    uint32_t free_bytes = (FIFO_SAMPLES - s_count) * sizeof(int16_t);
    s_dev->state->trans_cb(&free_bytes);
  }
}

void audio_init(AudioDevice *dev) {
  PBL_ASSERTN(dev && dev->state);
  s_dev = dev;
  dev->state->trans_cb = NULL;
  dev->state->refill_pending = false;
}

void audio_start(AudioDevice *dev, AudioTransCB cb) {
  pbl_mutex_lock(&s_fifo_lock, PBL_FOREVER);
  s_head = 0;
  s_count = 0;
  memset(s_hpf, 0, sizeof(s_hpf));
  dev->state->trans_cb = cb;
  dev->state->refill_pending = true;
  pbl_mutex_unlock(&s_fifo_lock);

  audio_i2s_start(AudioI2SDirTx, prv_tx_hook, NULL);

  /* Prime the pipeline: the first block is already on its way out. */
  uint32_t free_bytes = FIFO_SAMPLES * sizeof(int16_t);
  cb(&free_bytes);
}

uint32_t audio_write(AudioDevice *dev, void *buf, uint32_t size) {
  const int16_t *samples = buf;
  uint32_t n = size / sizeof(int16_t);

  pbl_mutex_lock(&s_fifo_lock, PBL_FOREVER);
  if (n > FIFO_SAMPLES - s_count) {
    n = FIFO_SAMPLES - s_count;
  }
  uint32_t tail = (s_head + s_count) % FIFO_SAMPLES;
  for (uint32_t i = 0; i < n; i++) {
    s_fifo[tail] = samples[i];
    tail = (tail + 1u) % FIFO_SAMPLES;
  }
  s_count += n;
  dev->state->refill_pending = false;
  const uint32_t free_bytes = (FIFO_SAMPLES - s_count) * sizeof(int16_t);
  pbl_mutex_unlock(&s_fifo_lock);
  return free_bytes;
}

void audio_set_volume(AudioDevice *dev, int volume) {
  audio_i2s_set_volume(volume);
}

void audio_stop(AudioDevice *dev) {
  audio_i2s_stop(AudioI2SDirTx);
  pbl_mutex_lock(&s_fifo_lock, PBL_FOREVER);
  dev->state->trans_cb = NULL;
  s_count = 0;
  pbl_mutex_unlock(&s_fifo_lock);
}
