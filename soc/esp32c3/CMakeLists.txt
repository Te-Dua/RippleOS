# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

# esp32c3_intr.h is consumed by the radio glue in third_party.
pbl_include_directories(.)

pbl_library()
pbl_library_sources(
  startup.c
  init.c
  idle.c
  atomic.c
  stubs.c
  intr.c
  fault_report.c
  console.c
)

# Regions and sections this SoC adds to the ones fw/linker/memory.ld
# derives from the Kconfig memory symbols.
pbl_linker_sources(memory linker-memory.ld)
pbl_linker_sources(rom-start linker-rom-start.ld)
