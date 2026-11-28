# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

set(sources
  vibe_client.c
  vibe_intensity.c
  vibe_score.c
  vibe_score_info.c
)
if(CONFIG_SPEAKER AND CONFIG_VIBE_NONE)
  list(APPEND sources vibe_chime.c)
endif()
pbl_library()
pbl_library_sources(${sources})
