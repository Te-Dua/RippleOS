/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! Vibe patterns as bell strikes, for a board with a speaker and no motor.
//!
//! The chime is synthesised a chunk at a time into the speaker service's
//! stream ring from a repeating timer, so a pattern of any length costs a few
//! hundred bytes rather than a buffer the length of the clip.

#include <pbl/services/vibes/vibe_chime.h>

#include <math.h>
#include <stdlib.h>

#include <pbl/kernel/mutex.h>
#include <pbl/kernel/work.h>
#include <pbl/services/speaker/speaker_service.h>
#include <pbl/util/math.h>
#include <pbl/util/size.h>

#include <kernel/pebble_tasks.h>

#define CHIME_VOLUME 70
#define CHIME_RATE 8000
#define CHIME_MAX_STRIKES 64
#define CHIME_MAX_MS 8000
#define CHIME_VOICES 4
#define CHIME_ATTACK_SAMPLES (CHIME_RATE * 3 / 1000)
#define CHIME_FADE_SAMPLES (CHIME_RATE * 20 / 1000)
#define CHIME_CHUNK_SAMPLES 256
#define CHIME_FEED_MS 40
//! Feeding gives up once the ring has taken nothing for this long: something
//! of higher priority has the speaker.
#define CHIME_STALL_MS 1000
//! The stream is written from the high priority work queue, so it never
//! touches another task's stream.
#define CHIME_OWNER PebbleTask_SysWorkqHigh

//! A major pentatonic from A5 up to A6; stronger steps strike higher.
static const float s_scale_hz[] = {880.0f, 987.8f, 1108.7f, 1318.5f, 1480.0f, 1760.0f};

typedef struct {
  uint32_t start;  // in samples
  uint16_t on_ms;
  uint8_t strength;  // 1-100
} ChimeStrike;

//! One partial of a struck bell: a sine that decays exponentially, generated
//! by the damped two-pole recurrence y[n] = 2r cos(w) y[n-1] - r^2 y[n-2].
typedef struct {
  float a1, a2, y1, y2;
} ChimePartial;

typedef struct {
  ChimePartial fundamental;
  ChimePartial octave;
  uint32_t age;
  uint32_t lifetime;
  bool active;
} ChimeVoice;

static PBL_MUTEX_DEFINE(s_lock);
static bool s_playing;

static ChimeStrike s_strikes[CHIME_MAX_STRIKES];
static uint32_t s_num_strikes;
static uint32_t s_next_strike;
static ChimeVoice s_voices[CHIME_VOICES];
static uint32_t s_pos;
static uint32_t s_end;
static uint32_t s_stalled_ms;

static int16_t s_chunk[CHIME_CHUNK_SAMPLES];
static uint32_t s_chunk_bytes;
static uint32_t s_chunk_sent;

// ---- building the strike list -----------------------------------------------

static uint32_t s_build_ms;
static uint8_t s_build_prev;

static void prv_build_begin(void) {
  s_num_strikes = 0;
  s_build_ms = 0;
  s_build_prev = 0;
}

//! A step that runs the motor strikes, unless it continues the step before at
//! the same strength: then that strike rings longer instead.
static void prv_build_step(uint32_t duration_ms, int strength) {
  const uint8_t s = (uint8_t)PBL_MIN(abs(strength), 100);
  if (duration_ms == 0 || s_build_ms >= CHIME_MAX_MS) {
    return;
  }
  if (s > 0 && s == s_build_prev && s_num_strikes > 0) {
    ChimeStrike *last = &s_strikes[s_num_strikes - 1];
    last->on_ms = (uint16_t)PBL_MIN(last->on_ms + duration_ms, UINT16_MAX);
  } else if (s > 0 && s_num_strikes < CHIME_MAX_STRIKES) {
    s_strikes[s_num_strikes++] = (ChimeStrike){
        .start = s_build_ms * CHIME_RATE / 1000,
        .on_ms = (uint16_t)PBL_MIN(duration_ms, UINT16_MAX),
        .strength = s,
    };
  }
  s_build_prev = s;
  s_build_ms += duration_ms;
}

