# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_library_sources(
  arch.c
  cache.c
  context.S
  fpu.c
  interrupts.c
  irq.c
  mpu.c
  privilege.c
)

pbl_include_directories(include)
pbl_linker_include_directories(linker)
