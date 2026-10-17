# ESP32-C3 Migration Risks: QEMU Hacks That Will Bite You

This document catalogs every hack, shortcut, and workaround in the RISC-V QEMU port
that will become a problem on real ESP32-C3 hardware. Each is rated by difficulty and
categorized by type.

---

## Critical: CONFIG_RISCV Guards Are Too Broad

**Do this refactor BEFORE starting the ESP32-C3 port.**

Every hardware-absence guard uses `#if !defined(CONFIG_RISCV)`. Since ESP32-C3 is also
RISC-V, it inherits **all** QEMU shortcuts — including skipping BLE init on a chip that
has BLE 5.0 hardware.

Affected guards (~30 sites):

| File | What's Skipped | ESP32-C3 Has It? |
|------|---------------|-----------------|
| `services/services_common/service.c` | `bt_persistent_storage_init()` | Yes — BLE 5.0 |
| `services/services_common/service.c` | `bt_ctl_init()` | Yes — BLE 5.0 |
| `services/services_common/service.c` | `accel_manager_init()` | Maybe (external I2C sensor) |
| `services/services_common/service.c` | `light_init()` | Maybe (GPIO LED) |
| `kernel/event_loop.c` (3 sites) | `light_button_pressed/released()` | Maybe |
| `kernel/ui/kernel_ui.c` | `animation_private_state_init()` | Yes — timers work |
| `shell/normal/shell_event_loop.c` | `bt_persistent_storage_set_unfaithful()` | Yes |
| `shell/normal/prefs.c` | Ambient light, accel, touch prefs | Maybe |
| `main.c` (~8 sites) | Task watchdog, clock init, coredump, debug | Yes |
| `drivers/flash/flash_api.c` (3 sites) | Flash mutex locking | Yes — SPI flash needs mutex |
| `resource/resource_impl.def` | PFS-based resource backends | Yes |
| `resource/resource_storage.c` | `resource_unwatch()` | Yes |

**Fix**: Split into architecture vs. platform vs. feature checks:

```c
// Architecture (stays for all RISC-V targets)
#if defined(CONFIG_RISCV)

// Platform (QEMU-only shortcuts)
#if defined(CONFIG_PLATFORM_QEMU)

// Feature flags (best approach for hardware presence)
#if defined(CONFIG_HAS_BLUETOOTH)
#if defined(CONFIG_HAS_ACCEL)
#if defined(CONFIG_HAS_BACKLIGHT)
```

Add the feature flags to `Kconfig` so each board selects what hardware it has. The
ESP32-C3 board would set `CONFIG_HAS_BLUETOOTH=y` while QEMU would not.

**Effort**: Mechanical but tedious. ~30 guard sites across ~15 files. Half a day of work.
Must be done first or every subsequent driver integration will be confused by guards
silently skipping initialization.

---

## Challenge 1: No Privilege Separation (HARD)

**Current state**: Syscalls are plain function calls. No `ecall`, no U-mode, no PMP.

| File | What's Hacked |
|------|--------------|
| `syscall/syscall_internal.h` | `DEFINE_SYSCALL` is just a regular function definition |
| `syscall/syscall_internal.c` | `PRIVILEGE_WAS_ELEVATED` always false, `syscall_assert_userspace_buffer` is no-op |
| `drivers/mpu/mpu_riscv.c` | All MPU functions (`mpu_enable`, `mpu_set_region`) are no-ops |
| `kernel/pebble_tasks.c` | Uses `xTaskCreate()` instead of `xTaskCreateRestricted()` |

**Why it's hard on ESP32-C3**: App isolation requires:

1. Implement `ecall` trap handler in `mtvec` — dispatch syscalls by number
2. Configure PMP regions per-task (ESP32-C3 has 16 PMP entries)
3. Switch between M-mode (kernel) and U-mode (app) on context switch
4. Modify FreeRTOS context switch to save/restore PMP config
5. Make `syscall_assert_userspace_buffer` actually validate addresses against PMP

This is the deepest architectural change. ARM's entire SVC + MPU model needs to be
rebuilt for RISC-V's `ecall` + PMP model.

