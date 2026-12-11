# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-FileCopyrightText: 2026 Te-Dua
# SPDX-License-Identifier: Apache-2.0

pbl_include_directories(.)

pbl_library()
pbl_library_sources(
  startup.c
  init.c
  idle.c
  console.c
)
