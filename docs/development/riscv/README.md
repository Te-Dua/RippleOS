# PebbleOS RISC-V Port

PebbleOS is the open-source operating system that powered Pebble smartwatches. It was
originally designed for ARM Cortex-M microcontrollers (STM32F4, STM32F7, nRF52840). This
project ports it to **RISC-V (rv32imac)** running on **QEMU's `virt` machine**, as the
first step toward running PebbleOS on real RISC-V hardware (ESP32-C3, etc.).

The port is functional: PebbleOS boots, the FreeRTOS scheduler runs, the native launcher
app loads and enters its event loop, and the render pipeline continuously calls
`display_update()`. Hardware subsystems that don't exist on QEMU (Bluetooth, accelerometer,
backlight) are skipped with compile-time guards.

The port now also runs on real hardware. To build and flash an ESP32-C3 board,
see [esp32c3_flashing.md](esp32c3_flashing.md).

For Bluetooth LE on that board — how the controller is driven, how to build it
and how to tell whether it is really transmitting — see
[esp32c3_bluetooth.md](esp32c3_bluetooth.md).

Third-party apps are interpreted on that board, and most of the ones that fail
do so because they were built for a platform with more RAM than it hands them.
How an app's heap is arrived at, how to tell the failure shapes apart from the
console, and where the remaining RAM is, are in
[esp32c3_app_memory.md](esp32c3_app_memory.md).

---

## Prerequisites (macOS)

### 1. Install Homebrew (if not already installed)

```bash
/bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)"
```

### 2. Install QEMU

```bash
brew install qemu
```

Verify RISC-V support:

```bash
qemu-system-riscv32 --version
```

### 3. Install RISC-V GCC Toolchain

Option A — Homebrew (recommended):

```bash
brew tap riscv-software-src/riscv
brew install riscv-gnu-toolchain
```

Option B — Prebuilt binaries from xPack or SiFive:

```bash
# Download from https://github.com/xpack-dev-tools/riscv-none-elf-gcc-xpack/releases
# Extract and add the bin/ directory to your PATH
```

Verify the toolchain:

```bash
riscv64-unknown-elf-gcc --version
```

The toolchain must provide `riscv64-unknown-elf-gcc` (it targets both rv32 and rv64
depending on flags). If your toolchain uses a different prefix (e.g., `riscv-none-elf-`),
update `tools/waf/pebble_riscv_gcc.py` to match.

### 4. Install Python Dependencies

PebbleOS uses a `waf`-based build system that requires Python 3:

```bash
pip3 install -r requirements.txt   # from PebbleOS root
```

### 5. Install ARM Toolchain (for reference builds)

If you also want to build the ARM firmware for comparison:

```bash
brew install gcc-arm-embedded
```

---

## Build & Run

### Configure

```bash
./pbl configure --board qemu_riscv
```

### Build

```bash
# Ensure the RISC-V toolchain is on your PATH
export PATH="/path/to/riscv-toolchain/bin:$PATH"

./pbl build
```

The output ELF is at `build/pebbleos.elf`.

### Run on QEMU

Headless (UART output only):

```bash
qemu-system-riscv32 \
  -M virt -bios none \
  -device ramfb \
  -kernel build/pebbleos.elf \
  -serial stdio \
  -display none
```

With VNC display (connect a VNC client to `localhost:5900`):

```bash
qemu-system-riscv32 \
  -M virt -bios none \
  -device ramfb \
  -kernel build/pebbleos.elf \
  -serial stdio \
  -display vnc=:0
```

With GTK window (requires display):

```bash
qemu-system-riscv32 \
  -M virt -bios none \
  -device ramfb \
  -kernel build/pebbleos.elf \
  -serial stdio
```

You should see UART boot output ending with the launcher entering its event loop.

### Run with Timeout (CI / scripted testing)

```bash
timeout 120 qemu-system-riscv32 \
  -M virt -bios none \
  -device ramfb \
  -kernel build/pebbleos.elf \
  -serial stdio \
  -display none
```

---

## What Works

- Full boot chain: `_start` -> `main()` -> FreeRTOS scheduler -> `main_task()` ->
  `prv_main_task_init()` -> `launcher_main_loop()` -> app task -> launcher app ->
  `app_event_loop()`
- FreeRTOS task scheduling with CLINT mtime-based tick (10 MHz)
- Kernel heap allocation (`kernel_malloc` / `kernel_free`)
- System resource loading (fonts, icons) from embedded `system_resources.pbpack`
- RAM-backed flash driver with pre-formatted PFS filesystem
- Display render pipeline (compositor -> `display_update()` -> ramfb)
- Service initialization (20+ services boot successfully)
- App process management (launch, exit, task creation)
- Syscalls as direct function calls (no SVC; M-mode only)
- UART debug output throughout boot