**If you skip it**: Everything works, but a buggy app can corrupt kernel memory or
brick the device. Acceptable for a prototype, not for a product.

**Effort**: 2-4 weeks. Touches the FreeRTOS port, syscall layer, task creation, and
memory layout.

---

## Challenge 2: RAM-Backed Flash (MEDIUM-HARD)

**Current state**: Flash is a 32 MB static array in RAM. All operations are instant
`memcpy`/`memset`.

| File | What's Hacked |
|------|--------------|
| `drivers/qemu/qemu_flash_riscv.c` | 32 MB `s_fake_flash` array, instant erase/read/write |
| `drivers/flash/flash_api.c` | Mutex locking skipped for all flash operations |
| `drivers/qemu/embed_resources_riscv.S` | Resources embedded in ELF via `.incbin` |

**What ESP32-C3 needs instead**:

- **SPI flash driver** with real commands (read, page-program, sector-erase)
- **Erase timing** — sector erase takes 30-400ms, must not block other tasks
- **Page write alignment** — writes must be 256-byte aligned
- **Wear leveling** — ESP-IDF provides this, or implement in PFS layer
- **XIP conflicts** — ESP32-C3 executes code from flash; writes require cache flush
- **Flash encryption** — ESP32-C3 supports transparent encryption
- **Restore mutex** — real SPI bus has contention; the mutex bypasses in `flash_api.c`
  must be restored (currently guarded by `CONFIG_RISCV`, which is too broad)

The `flash_api.c` mutex skip is the sneakiest part. It's guarded by `CONFIG_RISCV`
instead of `CONFIG_QEMU`, so ESP32-C3 would inherit the skip and get data corruption
from concurrent flash access.

**Effort**: 1-2 weeks for basic SPI flash. Another week for wear leveling and encryption.

---

## Challenge 3: FreeRTOS Port Mismatch (MEDIUM)

**Current state**: Uses a community RISC-V FreeRTOS port (Technolution) targeting CLINT
timer at 10 MHz. Has a known timer race workaround (pushes `mtimecmp` before `mret`).

| File | What's Hacked |
|------|--------------|
| `third_party/freertos/FreeRTOSConfig.h` | `configTICK_CLOCK_HZ = 10000000UL` hardcoded for QEMU CLINT |
| `third_party/freertos/FreeRTOSConfig.h` | `configCHECK_CALL_SAFETY = 0` — disabled (uses ARM NVIC intrinsics) |
| `third_party/freertos/FreeRTOSConfig.h` | `configASSERT` writes to UART and halts (no register dump) |
| FreeRTOS port (`portASM.S`) | Timer race hack: pushes mtimecmp before mret |

**Why it's tricky on ESP32-C3**:

ESP-IDF ships its own FreeRTOS port with ESP32-C3-specific timer, interrupt routing
(CLIC, not CLINT), heap management, and startup. You have two choices:

1. **Use ESP-IDF's FreeRTOS** (recommended) — But PebbleOS's task model, heap wrappers,
   and interrupt handlers assume the vanilla FreeRTOS API. Integration work needed.
2. **Port the QEMU FreeRTOS to ESP32-C3** — Replace CLINT with CLIC timer, fix the race
   condition, update clock frequency. More control but more work.

Either way, `configTICK_CLOCK_HZ`, the timer ISR, and the assert handler all need
rewriting.

**Effort**: 1 week if using ESP-IDF FreeRTOS. 2 weeks if porting the QEMU one.

---

## Challenge 4: Display Driver (MEDIUM)

**Current state**: Uses QEMU's ramfb via `fw_cfg` DMA protocol. Converts 1bpp to
XRGB8888 and writes to a memory-mapped framebuffer.

| File | What's Hacked |
|------|--------------|
| `drivers/qemu/qemu_display_riscv.c` | fw_cfg MMIO at 0x10100000, ramfb device, XRGB8888 output |

**What ESP32-C3 needs instead**:

