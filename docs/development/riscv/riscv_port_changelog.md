# PebbleOS RISC-V Port: Complete Changelog

This document records every change, hack, skip, guard, and workaround made to port
PebbleOS from ARM Cortex-M to RISC-V (rv32imac) running on QEMU `virt` machine.

---

## Current Status (as of July 2026)

**Working**: PebbleOS boots on RISC-V QEMU, the native launcher initializes and
enters the event loop, the render pipeline works (display_update called continuously),
and apps can be launched from the menu. The full boot chain works:
`_start` -> `main()` -> FreeRTOS scheduler -> `main_task()` -> `prv_main_task_init()`
-> `launcher_main_loop()` -> app task -> launcher app -> `app_event_loop()`.

**Not working / not ported**: Bluetooth (no hardware), accelerometer, backlight,
touch, task watchdog, coredump, manufacturing info. Display content has not been
visually verified (no VNC from CLI — only UART output confirms render calls).

**Key debugging pattern**: If the system hangs silently, check for **NULL mutex** from
a skipped service. Services skipped on RISC-V (BT, light, accel) leave their mutexes
as NULL. Any code path that calls `mutex_lock(NULL)` hangs FreeRTOS silently. This
was the root cause of all 3 critical bugs found during the port.

---

## Build & Run

```bash
# Toolchain (RISC-V GCC must be on PATH)
export PATH="<path-to-riscv-toolchain>/bin:$PATH"

# Configure (only needed once)
./pbl configure --board qemu_riscv

# Build
./pbl build

# Run on QEMU (timeout after 120s, no display window)
timeout 120 qemu-system-riscv32 \
  -M virt -bios none \
  -device ramfb \
  -kernel build/pebbleos.elf \
  -serial stdio \
  -display none

# Run with VNC display (connect VNC client to localhost:5900)
qemu-system-riscv32 \
  -M virt -bios none \
  -device ramfb \
  -kernel build/pebbleos.elf \
  -serial stdio \
  -display vnc=:0
```

---

## Table of Contents

