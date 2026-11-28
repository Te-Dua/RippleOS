# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

# esp-radio's BLE controller, built as a Rust staticlib and linked in whole.
#
# This replaces the hand-written OSI shim in third_party/esp_bt: rather than
# reimplementing the semantics the prebuilt controller expects, we link the
# bare-metal implementation that already satisfies them, and give it PebbleOS's
# FreeRTOS and heap through esp-radio-rtos-driver.

set(crate_dir $ENV{ESP_RADIO_RS_CRATE})
if(NOT crate_dir OR NOT IS_DIRECTORY ${crate_dir})
  message(FATAL_ERROR "esp_radio_rs: set ESP_RADIO_RS_CRATE to the pebble_ble_rs crate")
endif()

# The chip, and with it the Rust target triple, follows the SoC: the C3 is
# rv32imc and the C6 rv32imac, and an archive built for the wrong one links
# but then traps on the first compressed-atomic instruction. The crate takes
# the chip as a feature rather than pinning it, so pass both here.
if(CONFIG_SOC_ESP32C3)
  set(rust_chip esp32c3)
  set(rust_target riscv32imc-unknown-none-elf)
elseif(CONFIG_SOC_ESP32C6)
  set(rust_chip esp32c6)
  set(rust_target riscv32imac-unknown-none-elf)
else()
  message(FATAL_ERROR "esp_radio_rs: no Rust target known for this SoC")
endif()

set(archive_dir ${crate_dir}/target/${rust_target}/release)
set(archive ${archive_dir}/libpebble_ble_rs.a)

# esp-hal ships its own _start and __assert_func; PebbleOS owns both, so hide
# the crate's copies rather than fight over them at link time.
add_custom_command(
  OUTPUT ${archive}
  COMMAND cargo build --release --target ${rust_target} --features ${rust_chip}
  COMMAND ${CMAKE_OBJCOPY} --localize-symbol=_start --localize-symbol=__assert_func ${archive}
  WORKING_DIRECTORY ${crate_dir}
  COMMENT "Building pebble_ble_rs (cargo)"
  VERBATIM
)
add_custom_target(pebble_ble_rs_build DEPENDS ${archive})

pbl_link_options(-Wl,-T,${CMAKE_CURRENT_SOURCE_DIR}/esp_radio_rs_${rust_chip}.ld)
pbl_library_import(pebble_ble_rs ${archive_dir})

pbl_include_directories(../esp_bt/include ../esp_bt/include/shim)

pbl_library_named(esp_radio_rs)
pbl_library_sources(glue.c freertos_compat.c timer_compat.c ../esp_bt/src/phy_glue.c)