## What Doesn't Work (Yet)

- **Bluetooth** — No BT hardware on QEMU `virt`. All BT services are skipped.
- **Accelerometer / Gyroscope** — No motion hardware. Activity tracking disabled.
- **Backlight** — No backlight hardware. Light service skipped.
- **Touch sensor** — Not applicable.
- **MPU / Memory protection** — QEMU `virt` has no PMP. All tasks run in M-mode.
- **Task watchdog** — Simplified for QEMU (no automatic reboot on hang).
- **Coredump** — No full crash dump on fault; simplified handler writes to UART.
- **Display verification** — Display content has not been visually confirmed (only
  UART output confirms render calls are happening). Needs VNC client testing.

---

## Architecture Overview

PebbleOS is a FreeRTOS-based RTOS with an event-driven architecture. The RISC-V port
preserves the same task model, event system, and rendering pipeline as ARM. Key
differences:

| Aspect | ARM (Original) | RISC-V (Port) |
|--------|---------------|---------------|
| **ISA** | Cortex-M (Thumb-2) | rv32imac |
| **Privilege** | SVC + MPU (user/kernel separation) | M-mode only (no separation) |
| **Syscalls** | SVC instruction + handler table | Direct function calls |
| **Interrupts** | NVIC + SysTick | mtvec CSR + CLINT mtime |
| **Flash** | SPI NOR flash | RAM-backed (memcpy/memset) |
| **Display** | SPI to LCD controller | ramfb via QEMU fw_cfg DMA |
| **Bluetooth** | nRF52 BLE stack | Skipped entirely |
| **Platform type** | Various (Aplite, Basalt, etc.) | Reuses Flint (144x168 B&W) |
| **Task creation** | `xTaskCreateRestricted()` (MPU) | `xTaskCreate()` (no MPU) |
| **Return address** | `__asm("lr")` named register | `__builtin_return_address(0)` |

See [pebbleos_architecture.md](pebbleos_architecture.md) for the full OS architecture
(boot sequence, task model, event system, rendering pipeline, memory layout).

---

## Hacks and Workarounds

These are known shortcuts taken to get the port running. They work but should be
revisited for a production RISC-V target.

### 1. No Privilege Separation

QEMU `virt` runs in M-mode only. Syscalls are direct function calls instead of SVC traps.
The MPU driver (`mpu_riscv.c`) is all no-ops. This means apps have full memory access and
can corrupt kernel state.

**Fix for real hardware**: Implement PMP (Physical Memory Protection) on chips that
support it (e.g., ESP32-C3 has 16 PMP entries). Restore the SVC-based syscall path using
RISC-V `ecall` instruction.

### 2. RAM-Backed Flash

The flash driver (`qemu_flash_riscv.c`) uses a 32 MB RAM array instead of real flash.
System resources are embedded into the ELF via `embed_resources_riscv.S` and copied into
this RAM at startup. Flash erase is `memset(0xFF)`, read/write is `memcpy`. No mutex or
erase-pause logic since everything is instant.

**Fix for real hardware**: Write a real SPI flash driver. Add wear leveling. Handle
actual erase times and flash write constraints.

### 3. Hardcoded RTC Base Time

The RTC driver (`qemu_rtc_riscv.c`) uses CLINT `mtime` (10 MHz counter) with a hardcoded
base time of July 2024. There is no battery-backed RTC.

**Fix for real hardware**: Use a real RTC peripheral. Sync time from phone via BT.

### 4. NULL Mutex Guards for Skipped Services

When a service is skipped (BT, light, accel), its mutex is never created. Any code path
that calls `mutex_lock(NULL)` hangs FreeRTOS silently. Instead of making `mutex_lock`
NULL-safe globally (risky), we added targeted `#if !defined(CONFIG_RISCV)` guards at each
call site and one NULL check in `bt_persistent_storage_get_cached_system_capabilities()`.

**Fix for real hardware**: Initialize the services properly when hardware is available.
On QEMU, consider adding a defensive NULL check in `mutex_lock()` itself, but only for
debug builds.

### 5. Flint Platform Reuse

RISC-V QEMU reuses `PlatformTypeFlint` (144x168 B&W rectangular display) because it's
the closest existing platform definition. This is fine for QEMU but a real device would
need its own platform type with correct display dimensions, color depth, and capability
flags.

### 6. Animation / Content Indicators Skipped

`animation_private_state_init()` and `content_indicator_init_buffer()` are skipped in
`kernel_ui_init()` because the timer infrastructure they depend on isn't fully wired up.
The UI still renders but without animations or scroll indicators.

### 7. Boot Splash is Custom

The ARM boot splash screen path is skipped. Instead, the RISC-V display driver draws a
simple "P" logo with "RISC-V" text directly to ramfb during `display_init()`.

### 8. `__builtin_return_address(0)` Everywhere