// ---- synthesis ----------------------------------------------------------------

static float prv_tau_s(const ChimeStrike *strike) {
  return PBL_CLAMP(strike->on_ms * 0.5f, 40.0f, 200.0f) / 1000.0f;
}

static void prv_partial_init(ChimePartial *p, float freq, float amp, float tau_s) {
  const float w = 2.0f * (float)M_PI * freq / CHIME_RATE;
  const float r = expf(-1.0f / (tau_s * CHIME_RATE));
  p->a1 = 2.0f * r * cosf(w);
  p->a2 = -r * r;
  p->y1 = amp * sinf(w);
  p->y2 = 0.0f;
}

static float prv_partial_next(ChimePartial *p) {
  const float out = p->y1;
  const float next = p->a1 * p->y1 + p->a2 * p->y2;
  p->y2 = p->y1;
  p->y1 = next;
  return out;
}

static void prv_strike(uint32_t index) {
  const ChimeStrike *strike = &s_strikes[index];
  const float tau = prv_tau_s(strike);
  const float freq =
      s_scale_hz[(strike->strength * (PBL_ARRAY_SIZE(s_scale_hz) - 1) + 50) / 100];
  const float amp = 0.4f + 0.6f * strike->strength / 100.0f;
  ChimeVoice *v = &s_voices[index % CHIME_VOICES];
  prv_partial_init(&v->fundamental, freq, amp, tau);
  prv_partial_init(&v->octave, 2.0f * freq, 0.25f * amp, 0.45f * tau);
  v->age = 0;
  // Six time constants is -52 dB.
  v->lifetime = (uint32_t)(6.0f * tau * CHIME_RATE);
  v->active = true;
}

static int16_t prv_next_sample(void) {
  while (s_next_strike < s_num_strikes && s_strikes[s_next_strike].start <= s_pos) {
    prv_strike(s_next_strike++);
  }
  float out = 0.0f;
  for (unsigned i = 0; i < CHIME_VOICES; i++) {
    ChimeVoice *v = &s_voices[i];
    if (!v->active) {
      continue;
    }
    float s = prv_partial_next(&v->fundamental) + prv_partial_next(&v->octave);
    if (v->age < CHIME_ATTACK_SAMPLES) {
      s *= (float)v->age / CHIME_ATTACK_SAMPLES;
    }
    if (++v->age >= v->lifetime) {
      v->active = false;
    }
    out += s;
  }
  if (s_pos + CHIME_FADE_SAMPLES >= s_end) {
    out *= (float)(s_end - s_pos) / CHIME_FADE_SAMPLES;
  }
  s_pos++;
  return (int16_t)PBL_CLAMP(out * 0.5f * INT16_MAX, (float)INT16_MIN, (float)INT16_MAX);
}

// ---- feeding the speaker --------------------------------------------------------

static void prv_feed_work(struct pbl_work *work);
static PBL_DELAYED_WORK_DEFINE(s_feed_work, prv_feed_work);

static void prv_finish_locked(bool stop_speaker) {
  pbl_delayed_work_cancel(&s_feed_work);
  if (stop_speaker) {
    speaker_service_stop_owned(CHIME_OWNER);
  } else {
    speaker_service_stream_close_owned(CHIME_OWNER);
  }
  s_playing = false;
}

