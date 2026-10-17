# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

set(excl)
if(CONFIG_RECOVERY_FW)
  list(APPEND excl
    app_custom_icon.c
    app_menu_data_source.c
  )
endif()
if(PBL_LINKER_SCRIPT)
  pbl_linker_sources(memory ram.ld)
  list(APPEND excl ram_native.c)
endif()
if(NOT CONFIG_RISCV32)
  list(APPEND excl
    arm_app_sideload.c
    arm_app_task.c
    arm_thumb_interp.c
    arm_thumb_isa.c
  )
endif()

pbl_library()
file(GLOB sources CONFIGURE_DEPENDS *.c)
pbl_filter_sources(sources EXCLUDE ${excl})

if(CONFIG_RISCV32)
  # The app the interpreter sideloads at startup. A prebuilt store slice in
  # apps/pbw/<name>/ takes precedence over the armhello fixture; point
  # ARM_SIDELOAD_APP at that directory name to use one.
  if(NOT ARM_SIDELOAD_APP)
    set(ARM_SIDELOAD_APP pebgobrrrr)
  endif()
  set(prebuilt ${PBL_BASE}/apps/pbw/${ARM_SIDELOAD_APP}/pebble-app.bin)
  if(EXISTS ${prebuilt})
    set(sideload_bin ${prebuilt})
    set(sideload_dep ${prebuilt})
  else()
    set(sideload_bin ${PROJECT_BINARY_DIR}/apps/stored/armhello/pebble-app.bin)
    set(sideload_dep stored_app_armhello_resource)
  endif()

  set(sideload_c ${CMAKE_CURRENT_BINARY_DIR}/arm_hello_bin.auto.c)
  add_custom_command(
    OUTPUT ${sideload_c}
    COMMAND ${PYTHON_EXECUTABLE} ${PBL_BASE}/tools/cmake/arm_sideload.py
            --input ${sideload_bin} --output ${sideload_c}
    DEPENDS ${sideload_dep} ${PBL_BASE}/tools/cmake/arm_sideload.py
    COMMENT "Embedding the ARM sideload app"
    VERBATIM
  )
  list(APPEND sources ${sideload_c})
endif()

pbl_library_sources(${sources})
