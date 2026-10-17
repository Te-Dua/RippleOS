# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_library()
pbl_library_sources(touch.c)
pbl_library_sources_ifdef(CONFIG_TOUCH_CST816 cst816/cst816.c)
pbl_library_sources_ifdef(CONFIG_TOUCH_FT6236 ft6236.c)
pbl_library_sources_ifdef(CONFIG_TOUCH_QEMU qemu.c)
pbl_library_sources_ifdef(CONFIG_TOUCH_SDL sdl/touch_sdl.c)
pbl_host_sources_ifdef(CONFIG_TOUCH_SDL sdl/touch_sdl_bottom.c)
pbl_library_sources_ifdef(CONFIG_TOUCH_SHELL shell.c)
# RISC-V port touch controllers
pbl_library_sources_ifdef(CONFIG_TOUCH_CST816_ESP32C3 cst816_esp32c3/cst816.c)
pbl_library_sources_ifdef(CONFIG_TOUCH_FT3168 ft3168/ft3168.c)