static void prv_feed_locked(void) {
  bool progress = false;
  while (s_playing) {
    if (s_chunk_sent == s_chunk_bytes) {
      if (s_pos >= s_end) {
        prv_finish_locked(false);
        return;
      }
      uint32_t n = 0;
      while (n < CHIME_CHUNK_SAMPLES && s_pos < s_end) {
        s_chunk[n++] = prv_next_sample();
      }
      s_chunk_bytes = n * sizeof(int16_t);
      s_chunk_sent = 0;
    }
    const uint32_t written = speaker_service_stream_write_owned(
        CHIME_OWNER, (const uint8_t *)s_chunk + s_chunk_sent, s_chunk_bytes - s_chunk_sent);
    if (written == 0) {
      break;
    }
    s_chunk_sent += written;
    progress = true;
  }
  if (!s_playing) {
    return;
  }
  s_stalled_ms = progress ? 0 : s_stalled_ms + CHIME_FEED_MS;
  if (s_stalled_ms >= CHIME_STALL_MS) {
    prv_finish_locked(true);
  }
}

static void prv_feed_work(struct pbl_work *work) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (s_playing) {
    prv_feed_locked();
  }
  if (s_playing) {
    pbl_delayed_work_schedule_next(&s_feed_work, pbl_ms_to_ticks(CHIME_FEED_MS));
  }
  pbl_mutex_unlock(&s_lock);
}

static void prv_stop_locked(void) {
  if (s_playing) {
    prv_finish_locked(true);
  }
}

static void prv_start_locked(void) {
  if (s_num_strikes == 0) {
    return;
  }
  s_end = 0;
  for (uint32_t i = 0; i < s_num_strikes; i++) {
    const uint32_t ring = (uint32_t)(6.0f * prv_tau_s(&s_strikes[i]) * CHIME_RATE);
    s_end = PBL_MAX(s_end, s_strikes[i].start + ring);
  }
  if (!speaker_service_stream_open_owned(SpeakerPriorityNotification, CHIME_VOLUME,
                                         SpeakerPcmFormat_8kHz_16bit, CHIME_OWNER)) {
    return;
  }
  for (unsigned i = 0; i < CHIME_VOICES; i++) {
    s_voices[i].active = false;
  }
  s_next_strike = 0;
  s_pos = 0;
  s_chunk_bytes = 0;
  s_chunk_sent = 0;
  s_stalled_ms = 0;
  s_playing = true;
  prv_feed_locked();
  if (s_playing) {
    pbl_delayed_work_reschedule(&pbl_sys_workq_high, &s_feed_work, PBL_MSEC(CHIME_FEED_MS));
  }
}

// ---- API ------------------------------------------------------------------------

void vibe_chime_play_score(const VibeScore *score) {
  VibeScore *s = (VibeScore *)score;
  struct pbl_generic_attr *notes_attr =
      pbl_generic_attr_find(&s->attr_list, VibeAttributeId_Notes, s->attr_list_size);
  struct pbl_generic_attr *pattern_attr =
      pbl_generic_attr_find(&s->attr_list, VibeAttributeId_Pattern, s->attr_list_size);
  if (!notes_attr || !pattern_attr) {
    return;
  }
  const VibeNote *notes = (const VibeNote *)notes_attr->data;
  const VibeNoteIndex *pattern = (const VibeNoteIndex *)pattern_attr->data;
  const uint32_t pattern_length = pattern_attr->length / sizeof(VibeNoteIndex);

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  prv_stop_locked();
  prv_build_begin();
  for (uint32_t i = 0; i < pattern_length; i++) {
    const VibeNote *note = &notes[pattern[i]];
    prv_build_step(note->vibe_duration_ms, note->strength);
    prv_build_step(note->brake_duration_ms, 0);
  }
  prv_start_locked();
  pbl_mutex_unlock(&s_lock);
}

void vibe_chime_play_durations(const uint32_t *durations, uint32_t num_durations) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  prv_stop_locked();
  prv_build_begin();
  for (uint32_t i = 0; i < num_durations; i++) {
    prv_build_step(durations[i], (i % 2 == 0) ? 100 : 0);
  }
  prv_start_locked();
  pbl_mutex_unlock(&s_lock);
}

void vibe_chime_stop(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  prv_stop_locked();
  pbl_mutex_unlock(&s_lock);
}
