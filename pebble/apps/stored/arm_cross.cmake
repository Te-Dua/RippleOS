# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0
#
# Building the stored apps when the firmware itself is RISC-V.
#
# These are Cortex-M3 binaries either way: on RISC-V the firmware runs them
# under the Thumb interpreter rather than natively, so they still need
# arm-none-eabi even though the project's compiler is riscv64-elf. CMake
# drives one compiler per project, so rather than add_executable() the rules
# below name the ARM toolchain explicitly.

# The SDK ships the ARM toolchain; PEBBLEOS_SDK_HINTS is where the rest of the
# build looks for it, and it is not necessarily on PATH.
find_program(PBL_APP_ARM_GCC arm-none-eabi-gcc HINTS ${PEBBLEOS_SDK_HINTS} REQUIRED)
find_program(PBL_APP_ARM_OBJCOPY arm-none-eabi-objcopy HINTS ${PEBBLEOS_SDK_HINTS} REQUIRED)

function(pbl_stored_app_arm name app_bin app_sources ldscript rwx_flags)
  set(elf ${app_bin}/pebble-app.elf)

  set(defines -DMAX_FONT_GLYPH_SIZE=${PBL_MAX_FONT_GLYPH_SIZE})
  foreach(d ${platform_defines})
    list(APPEND defines -D${d})
  endforeach()

  # sdk_flags carries the -include as a "SHELL:" entry for add_compile_options;
  # spell it out here instead.
  set(flags "")
  foreach(f ${sdk_flags})
    if(NOT f MATCHES "^SHELL:")
      list(APPEND flags ${f})
    endif()
  endforeach()
  list(APPEND flags -include ${PBL_AUTOCONF_H})

  add_custom_command(
    OUTPUT ${elf}
    COMMAND ${PBL_APP_ARM_GCC} ${flags} ${defines}
            -I${PBL_SDK_DIR}/include
            -I${CMAKE_CURRENT_SOURCE_DIR}/${name}
            -I${CMAKE_CURRENT_SOURCE_DIR}/${name}/src
            -I${app_bin} -I${app_bin}/src
            ${app_sources}
            -Wl,--gc-sections -Wl,--warn-common -fPIE -Os -Wl,--emit-relocs
            ${rwx_flags} -T${ldscript}
            ${PBL_SDK_DIR}/lib/libpebble.a
            -o ${elf}
    DEPENDS ${app_sources} ${ldscript} pbl_native_sdk
    COMMENT "Building the ${name} app for ARM"
    VERBATIM
  )
  add_custom_target(stored_app_${name} DEPENDS ${elf})
endfunction()
