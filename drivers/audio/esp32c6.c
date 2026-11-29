/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * SPEAKER and MIC of the Waveshare ESP32-C6 AMOLED board, on the I2S core in
 * esp32c6_i2s.c. The core moves fixed 10 ms stereo blocks at 16 kHz; these
 * DAIs copy them to and from the card's ring, period by period, and hand
 * each period back with pbl_audio_period_elapsed().
 */

#include <errno.h>
#include <string.h>

#include <pbl/drivers/audio.h>
#include <pbl/drivers/audio/esp32c6_i2s.h>

#define GAIN_DAC_MIN_MDB (-45000)
#define GAIN_DAC_MAX_MDB (-18000)
#define GAIN_DAC_STEP_MDB 500
#define GAIN_DAC_DEFAULT_MDB (-26000)

#define GAIN_ADC_MIN_MDB 0
#define GAIN_ADC_MAX_MDB 37000
#define GAIN_ADC_STEP_MDB 1000
#define GAIN_ADC_DEFAULT_MDB 30000

//! The card's state of the stream \a dir, for the gain and mute it holds.
static const struct pbl_audio_stream_state *prv_stream_state(const struct pbl_audio_dai *dai,
                                                             enum pbl_audio_dir dir) {
  return &pbl_audio_dai_card(dai)->state->streams[dir];
}

struct prv_cursor {
  uint8_t period;
  size_t frame;
};

/* ── Playback ─────────────────────────────────────────────────────── */

/*
 * Two cascaded high-pass biquads, 600 Hz, Q 0.707. The speaker is small enough
 * that below about 400 Hz it buzzes: a 300 Hz tone is audibly distorted while
 * 500 Hz and up are clean, with the I2S data and the codec shown to be exact.
 * Q14 coefficients, 16 kHz.
 */
#define HPF_B0 13868
#define HPF_B1 (-27737)
#define HPF_A1 (-27348)
#define HPF_A2 11741

struct prv_biquad {
  int32_t x1, x2, y1, y2;
};

static struct prv_biquad s_hpf[2];
static struct prv_cursor s_tx;

static int32_t prv_biquad(struct prv_biquad *f, int32_t x) {
  const int64_t acc = (int64_t)HPF_B0 * x + (int64_t)HPF_B1 * f->x1 + (int64_t)HPF_B0 * f->x2 -
                      (int64_t)HPF_A1 * f->y1 - (int64_t)HPF_A2 * f->y2;
  int32_t y = (int32_t)((acc + (1 << 13)) >> 14);
  if (y > INT16_MAX) {
    y = INT16_MAX;
  } else if (y < INT16_MIN) {
    y = INT16_MIN;
  }
  f->x2 = f->x1;
  f->x1 = x;
  f->y2 = f->y1;
  f->y1 = y;
  return y;
}

static int prv_dac_volume(int32_t gain_mdb, bool mute) {
  if (mute) {
    return 0;
  }
  return (int)(((gain_mdb - GAIN_DAC_MIN_MDB) * 100) / (GAIN_DAC_MAX_MDB - GAIN_DAC_MIN_MDB));
}

static void prv_tx_hook(int16_t *stereo, void *context) {
  const struct pbl_audio *audio = context;
  const struct pbl_audio_stream *stream = pbl_audio_stream(audio, PBL_AUDIO_PLAYBACK);

  for (size_t i = 0U; i < AUDIO_I2S_BLOCK_FRAMES; i++) {
    const int16_t *period = pbl_audio_period(audio, PBL_AUDIO_PLAYBACK, s_tx.period);
    int32_t s = period[s_tx.frame * stream->channels];
    if (stream->channels > 1U) {
      s = (s + period[s_tx.frame * stream->channels + 1U]) / 2;
    }
    s = prv_biquad(&s_hpf[1], prv_biquad(&s_hpf[0], s));
    stereo[2U * i] = (int16_t)s;
    stereo[2U * i + 1U] = (int16_t)s;

    if (++s_tx.frame == stream->period_frames) {
      s_tx.frame = 0U;
      s_tx.period = (s_tx.period + 1U) % stream->periods;
      pbl_audio_period_elapsed(audio, PBL_AUDIO_PLAYBACK);
    }
  }
}

static void prv_speaker_get_caps(const struct pbl_audio_dai *dai, enum pbl_audio_dir dir,
                                 struct pbl_audio_caps *caps) {
  *caps = (struct pbl_audio_caps){
    .rates = PBL_AUDIO_RATE_16000,
    .min_channels = 1U,
    .max_channels = 2U,
    .gain_min_mdb = GAIN_DAC_MIN_MDB,
    .gain_max_mdb = GAIN_DAC_MAX_MDB,
    .gain_step_mdb = GAIN_DAC_STEP_MDB,
    .gain_default_mdb = GAIN_DAC_DEFAULT_MDB,
  };
}

