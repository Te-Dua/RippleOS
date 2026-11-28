/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/drivers/vibe.h>

/**
 * @defgroup drivers_vibe_none None
 * @ingroup drivers_vibe
 * @brief Vibration motor of a board with no motor, which does nothing.
 * @{
 */

/** @cond INTERNAL_HIDDEN */
extern const struct pbl_vibe pbl_vibe_none;
/** @endcond */

/** @brief The vibration motor of a board that has none. */
#define NONE_VIBE (&pbl_vibe_none)

/** @} */
