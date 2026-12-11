# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_library()
if(CONFIG_SERVICE_BOOT_SPLASH_RIPPLE)
  pbl_library_sources(ripple.c)
else()
  pbl_library_sources(service.c)
endif()