static int prv_speaker_start(const struct pbl_audio_dai *dai, enum pbl_audio_dir dir,
                             const struct pbl_audio_stream *stream,
                             int32_t gain_mdb, bool mute) {
  s_tx = (struct prv_cursor){0};
  memset(s_hpf, 0, sizeof(s_hpf));
  audio_i2s_set_volume(prv_dac_volume(gain_mdb, mute));
  return audio_i2s_start(AudioI2SDirTx, prv_tx_hook, (void *)pbl_audio_dai_card(dai)) ? 0 : -EIO;
}

static int prv_speaker_stop(const struct pbl_audio_dai *dai, enum pbl_audio_dir dir) {
  audio_i2s_stop(AudioI2SDirTx);
  return 0;
}

static int prv_speaker_set_gain(const struct pbl_audio_dai *dai, enum pbl_audio_dir dir,
                                int32_t gain_mdb) {
  audio_i2s_set_volume(prv_dac_volume(gain_mdb, prv_stream_state(dai, dir)->mute));
  return 0;
}

static int prv_speaker_set_mute(const struct pbl_audio_dai *dai, enum pbl_audio_dir dir, bool mute) {
  audio_i2s_set_volume(prv_dac_volume(prv_stream_state(dai, dir)->gain_mdb, mute));
  return 0;
}

const struct pbl_audio_dai_ops pbl_audio_esp32c6_speaker_ops = {
  .get_caps = prv_speaker_get_caps,
  .start = prv_speaker_start,
  .stop = prv_speaker_stop,
  .set_gain = prv_speaker_set_gain,
  .set_mute = prv_speaker_set_mute,
};


/* ── Capture ──────────────────────────────────────────────────────── */

static struct prv_cursor s_rx;

static void prv_rx_hook(const int16_t *stereo, void *context) {
  const struct pbl_audio *audio = context;
  const struct pbl_audio_stream *stream = pbl_audio_stream(audio, PBL_AUDIO_CAPTURE);

  for (size_t i = 0U; i < AUDIO_I2S_BLOCK_FRAMES; i++) {
    int16_t *period = pbl_audio_period(audio, PBL_AUDIO_CAPTURE, s_rx.period);
    /* The microphone is on the left slot of the ES7210 output. */
    for (uint8_t ch = 0U; ch < stream->channels; ch++) {
      period[s_rx.frame * stream->channels + ch] = stereo[2U * i];
    }

    if (++s_rx.frame == stream->period_frames) {
      s_rx.frame = 0U;
      s_rx.period = (s_rx.period + 1U) % stream->periods;
      pbl_audio_period_elapsed(audio, PBL_AUDIO_CAPTURE);
    }
  }
}

static int prv_adc_gain_db(int32_t gain_mdb, bool mute) {
  return mute ? 0 : (int)(gain_mdb / 1000);
}

static void prv_mic_get_caps(const struct pbl_audio_dai *dai, enum pbl_audio_dir dir,
                             struct pbl_audio_caps *caps) {
  *caps = (struct pbl_audio_caps){
    .rates = PBL_AUDIO_RATE_16000,
    .min_channels = 1U,
    .max_channels = 2U,
    .gain_min_mdb = GAIN_ADC_MIN_MDB,
    .gain_max_mdb = GAIN_ADC_MAX_MDB,
    .gain_step_mdb = GAIN_ADC_STEP_MDB,
    .gain_default_mdb = GAIN_ADC_DEFAULT_MDB,
  };
}

static int prv_mic_start(const struct pbl_audio_dai *dai, enum pbl_audio_dir dir,
                         const struct pbl_audio_stream *stream,
                         int32_t gain_mdb, bool mute) {
  s_rx = (struct prv_cursor){0};
  audio_i2s_set_mic_gain(prv_adc_gain_db(gain_mdb, mute));
  return audio_i2s_start(AudioI2SDirRx, prv_rx_hook, (void *)pbl_audio_dai_card(dai)) ? 0 : -EIO;
}

static int prv_mic_stop(const struct pbl_audio_dai *dai, enum pbl_audio_dir dir) {
  audio_i2s_stop(AudioI2SDirRx);
  return 0;
}

static int prv_mic_set_gain(const struct pbl_audio_dai *dai, enum pbl_audio_dir dir,
                            int32_t gain_mdb) {
  audio_i2s_set_mic_gain(prv_adc_gain_db(gain_mdb, prv_stream_state(dai, dir)->mute));
  return 0;
}

const struct pbl_audio_dai_ops pbl_audio_esp32c6_mic_ops = {
  .get_caps = prv_mic_get_caps,
  .start = prv_mic_start,
  .stop = prv_mic_stop,
  .set_gain = prv_mic_set_gain,
};
