/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#include "vibe_score.h"

/**
 * @defgroup services_vibes_vibe_chime Vibe chimes
 * @ingroup services_vibes
 * @brief Vibe patterns played on the speaker, for boards with no motor.
 *
 * Every step that would run the motor becomes a bell strike at the same time,
 * higher and louder the stronger the step, ringing longer the longer it is.
 * Only built when the board has a speaker and no vibe motor.
 * @{
 */

/**
 * @brief Play a vibe score as a chime, replacing any chime playing.
 *
 * @param score Score to play; only read during the call.
 */
void vibe_chime_play_score(const VibeScore *score);

/**
 * @brief Play a custom vibe pattern as a chime, replacing any chime playing.
 *
 * @param durations Alternating on and off durations in milliseconds, starting with on.
 * @param num_durations Number of entries in @p durations.
 */
void vibe_chime_play_durations(const uint32_t *durations, uint32_t num_durations);

/** @brief Stop the chime, if one is playing. */
void vibe_chime_stop(void);

/** @} */
