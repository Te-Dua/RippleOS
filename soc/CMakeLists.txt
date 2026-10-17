# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

# The RISC-V port's SoCs, outside the chain below.
if(CONFIG_RISCV)
  add_subdirectory(riscv_common)
  if(CONFIG_SOC_ESP32C3)
    add_subdirectory(esp32c3)
  elseif(CONFIG_SOC_ESP32C6)
    add_subdirectory(esp32c6)
  elseif(CONFIG_SOC_RISCV)
    add_subdirectory(riscv)
  endif()
endif()

if(CONFIG_SOC_FAMILY_QEMU)
  add_subdirectory(qemu)
elseif(CONFIG_SOC_FAMILY_NRF)
  add_subdirectory(nrf)
elseif(CONFIG_SOC_FAMILY_SF32LB)
  add_subdirectory(sf32lb)
elseif(CONFIG_SOC_FAMILY_STM32)
  add_subdirectory(st)
elseif(CONFIG_SOC_FAMILY_NATIVE)
  add_subdirectory(native)
endif()