- SPI master driver for the display controller (SSD1306, ST7789, Sharp Memory LCD, etc.)
- Display controller init sequence (vendor-specific command tables)
- DMA transfers for framebuffer updates
- Correct pixel format conversion (1bpp to whatever the display expects)
- Partial updates for power savings (don't refresh unchanged regions)

The 1bpp-to-XRGB8888 conversion logic in `display_update()` is reusable as a reference,
but the output format depends on the actual display panel.

**Effort**: 1 week for a basic SPI display. Varies with display controller complexity.

---

## Challenge 5: No Task Watchdog (LOW-MEDIUM)

**Current state**: Task watchdog is skipped because it depends on ARM DWT cycle counter.

| File | What's Hacked |
|------|--------------|
| `main.c` | `task_watchdog_init()` skipped under `#if !defined(CONFIG_RISCV)` |

**Why it matters on ESP32-C3**: A hung task drains the battery until the user manually
resets the watch. ESP32-C3 has hardware watchdog timers (MWDT, RWDT) that can be
configured to reset the system on timeout.

RISC-V also has `mcycle` CSR for cycle counting, which could replace DWT. Alternatively,
use the ESP32-C3 hardware WDT directly.

**Effort**: 2-3 days.

---

## NOT a Problem on ESP32-C3

These hacks look concerning but naturally disappear when you write real drivers:

| Hack | Why It's Fine |
|------|--------------|
| Hardcoded UART at 0x10000000 | New UART driver for ESP32-C3 peripheral |
| RTC base time hardcoded to July 2024 | ESP32-C3 has real RTC, sync from phone via BT |
| CLINT mtime @ 10MHz | ESP32-C3 uses its own timer, different driver |
| Boot "P" splash logo | Display driver replaced entirely |
| Board config addresses | New board file with real peripheral map |
| `__builtin_return_address(0)` | Portable — works on ARM and RISC-V, no change needed |
| Simplified fault handlers | Write proper trap handler reading `mcause`/`mepc`/`mtval` |
| Microphone stub (silence) | New ADC/I2S driver if mic is present |
| PFS pre-formatting in flash init | Good optimization, keep it |
| Resource embedding via `.incbin` | Works on any target with a linker |

---

## Recommended Migration Order

```
1. CONFIG_RISCV guard refactor          [0.5 day]   ← DO THIS FIRST
   Split into CONFIG_RISCV + CONFIG_QEMU + CONFIG_HAS_*

2. Startup + UART                       [2-3 days]
   ESP32-C3 boot sequence, serial output

3. FreeRTOS integration                 [1-2 weeks]
   ESP-IDF FreeRTOS port, timer, heap

4. Flash driver + PFS                   [1-2 weeks]
   SPI flash, wear leveling, restore mutex

5. Display driver                       [1 week]
   SPI display, framebuffer conversion

6. Buttons (GPIO)                       [2-3 days]
   GPIO input with interrupt + debounce

7. RTC + battery ADC                    [3-4 days]
   Real timekeeping + power monitoring

8. Task watchdog                        [2-3 days]
   Hardware WDT or mcycle-based

9. BLE stack                            [3-6 weeks]  ← BIGGEST EFFORT
   NimBLE integration, PebbleKit protocol

10. Privilege separation (PMP)          [2-4 weeks]
    ecall syscalls, U-mode, app isolation

11. Power management                    [1-2 weeks]
    Sleep modes, wake sources
```

**Total estimate**: 10-16 weeks for a functional ESP32-C3 prototype (items 1-8).
BLE (item 9) and privilege separation (item 10) are each major efforts that can be
deferred.

---

## Summary

| Risk | Severity | Core Issue |
|------|----------|-----------|
| `CONFIG_RISCV` too broad | **Blocker** | ESP32-C3 inherits all QEMU skips, including BLE init |
| No privilege separation | **Hard** | No app isolation; any app bug can crash OS |
| RAM-backed flash | **Medium-Hard** | Must write real SPI flash driver + restore mutex |
| FreeRTOS port mismatch | **Medium** | CLINT vs CLIC, timer clock, ESP-IDF integration |
| Display via fw_cfg | **Medium** | Must write SPI display driver |
| No task watchdog | **Low-Medium** | Hung task drains battery with no recovery |