1. [New Files (RISC-V Specific)](#1-new-files-risc-v-specific)
2. [Modified Kernel Files](#2-modified-kernel-files)
3. [Modified Driver / HAL Files](#3-modified-driver--hal-files)
4. [Modified Service Files](#4-modified-service-files)
5. [Modified App / UI Files](#5-modified-app--ui-files)
6. [Modified Build System Files](#6-modified-build-system-files)
7. [Third-Party Integrations](#7-third-party-integrations)
8. [Summary of Skipped / Stubbed Subsystems](#8-summary-of-skipped--stubbed-subsystems)
9. [Critical Bug Fixes](#9-critical-bug-fixes)
10. [ESP32-C3 Porting Notes](#10-esp32-c3-porting-notes)

---

## 1. New Files (RISC-V Specific)

### Startup & Board

| File | Purpose |
|------|---------|
| `src/fw/startup/startup_qemu_riscv.c` | RISC-V QEMU startup: `_start` at 0x80000000, sets up stack, copies `.data`, zeroes `.bss`, configures trap vector for FreeRTOS timer (CLINT `TIMER_CMP_INT`), jumps to `main()`. |
| `src/fw/board/boards/board_qemu_riscv.c` | Board config for QEMU `virt`: UART at 0x10000000 (16550), display 144x168 @ 1bpp, button/power/audio device definitions, IRQ handler stubs. |

### Drivers

| File | Purpose |
|------|---------|
| `src/fw/drivers/uart/qemu_riscv.c` | 16550 UART driver for QEMU. Read/write/status. No interrupts or DMA. |
| `src/fw/drivers/qemu/qemu_rtc_riscv.c` | RTC using CLINT `mtime` register (10 MHz). Base time hardcoded to July 2024. |
| `src/fw/drivers/qemu/qemu_display_riscv.c` | ramfb display driver. Uses fw_cfg DMA to configure a RAM framebuffer. Converts 1bpp monochrome to XRGB8888. Draws "P" boot splash with "RISC-V" label. |
| `src/fw/drivers/qemu/qemu_flash_riscv.c` | RAM-backed fake flash (32 MB). Translates flash addresses to RAM. Loads embedded `system_resources.pbpack` via linker symbols. Pre-formats PFS filesystem. |
| `src/fw/drivers/qemu/embed_resources_riscv.S` | Assembly `.incbin` to embed `system_resources.pbpack` as binary data linked into the ELF. |
| `src/fw/drivers/mpu/mpu_riscv.c` | MPU stub: all functions are no-ops. QEMU `virt` has no PMP/MPU. |

### MCU Abstraction Layer

| File | Purpose |
|------|---------|
| `lib/os/mcu/cache_riscv.c` | Cache stubs (no cache controller on QEMU `virt`). |
| `lib/os/mcu/interrupts_riscv.c` | Interrupt helpers: reads/clears/restores MIE bit in `mstatus` CSR. |
| `lib/os/mcu/fpu_riscv.c` | FPU stub (`fpu_init()` is no-op; rv32imac has no FPU). |
| `lib/os/mcu/privilege_riscv.c` | Privilege stubs: `mcu_state_is_privileged()` always returns true (M-mode only). |

### Build System

| File | Purpose |
|------|---------|
| `tools/waf/pebble_riscv_gcc.py` | RISC-V GCC toolchain config. Cross prefix `riscv64-unknown-elf-`, ISA `rv32imac_zicsr_zifencei`, ABI `ilp32`. |

---

## 2. Modified Kernel Files

### `src/fw/main.c` (~13 CONFIG_RISCV guards)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~130 | `#if defined(CONFIG_RISCV)` | Defines `rv_puts` macro for UART debug output during early boot. |
| ~143 | `#if !defined(CONFIG_RISCV)` | **Skips** ARM VTOR setup and NVIC priority grouping (RISC-V uses `mtvec` CSR). |
| ~165-170 | `#if defined(CONFIG_RISCV)` | Uses RISC-V UART for splash screen text. |
| ~298-301 | `#if !defined(CONFIG_RISCV)` | **Skips** `pebble_task_configure_idle_task()` (MPU region config for idle task; not needed). |
| ~312-315 | `#if !defined(CONFIG_RISCV)` | **Skips** boot splash screen display init (RISC-V draws its own in `display_init()`). |
| ~332-338 | `#if !defined(CONFIG_RISCV)` | **Skips** task watchdog init, coredump extra regions, system timers. |
| ~343-354 | `#if !defined(CONFIG_RISCV)` | **Skips** clock init, manufacturing info updates, debug init. |
| ~359-367 | `#if !defined(CONFIG_RISCV)` | **Skips** debug print, PRF updates, firmware storage invalidation. |

### `src/fw/kernel/pebble_tasks.c` (1 guard)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| 312-321 | `#if defined(CONFIG_RISCV)` | **Uses `xTaskCreate()` instead of `xTaskCreateRestricted()`**. RISC-V FreeRTOS port has no MPU support, so we use the standard task creation API. **Critical**: passes `task_params->pvParameters` (not NULL). |

**Bug fixed here**: The original RISC-V code passed `NULL` as the 4th argument to
`xTaskCreate` instead of `task_params->pvParameters`. This caused all app tasks
(Launcher, etc.) to receive `NULL` as their context/entry point parameter, making them
jump to address 0 and crash silently.

### `src/fw/kernel/event_loop.c` (3 guards)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~214-216 | `#if !defined(CONFIG_RISCV)` | **Skips** `light_button_pressed()` in button-down handler. `light_init()` is skipped on RISC-V, so `s_mutex` is NULL; calling `mutex_lock(NULL)` hangs FreeRTOS. |
| ~221-223 | `#if !defined(CONFIG_RISCV)` | **Skips** `light_button_released()` in button-up handler (same NULL mutex reason). |
| ~580-583 | `#if !defined(CONFIG_RISCV)` | **Skips** `light_button_pressed()` / `light_button_released()` during launcher init sequence. |

### `src/fw/kernel/ui/kernel_ui.c` (4 guards)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~22-36 | Mixed | UART debug traces during graphics/animation init. Skips `animation_private_state_init()` and `content_indicator_init_buffer()` on RISC-V. |

### `src/fw/kernel/fault_handling.c` (4 guards)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~155-166 | `#if defined(CONFIG_RISCV)` | RISC-V fault handler writes to UART (no ARM exception frame). |
| ~415, 440, 487 | `#if defined(CONFIG_RISCV)` | Simplified MemManage/BusFault/UsageFault handlers for RISC-V (use trap handler). |

### `src/fw/kernel/core_dump.c` (1 guard)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~510-512 | `#if defined(CONFIG_RISCV)` | Simplified `NMI_Handler` (no register-saving assembly on RISC-V). |

### `src/fw/hardfault_handler.c` (1 guard)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~170-174 | `#if defined(CONFIG_RISCV)` | Simplified `HardFault_Handler` for RISC-V. |

### `src/fw/vector_table.c` (4 guards)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~41-75 | `#elif defined(CONFIG_RISCV)` | No IRQ vector table or profiled IRQ table. Provides minimal trap handler entry. |

### `src/fw/syscall/syscall_internal.h` (1 guard)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~15-18 | `#if defined(CONFIG_RISCV)` | **Syscalls are direct function calls** (no SVC instruction). No privilege escalation. |

### `src/fw/syscall/syscall.c` (1 guard)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~27-32 | `#if defined(CONFIG_RISCV)` | `sys_test` doesn't read IPSR register (doesn't exist on RISC-V). |

### `src/fw/syscall/syscall_internal.c` (1 large block)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~6-553 | `#if defined(CONFIG_RISCV)` | Entire RISC-V syscall implementation: machine-mode only, TLS-based return address storage, no privilege transitions. |

### `src/fw/kernel/pbl_malloc.c` (no guards — unconditional change)

All ~20 instances of `register uintptr_t lr __asm("lr")` replaced with
`__builtin_return_address(0)`. This affects every `task_malloc`, `task_free`,
`app_malloc`, `kernel_malloc`, `__wrap_malloc`, etc. function.

**Why**: The ARM `__asm("lr")` named register variable syntax is not valid on
RISC-V (the link register is called `ra`, not `lr`).
`__builtin_return_address(0)` is portable and works on both architectures.
This is a **non-conditional change** — it works correctly on ARM too.

### `src/fw/system/passert.c` (no guards — unconditional change)

| Lines | Change |
|-------|--------|
| ~132 | `register uintptr_t lr __asm("lr")` replaced with `__builtin_return_address(0)` in `assert_failed()`. Same ARM register syntax issue as `pbl_malloc.c`. |

### `src/fw/freertos_application.c` (1 guard)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~68-73 | `#if defined(CONFIG_RISCV)` | `pvPortMalloc` failure handler writes to UART instead of using ARM-specific debugging. |

---

## 3. Modified Driver / HAL Files

### `src/fw/drivers/flash/flash_api.c` (6 guards)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~108-125 | `#if defined(CONFIG_RISCV)` | **No mutex locking** for flash reads (RAM-backed flash is instant, no contention). |
| ~137-183 | `#if !defined(CONFIG_RISCV)` | **Skips** mutex lock/unlock around flash writes. |
| ~370-402 | `#if defined(CONFIG_RISCV)` | **Synchronous** sector/subsector erase (RAM flash doesn't need async). |

### `src/fw/resource/resource_impl.def` (1 guard)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~4-8 | `#if defined(CONFIG_RISCV)` | RISC-V resource pipeline: only `g_builtin_impl` (compiled-in) + `g_system_bank_impl` (flash bank). PFS-based `g_app_file_impl` and `g_file_impl` are excluded because PFS has limited functionality on RISC-V. |

### `src/fw/resource/resource.c` (1 guard)

UART debug during resource initialization.

### `src/fw/resource/resource_storage.c` (4 guards)

UART debug during resource storage scanning. Also skips `resource_unwatch()` on
RISC-V since `g_file_impl` is not included in `resource_impl.def`.

### `src/fw/resource/resource_storage_flash.c` (5 guards)

UART debug while scanning for system resources and resource banks.

### `third_party/cmsis_core/cmsis_core.h` (1 guard)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~6-8 | `#if defined(CONFIG_RISCV)` | Includes `riscv_compat.h` instead of ARM CMSIS headers. Provides stub definitions for `SCB`, `NVIC`, `__DSB()`, etc. |

### `third_party/cmsis_core/wscript_build`

Builds `riscv_compat.c` as a separate object library (`cmsis_core_riscv`) on RISC-V,
instead of including the ARM CMSIS Core headers.

---

## 4. Modified Service Files

### `src/fw/services/services_common/service.c` (4 guards)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~36-39 | `#if !defined(CONFIG_RISCV)` | **Skips** `accel_manager_init()` (no accelerometer on QEMU). |
| ~44-45 | `#if !defined(CONFIG_RISCV)` | **Skips** `light_init()` (no backlight; its mutex is never created, which would cause NULL mutex hangs downstream). |
| ~54-55 | `#if !defined(CONFIG_RISCV)` | **Skips** `bt_persistent_storage_init()` (no Bluetooth; its mutex is never created). |
| ~68 | `#if !defined(CONFIG_RISCV)` | **Skips** `bt_ctl_init()` in runlevel settings. |

### `src/fw/services/bluetooth/bluetooth_persistent_storage_normal.c` (1 guard)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| 1416-1428 | NULL check | **NULL mutex guard** in `bt_persistent_storage_get_cached_system_capabilities()`. If `s_db_mutex` is NULL (because `bt_persistent_storage_init()` was never called), returns empty capabilities instead of hanging on `mutex_lock(NULL)`. |

**This was the final fix that unblocked the launcher**. The call chain was:
```
launcher_menu_layer_init()
  -> menu_layer_set_callbacks()
    -> menu_layer_reload_data()
      -> menu_layer_update_caches()
        -> get_num_rows callback
          -> app_menu_data_source_get_count()
            -> prv_load_list_if_needed()
              -> app_install_enumerate_entries()
                -> app_install_get_entry_for_install_id(APP_ID_WEATHER)
                  -> weather_app_get_info()
                    -> weather_service_supported_by_phone()
                      -> bt_persistent_storage_get_cached_system_capabilities()
                        -> prv_lock()
                          -> mutex_lock(NULL)  // HANG!
```

### `src/fw/shell/normal/shell_event_loop.c` (1 guard)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~79-80 | `#if !defined(CONFIG_RISCV)` | **Skips** `bt_persistent_storage_set_unfaithful(true)` on first boot (BT storage not initialized). |

### `src/fw/shell/normal/prefs.c` (3 guards)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~1011-1033 | `#if !defined(CONFIG_RISCV)` | **Skips** ambient light threshold, accelerometer sensitivity, and touch sensor configuration. |

### `src/fw/services/debounced_connection_service/service.c` (1 guard)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~75-81 | `#if defined(CONFIG_RISCV)` | **Skips** PebbleKit connection check at startup (no apps communicating). |

### `src/fw/services/blob_db/timeline_item_storage.c` (3 guards)

UART debug during timeline item storage initialization.

### `src/fw/comm/bt_lock.c` (1 guard)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~33-39 | `#if defined(CONFIG_RISCV)` | Reads return address via `__builtin_return_address(0)` instead of ARM LR register. |

### `src/fw/services/services_normal/service.c` (no guards — `__attribute__((unused))`)

Two static functions marked `__attribute__((unused))` to suppress warnings:
- `prv_time_set_event_handler()` — may be unreferenced depending on RTC state
- `prv_is_time_valid_for_activity_init()` — same reason

---

## 5. Modified App / UI Files

### `src/fw/applib/platform.h` (2 guards)

| Lines | Guard | What It Does |
|-------|-------|-------------|
| ~26-27 | `#elif defined(CONFIG_PLATFORM_RISCV_QEMU)` | Maps RISC-V QEMU to `PlatformTypeFlint` (144x168 B&W rect, closest existing platform). |
| ~46-47 | `#elif defined(PBL_PLATFORM_RISCV_QEMU)` | Same mapping in the `PBL_PLATFORM_*` branch. |

No other permanent `CONFIG_RISCV` changes remain in app or UI files. All debug traces were
added temporarily during debugging and then removed.

---

## 6. Modified Build System Files

### Kconfig / Board Config

| File | Change |
|------|--------|
| `Kconfig` | Adds `PLATFORM_RISCV_QEMU` choice and maps all `APP_RAM_*` sizes to Aplite/Flint defaults. |
| `soc/Kconfig` | Adds `SOC_RISCV` SoC choice, `CONFIG_RISCV` derived boolean, `RISCV32` CPU core choice. |
| `soc/wscript_build` | Routes RISC-V SoC to `soc/riscv/` subdirectory. |
| `wscript` | RISC-V platform name, flash origin at 0x80000000, RAM at 0x80800000 (48MB), RISC-V GCC toolchain loader. |

### Board Headers (adding `CONFIG_BOARD_QEMU_RISCV`)

These files add `CONFIG_BOARD_QEMU_RISCV` to existing board/platform selection lists:

| File | What's Added |
|------|-------------|
| `src/fw/board/board_definitions.h` | Includes `board_qemu_flint.h` for RISC-V (reuses Flint board config). |
| `src/fw/board/display.h` | Includes `display_qemu_flint.h` for RISC-V. |
| `src/fw/board/splash.h` | Includes `splash_obelix.xbm` for RISC-V. |
| `src/fw/board/wscript_build` | Adds build target for `board_qemu_riscv.c`. |
| `src/fw/drivers/otp.h` | Adds RISC-V to OTP register enum board list. |
| `src/fw/debug/flash_logging.c` | Adds RISC-V to subsector flash erase board lists. |
| `src/fw/services/battery/voltage/battery_curve.c` | Adds RISC-V to battery voltage curve board list. |

### Driver wscript_build Files (selecting RISC-V driver sources)

| File | Change |
|------|--------|
| `src/fw/drivers/display/wscript_build` | Uses `qemu_display_riscv.c` instead of ARM QEMU display. |
| `src/fw/drivers/flash/wscript_build` | Uses `qemu_flash_riscv.c` + `embed_resources_riscv.S`. |
| `src/fw/drivers/rtc/wscript_build` | Uses `qemu_rtc_riscv.c`. |
| `src/fw/drivers/uart/wscript_build` | Uses `qemu_riscv.c` UART driver. |
| `src/fw/drivers/wscript_build` | Uses `mpu_riscv.c` instead of ARM MPU drivers. |
| `src/fw/startup/wscript_build` | Uses `startup_qemu_riscv.c`. |
| `lib/os/wscript_build` | Excludes `*_arm.c` files, includes `*_riscv.c` files. |

### Toolchain / SDK

| File | Change |
|------|--------|
| `tools/waf/objcopy.py` | Uses `riscv64-unknown-elf-objcopy` when `CONFIG_RISCV32` is set. |
| `tools/pebble_sdk_platform.py` | Adds `riscv_qemu_platform` with 144x168 B&W rect display, build dir, and tags. |

---

## 7. Third-Party Integrations

| File/Directory | Purpose |
|----------------|---------|
| `third_party/hal_nordic/nrfx/mdk/nrf_common_riscv.ld` | RISC-V linker script. |
| `third_party/cmsis_core/riscv_compat.c` / `.h` | CMSIS compatibility shim for RISC-V (replaces ARM CMSIS intrinsics). |
| `third_party/memfault/.../memfault_fault_handling_riscv.c` | Memfault crash reporting for RISC-V. |
| FreeRTOS RISC-V port | Standard FreeRTOS port for RISC-V (`portmacro.h`, `port.c`, `portASM.S`). Uses CLINT timer for tick. |

### `third_party/freertos/FreeRTOSConfig.h` (5 changes)

| Lines | Change |
|-------|--------|
| ~76-80 | Defines `configTICK_CLOCK_HZ` (10 MHz) for RISC-V QEMU virt CLINT timer. |
| ~88 | `configMAX_PRIORITIES` changed from `(unsigned portBASE_TYPE)5` to `(5)` — the cast uses an ARM-specific type alias. |
| ~177 | `configCHECK_CALL_SAFETY` disabled on RISC-V — safety checks use ARM NVIC/BASEPRI intrinsics. |
| ~196-201 | `configASSERT` on RISC-V writes to UART and halts (PBL_ASSERT may not be available during early boot). |
| ~229-235 | Defines `traceISR_EXIT_TO_SCHEDULER` and `traceISR_EXIT` macros required by the RISC-V FreeRTOS port. |

---

## 8. Summary of Skipped / Stubbed Subsystems

These subsystems are **completely skipped or stubbed** on RISC-V QEMU:

| Subsystem | Why Skipped | Impact |
|-----------|------------|--------|
| **Bluetooth** (bt_ctl, bt_persistent_storage, BLE stack) | No BT hardware on QEMU `virt`. | No phone connectivity, no PebbleKit, no weather data from phone. Weather app hidden in launcher. |
| **Backlight / Light** (light_init, light_button_*) | No backlight hardware. Mutex never created. | Button presses don't toggle backlight. Guards prevent NULL mutex hang. |
| **Accelerometer** (accel_manager) | No accelerometer on QEMU. | No step counting, no tilt-to-wake, no activity tracking. |
| **Touch Sensor** | No touch hardware. | N/A for Pebble form factor. |
| **MPU / Memory Protection** | QEMU `virt` has no PMP. | All tasks run in M-mode with full memory access. No app isolation. |
| **Task Watchdog** | Simplified for QEMU. | No automatic reboot on task hang. |
| **Boot Splash (ARM)** | RISC-V draws its own via ramfb. | Custom "P" logo with "RISC-V" label. |
| **Coredump** | Simplified handler. | No full crash dump on fault. |
| **Manufacturing Info** | Not applicable for QEMU. | N/A. |
| **System Timers (ARM SysTick)** | RISC-V uses CLINT mtime. | FreeRTOS tick source is CLINT timer compare. |

---

## 9. Critical Bug Fixes

### Bug 1: NULL `pvParameters` in `xTaskCreate` (pebble_tasks.c)

**Symptom**: Launcher app task starts but immediately crashes (jumps to address 0).

**Root cause**: The RISC-V `xTaskCreate` call passed `NULL` as the 4th parameter
instead of `task_params->pvParameters`. This meant every app task received NULL as its
startup context, which the app manager uses to pass the app's entry point.

**Fix**: Changed `NULL` to `task_params->pvParameters`.

### Bug 2: `light_button_pressed()` NULL mutex hang (event_loop.c)

**Symptom**: System hangs during launcher main loop init or on button events.

**Root cause**: `light_init()` is skipped on RISC-V (no backlight hardware), so the
light subsystem's mutex `s_mutex` is never created (remains NULL). Calling
`mutex_lock(NULL)` on FreeRTOS hangs silently.

**Fix**: Guarded all `light_button_pressed()` / `light_button_released()` calls with
`#if !defined(CONFIG_RISCV)`.

### Bug 3: BT persistent storage NULL mutex hang (bluetooth_persistent_storage_normal.c)

**Symptom**: Launcher hangs during menu layer initialization while enumerating apps.

**Root cause**: `bt_persistent_storage_init()` is skipped on RISC-V, so `s_db_mutex`
is NULL. The Weather app's `weather_app_get_info()` calls
`weather_service_supported_by_phone()` which queries BT capabilities via
`bt_persistent_storage_get_cached_system_capabilities()`, which calls
`mutex_lock(s_db_mutex)` = `mutex_lock(NULL)` = hang.

**Fix**: Added NULL mutex check at the top of
`bt_persistent_storage_get_cached_system_capabilities()`. If `s_db_mutex` is NULL,
returns empty capabilities (no features supported).

---

## 10. ESP32-C3 Porting Notes

The ESP32-C3 is a single-core RISC-V (rv32imc) chip with WiFi/BLE. Many of the RISC-V
abstractions built for QEMU can be reused, but significant additional work is needed.

### What Can Be Reused As-Is

- **Syscall layer** (`syscall_internal.c` RISC-V block) - M-mode only, direct calls
- **MCU privilege stubs** (`privilege_riscv.c`) - ESP32-C3 also runs single-privilege
- **CMSIS compat shim** (`riscv_compat.c/h`) - Same ARM-to-RISC-V intrinsic mappings
- **Memfault RISC-V fault handler** - Same trap frame structure
- **Build toolchain config** - Similar, but change ISA to `rv32imc` (no atomics)
- **FreeRTOS RISC-V port** - ESP-IDF ships its own; use that instead

### What Must Change

#### Hardware Drivers (All New)

| Driver | QEMU Current | ESP32-C3 Needed |
|--------|-------------|-----------------|
| **UART** | 16550 at 0x10000000 | ESP32-C3 UART peripheral (UART0/1) |
| **Display** | ramfb via fw_cfg DMA | SPI-connected display (SSD1306, Sharp Memory LCD, etc.) |
| **Flash** | RAM-backed fake | ESP32-C3 internal flash via SPI (XIP + OTA partitions) |
| **RTC** | CLINT mtime | ESP32-C3 RTC (survives deep sleep) |
| **Buttons** | None implemented | GPIO inputs with interrupt + debounce |
| **Vibration** | None | GPIO/PWM output |
| **Battery** | None | ADC reading |
| **BLE** | Skipped entirely | ESP32-C3 BLE 5.0 (NimBLE stack from ESP-IDF) |

#### Startup (`startup_qemu_riscv.c` -> `startup_esp32c3.c`)

- Replace QEMU memory map with ESP32-C3 memory map
- ESP32-C3 boots from ROM bootloader -> 2nd stage bootloader -> app
- Flash layout: bootloader + partition table + OTA slots + NVS + filesystem
- Different `.data` / `.bss` regions (IRAM, DRAM, flash-mapped)
- Cache configuration for XIP (execute-in-place from flash)
- Interrupt controller: ESP32-C3 uses CLIC (not CLINT)

#### Board Config (`board_qemu_riscv.c` -> `board_esp32c3.c`)

- Real peripheral addresses from ESP32-C3 TRM
- GPIO pin assignments for display, buttons, vibration, battery ADC
- SPI bus config for display and external flash (if any)
- I2C bus config for sensors (if any)
- Power management (light sleep, deep sleep, modem sleep)

#### Memory & MPU (`mpu_riscv.c`)

- ESP32-C3 has PMP (Physical Memory Protection) - 16 entries
- Can implement real app isolation unlike QEMU stubs
- Need to configure: IRAM (code), DRAM (data), flash (XIP), peripherals
- PMP regions for app task vs kernel task separation

#### Flash Driver (`qemu_flash_riscv.c` -> `esp32c3_flash.c`)

- Use ESP-IDF `esp_flash` API or direct SPI flash access
- Implement wear leveling (ESP-IDF provides this)
- Map PFS filesystem onto a flash partition
- Handle flash encryption if enabled
- Sector size: 4KB (vs simulated in QEMU)

#### Display Driver (`qemu_display_riscv.c` -> `esp32c3_display_spi.c`)

- SPI master driver for display controller (e.g., SSD1306 128x64, Sharp MIP, ST7789)
- DMA transfers for framebuffer updates
- Display controller initialization sequence
- Proper 1bpp or 8bpp format matching the actual display
- Consider partial updates for power savings

#### Interrupt Handling

- ESP32-C3 uses CLIC (Core-Local Interrupt Controller), not CLINT
- Different CSR addresses and interrupt routing
- Each peripheral has its own interrupt line
- Need to map PebbleOS interrupt abstractions to CLIC

#### FreeRTOS Port

- **Use ESP-IDF's FreeRTOS port** (not the generic RISC-V port)
- ESP-IDF FreeRTOS has ESP32-C3-specific tick timer, interrupt handling
- Heap: use ESP-IDF heap or PebbleOS kernel heap (choose one)
- Stack: ESP32-C3 has ~400KB SRAM total, plan stack sizes carefully

#### Bluetooth

- ESP32-C3 has BLE 5.0 hardware
- Use NimBLE stack from ESP-IDF
- Bridge to PebbleOS BT abstraction layer
- Implement `bt_persistent_storage_init()` properly (no more skipping)
- Implement PebbleKit BLE protocol for phone connectivity
- This is the **largest single piece of work**

#### Power Management

- ESP32-C3 supports: active, modem sleep, light sleep, deep sleep
- Map PebbleOS power states to ESP32-C3 sleep modes
- RTC memory for persisting state across deep sleep
- Wake sources: GPIO (buttons), timer, BLE

#### WiFi (New for PebbleOS)

- ESP32-C3 has WiFi - PebbleOS has no WiFi abstraction
- Could be used for: OTA updates, NTP time sync, direct API calls
- Would require new service layer in PebbleOS

### ISA Differences: rv32imac (QEMU) vs rv32imc (ESP32-C3)

- ESP32-C3 **lacks the A (atomics) extension**
- FreeRTOS critical sections use `csrrc`/`csrs` on MIE bit (works on both)
- Any code using `lr.w`/`sc.w` atomics would need to use interrupt-disable fallback
- Check all `__atomic_*` builtins and mutex implementations

### Memory Budget

ESP32-C3 has ~400KB SRAM. PebbleOS ARM targets have ~256KB. Budget estimate:

| Region | Size |
|--------|------|
| Kernel code (in flash, XIP) | ~1.5 MB |
| Kernel heap | ~80 KB |
| App code + data | ~64 KB |
| Worker code + data | ~16 KB |
| FreeRTOS stacks (all tasks) | ~32 KB |
| Display framebuffer | ~4-20 KB (depends on display) |
| Flash filesystem (PFS) | 1-2 MB flash partition |
| System resources | ~768 KB flash partition |
| **Total SRAM** | **~200 KB** (fits in 400KB) |

### Recommended Porting Order

1. **Startup + UART** - Get serial output working
2. **FreeRTOS + kernel heap** - Boot to main task
3. **Flash driver + PFS** - Read resources from flash
4. **Display driver** - Show boot screen
5. **Compositor + UI** - Render launcher
6. **Buttons (GPIO)** - Navigate menus
7. **RTC + battery ADC** - Time and power
8. **BLE stack** - Phone connectivity (biggest effort)
9. **Power management** - Battery life optimization
10. **Vibration, sensors** - Polish
