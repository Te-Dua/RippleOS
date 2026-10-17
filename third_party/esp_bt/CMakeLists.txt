# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

# Espressif's prebuilt BLE controller. See README.md for provenance, the ABI
# constants these are pinned to, and why only some ROM scripts are used.

if(CONFIG_SOC_ESP32C6)
  # No *link-layer* ROM scripts for this part: neither ESP-IDF nor esp-rom-sys
  # ships an esp32c6.rom.bt.ld or bt_funcs.ld, because the whole controller
  # lives in libble_app.a rather than being split with ROM as on the C3. So
  # there is no "take whole vs filter" decision to make, and no chip-revision
  # gate either -- the C3's exists to choose between eco3 and eco7 ROM scripts
  # that have no counterpart here.
  #
  # The PHY and coexist scripts are a different matter and do go in whole:
  # libphy.a calls into ROM for the analog front end (iq_corr_enable,
  # phy_bbpll_cal, fe_reg_init and friends), which exists only there.
  foreach(name esp32c6.rom.phy.ld esp32c6.rom.coexist.ld)
    set(script ${CMAKE_CURRENT_SOURCE_DIR}/ld/esp32c6/${name})
    if(NOT EXISTS ${script})
      message(FATAL_ERROR "esp_bt: missing ROM linker script ${name}")
    endif()
    pbl_link_options(-Wl,-T,${script})
  endforeach()

  foreach(name ble_app phy btbb coexist)
    pbl_library_import(${name} lib/esp32c6)
  endforeach()

  pbl_include_directories(include include/shim)
  return()
endif()

set(rev ${CONFIG_ESP32C3_REV_MIN_FULL})
if(NOT rev)
  set(rev 0)
endif()
if(rev LESS 3)
  message(FATAL_ERROR "esp_bt: chip revisions below v0.3 are not supported "
                      "(CONFIG_ESP32C3_REV_MIN_FULL=${rev})")
endif()
if(rev GREATER_EQUAL 101)
  message(FATAL_ERROR "esp_bt: chip revision v1.1+ needs the eco7 ROM scripts, "
                      "which are not vendored (CONFIG_ESP32C3_REV_MIN_FULL=${rev})")
endif()

# The BT-specific scripts go in whole. A linker-script assignment beats an
# archive definition, and that is deliberate here: ESP-IDF intends the ROM
# link-layer implementations to be used in preference to the archive's copies.
# Filtering these to "only what the archive references" inverts that split.
# Verified to collide with nothing PebbleOS defines.
set(rom_scripts esp32c3.rom.bt.ld esp32c3.rom.bt_funcs.ld)
if(rev GREATER_EQUAL 3)
  list(APPEND rom_scripts esp32c3.rom.eco3_bt_funcs.ld)
endif()
foreach(name ${rom_scripts})
  set(script ${CMAKE_CURRENT_SOURCE_DIR}/ld/esp32c3/${name})
  if(NOT EXISTS ${script})
    message(FATAL_ERROR "esp_bt: missing ROM linker script ${name}")
  endif()
  pbl_link_options(-Wl,-T,${script})
endforeach()

foreach(name btdm_app phy btbb)
  pbl_library_import(${name} lib/esp32c3)
endforeach()

# 'shim' stands in for the handful of ESP-IDF headers esp_bt.h pulls in.
pbl_include_directories(include include/shim)

if(NOT CONFIG_ESP_BT_RUST_CONTROLLER)
  pbl_library_named(esp_bt)
  pbl_library_sources(
    src/phy_glue.c
    src/abi_check.c
    src/esp32c3_bt_osi.c
    src/esp32c3_bt_ctrl.c
    src/esp32c3_bt_phy.c
    src/phy_init_data.c
    src/esp32c3_bt_console.c
  )
endif()
