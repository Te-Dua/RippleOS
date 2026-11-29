/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Full-duplex I2S master plus the two codecs behind it on the Waveshare
 * ESP32-C6 AMOLED board: an ES8311 (speaker DAC) and an ES7210 (microphone
 * ADC), both slaves on the shared I2C bus. The speaker and the microphone
 * driver sit on top of this and each claim a direction.
 *
 * Everything runs at 16 kHz, 16-bit, stereo on the wire. The data is exchanged
 * in blocks of AUDIO_I2S_BLOCK_FRAMES frames; the hooks run from a timer task,
 * not from an interrupt.
 */

#define AUDIO_I2S_SAMPLE_RATE   16000
#define AUDIO_I2S_BLOCK_FRAMES  160  //!< 10 ms

typedef enum {
  AudioI2SDirTx = 1 << 0,  //!< speaker
  AudioI2SDirRx = 1 << 1,  //!< microphone
} AudioI2SDir;

//! Called once per played block to fill AUDIO_I2S_BLOCK_FRAMES stereo frames.
typedef void (*AudioI2STxHook)(int16_t *stereo, void *context);
//! Called once per captured block with AUDIO_I2S_BLOCK_FRAMES stereo frames.
typedef void (*AudioI2SRxHook)(const int16_t *stereo, void *context);

//! Power up the codecs and start the clocks on first use. The hook is
//! installed before the stream starts. @return false if the codec did not answer.
bool audio_i2s_start(AudioI2SDir dir, void *hook, void *context);
void audio_i2s_stop(AudioI2SDir dir);

//! Speaker volume, 0..100.
void audio_i2s_set_volume(int volume);
//! Microphone gain in dB (0..37).
void audio_i2s_set_mic_gain(int db);

struct pbl_audio_dai_ops;

//! SPEAKER on the ES8311 and MIC on the ES7210, for PBL_AUDIO_DAI_INIT().
extern const struct pbl_audio_dai_ops pbl_audio_esp32c6_speaker_ops;
extern const struct pbl_audio_dai_ops pbl_audio_esp32c6_mic_ops;