All ~20 instances of ARM's `register uintptr_t lr __asm("lr")` were replaced with the
portable `__builtin_return_address(0)`. This is an unconditional change (no `#ifdef`) that
works on both ARM and RISC-V. Not a hack per se, but worth noting since it touches every
malloc/free wrapper and `passert.c`.

### 9. Fault Handlers are Simplified

ARM fault handlers (HardFault, MemManage, BusFault, UsageFault) use inline assembly to
read MSP/PSP and the stacked exception frame. RISC-V versions call the C handler directly
with NULL for the stacked args pointer. Crash diagnostics are limited to UART output.

### 10. Resource Unwatching Disabled

`resource_unwatch()` is disabled on RISC-V because `g_file_impl` (PFS-based file
resources) is not included in `resource_impl.def`. Apps that rely on resource change
notifications won't work.

---

## TODOs

### High Priority

- [ ] **Visually verify display output** — Connect a VNC client to QEMU and confirm
  the launcher UI is actually rendering correctly (not just that `display_update` is
  called)
- [ ] **Button input** — QEMU keyboard/serial input is not wired to PebbleOS button
  events. Without buttons, the launcher menu can't be navigated.
- [ ] **Fix animation timer infrastructure** — Un-skip `animation_private_state_init()`
  so the UI has proper animations and transitions

### Medium Priority

- [ ] **PFS filesystem on RISC-V** — Currently only builtin and flash-bank resources
  work. Re-enable `g_file_impl` and `g_app_file_impl` in `resource_impl.def` for full
  app resource support
- [ ] **Implement `ecall`-based syscalls** — Replace direct function call syscalls with
  proper `ecall` trap handling for privilege separation
- [ ] **PMP memory protection** — Implement real memory protection using RISC-V PMP
  (needed for app isolation)
- [ ] **Comprehensive testing** — Port and run the existing test suite against the
  RISC-V build

### Low Priority / Future

- [ ] **ESP32-C3 port** — The ultimate goal. See the
  [ESP32-C3 Porting Notes](riscv_port_changelog.md#10-esp32-c3-porting-notes) in the
  changelog for a detailed breakdown of what can be reused and what needs new drivers
- [ ] **Bluetooth on ESP32-C3** — Largest single piece of work. Bridge NimBLE to
  PebbleOS BT abstraction layer
- [ ] **WiFi support** — ESP32-C3 has WiFi; PebbleOS has no WiFi abstraction. Could be
  used for OTA updates, NTP time sync, direct API calls
- [ ] **Power management** — Map PebbleOS power states to hardware sleep modes
- [ ] **Coredump support** — Implement proper crash dump for RISC-V (save trap frame,
  CSRs, stack to flash)

---

## Key Debugging Pattern

If the system hangs silently after adding new code paths, check for **NULL mutex**.

Services skipped on RISC-V (BT, light, accel) leave their mutexes as NULL. FreeRTOS
`mutex_lock(NULL)` hangs silently — no crash, no log, no assert. This was the root
cause of all 3 critical bugs found during the port.

**How to diagnose**: Add UART prints (`volatile uint8_t *u = (volatile uint8_t *)0x10000000;`)
before and after suspected `mutex_lock` calls to narrow down where the hang occurs.
The UART at `0x10000000` is the ns16550a on QEMU `virt` and is always available, even
before any PebbleOS logging infrastructure is initialized.

---

## Files in This Directory

| File | Description |
|------|-------------|
| [README.md](README.md) | This file — project overview, setup, and status |
| [riscv_port_changelog.md](riscv_port_changelog.md) | Detailed changelog of every file changed, with problems/solutions/hacks for each |
| [pebbleos_architecture.md](pebbleos_architecture.md) | PebbleOS internal architecture (boot, tasks, events, rendering, memory, services, UI) |
| [pebbleos_flow.mmd](pebbleos_flow.mmd) | Mermaid diagram of the PebbleOS boot and rendering flow |

---

## 58 Changed Files at a Glance

The RISC-V port touches 58 files across the codebase. See the
[full changelog](riscv_port_changelog.md) for details on each file. The changes fall into
these categories:

| Category | Count | Examples |
|----------|-------|---------|
| **New RISC-V files** | 14 | startup, board, UART, RTC, display, flash, MPU, MCU stubs, toolchain |
| **Kernel modifications** | 12 | main.c, pebble_tasks.c, event_loop.c, fault handlers, syscalls, malloc |
| **Driver / HAL modifications** | 7 | flash_api.c, resource_impl.def, CMSIS compat |
| **Service modifications** | 8 | BT storage, light, accel, shell, prefs, services init |
| **Build system** | 14 | Kconfig, wscripts, board headers, toolchain, SDK platform |
| **Third-party** | 3 | FreeRTOS config, CMSIS shim, Memfault |
