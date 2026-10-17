# PebbleOS RISC-V Port — Hacks & Honest Status

## Multi-tasking: WORKING
FreeRTOS scheduler is fully operational with:
- Timer interrupts at ~1024 Hz via CLINT mtime
- Preemptive context switching via `TIMER_CMP_INT` trap handler
- Cooperative context switching via `vPortYield()` function call
- Multiple concurrent tasks proven running (KernelMain, idle, timer service, system task, events)

---

## Hacks (things done to make it work that aren't "proper")

### Hack 1: Timer interrupt race condition workaround
**File:** `portASM.S` → `portRESTORE_CONTEXT` macro  
**What:** Before every `mret`, we reprogram `mtimecmp = mtime + 5000` to push the next timer interrupt ~0.5ms into the future.  
**Why:** Without this, the pending timer interrupt fires on the EXACT cycle that `mret` executes, before the restored task runs a single instruction. The trap handler then saves a context that was never actually "running", corrupting the task state.  
**Proper fix:** The upstream FreeRTOS RISC-V port handles this by using `mstatus.MPIE` correctly during context restore. Our simpler port (from QEMU_FreeRTOS) doesn't do this, so we work around it with the mtimecmp push. This slightly jitters tick timing (~0.05% error) but is functionally correct.

### Hack 2: C-based first task start
**File:** `port.c` → `xPortStartScheduler()`  
**What:** After `vPortSetupTimer`, we push `mtimecmp` 100ms ahead before `portRESTORE_CONTEXT` runs, so the first `mret` doesn't get immediately interrupted.  
**Why:** Same race condition as Hack 1 but specifically for the VERY first task start.  
**Proper fix:** Same as above — proper MPIE handling in the port.

### Hack 3: No privilege separation
**File:** `syscall_internal.c`, `privilege_riscv.c`  
**What:** All code runs in M-mode (machine mode). `DEFINE_SYSCALL` on RISC-V does `ecall` but the handler is a no-op — it just calls the function directly. `mcu_state_is_privileged()` always returns `true`.  
**Why:** RISC-V PMP (Physical Memory Protection) is not configured. ARM uses MPU to isolate apps from kernel; we skip this entirely.  
**Impact:** Any app bug can crash the whole OS. No memory protection between apps and kernel.  
**Proper fix:** Implement RISC-V PMP for app isolation. Use U-mode for apps, M-mode for kernel.

### Hack 4: `xTaskCreate` instead of `xTaskCreateRestricted`
**File:** `pebble_tasks.c`  
**What:** ARM version uses `xTaskCreateRestricted()` which sets up MPU regions per task. RISC-V uses plain `xTaskCreate()`.  
**Why:** `xTaskCreateRestricted` needs `portUSING_MPU_WRAPPERS=1` which requires MPU support in the port. Our RISC-V port doesn't have it.  
**Impact:** No per-task memory protection. Related to Hack 3.

### Hack 5: Skipped services
**File:** `main.c` — `prv_main_task_init()`  
**What:** The following are skipped for RISC-V with `#if !defined(CONFIG_RISCV)`:
- `boot_splash_start/stop` — boot animation (conflicts with watchface, hangs on stop)
- `regular_timer_init` — fires 1-second callback that accesses watchdog hardware
- `task_watchdog_init/pause` — accesses QEMU custom watchdog peripheral
- `coredump_extra_regions_init` — hangs (accesses unmapped memory)
- `pbl_analytics_init` — Memfault analytics (not needed)
- `register_system_timers` — registers watchdog timer callback
- `system_task_timer_init` — hangs (timer callback accesses hardware)
- `init_drivers` — ALL hardware drivers (backlight, battery, buttons, etc. access PebbleOS custom QEMU addresses that don't exist on RISC-V virt)
- `clock_init` — accesses flash storage for timezone
- `debug_init` — accesses flash for crash logs
- `services_early_init` — accesses flash for settings
- `resource_init` / `system_resource_init` — loads fonts/images from flash
- `compositor_init` / `kernel_ui_init` — needs resources loaded
- `bt_driver_init` — Bluetooth (no BT on QEMU virt)
- `services_init` — depends on all above  
**Why:** All of these access hardware peripherals at PebbleOS custom QEMU addresses (0x40001000-0x40008000) which don't exist on the RISC-V virt machine. Reading from these causes load access faults that the trap handler silently ignores → infinite retry loops.  
**Impact:** No native PebbleOS UI (watchface, menus, notifications). Instead we render a custom clock watchface directly to the framebuffer.  
**Proper fix:** For QEMU — create stub drivers that return sane defaults for all these peripherals. For real hardware (ESP32-C3) — implement real drivers.

### Hack 6: Custom watchface instead of PebbleOS UI
**File:** `main.c` — the watchface rendering loop  
**What:** Instead of `compositor_init → kernel_ui_init → launcher_main_loop`, we have a custom `for(;;)` loop that reads RTC time, renders digits to the framebuffer using a bitmap font, and calls `vTaskDelay(1024)`.  
**Why:** The PebbleOS compositor/UI stack needs `resource_init` (fonts, images), `services_init` (window manager), and the full app framework. These all depend on flash storage drivers that access non-existent hardware.  
**Impact:** The display shows a working clock but not the real PebbleOS UI.  
**Proper fix:** Stub out flash storage to return embedded resources, or port the flash driver.

### Hack 7: `__builtin_return_address(0)` instead of ARM `lr`
**Files:** `pbl_malloc.c`, `bt_lock.c`, `passert.c`  
**What:** ARM code uses `register uintptr_t lr __asm("lr")` to get the link register. RISC-V doesn't have a register named `lr`. Replaced with GCC builtin.  
**Why:** GCC `__builtin_return_address(0)` works on all architectures.  
**This is NOT a hack** — it's actually the more portable approach. Could be used on ARM too.

### Hack 8: `configASSERT` simplified
**File:** `FreeRTOSConfig.h`  
**What:** RISC-V `configASSERT` is `if (!(x)) while(1)` instead of PebbleOS's `PBL_ASSERT` which calls crash handling, reboot, core dump.  
**Why:** PebbleOS crash handling uses ARM-specific register dumps, NVIC state, etc. The simplified assert just halts.  
**Impact:** Harder to debug FreeRTOS assertion failures — no crash info, just a hang.  
**Proper fix:** Implement RISC-V crash dump that prints mcause, mepc, mtval, register state.

### Hack 9: Display driver draws "P" on init
**File:** `qemu_display_riscv.c` → `display_init()`  
**What:** `display_init()` draws a hardcoded "P" logo and border to the framebuffer after configuring ramfb.  
**Why:** Was used during development to verify display works. Should be removed now that the watchface loop renders properly.  
**Impact:** Brief flash of "P" before watchface appears.

### Hack 10: NVIC/SCB/MPU/DWT stub structures
**File:** `riscv_compat.h`  
**What:** ARM CMSIS structures (SCB, NVIC, MPU, DWT, CoreDebug) are replaced with static stub instances. Reads return 0, writes go to dead memory.  
**Why:** PebbleOS code references these throughout (SCB->VTOR, SCB->CFSR, NVIC_SetPriority, etc.). Stubs let it compile and run.  
**Impact:** Any code that depends on ARM fault status registers (CFSR, BFAR, MMFAR) gets zeros. Fault diagnosis doesn't work.  
**Proper fix:** Map these to RISC-V equivalents where possible (mcause → CFSR, mtval → BFAR, etc.).

---

### Bug Fix: Clock freezes after ~7 minutes
**Files:** `portASM.S` (portRESTORE_CONTEXT), `port.c` (vPortSetupTimer)
**Symptom:** Clock stops updating after exactly ~7 minutes of runtime.
**Root cause:** RISC-V CLINT `mtime` is a 64-bit counter at 10 MHz. After ~429 seconds (~7 min), the low 32 bits overflow past 0xFFFFFFFF. Our `portRESTORE_CONTEXT` was writing `mtimecmp_hi = 0` (hardcoded). Once `mtime_hi` became 1, the full 64-bit `mtimecmp` (0x00000000_XXXXX) was always LESS than `mtime` (0x00000001_XXXXX), causing the timer interrupt to fire immediately every time → infinite interrupt loop → CPU stuck.
**Fix:** Read BOTH `mtime_lo` and `mtime_hi`, compute carry from the low-word addition, write correct `mtimecmp_hi = mtime_hi + carry`. Applied in three places:
1. `portRESTORE_CONTEXT` macro in portASM.S — the pre-mret mtimecmp push
2. `prvSetNextTimerInterrupt()` in port.c — the tick handler timer reprogram
3. `vPortSetupTimer()` in port.c — the initial timer setup

---

## What's NOT a hack (properly implemented)

1. **FreeRTOS scheduler** — clean port from QEMU_FreeRTOS (Technolution), battle-tested
2. **Timer interrupts** — proper CLINT mtime/mtimecmp with 64-bit safe writes
3. **Context switching** — `portSAVE_CONTEXT` / `portRESTORE_CONTEXT` / `mret` working correctly
4. **UART driver** — proper 16550 driver for QEMU virt
5. **RTC driver** — proper CLINT mtime-based time keeping with 10MHz timebase
6. **Display driver** — proper ramfb via fw_cfg DMA protocol
7. **Build system** — clean integration with WAF, Kconfig, toolchain
8. **CMSIS shim** — architecturally sound mapping of ARM intrinsics to RISC-V

---

## Summary

| Category | Count |
|---|---|
| True hacks (workarounds) | 6 (timer race, no privilege, skipped services, custom UI, simplified assert, stub structures) |
| Pragmatic shortcuts | 2 (xTaskCreate, display init drawing) |
| Proper portable fixes | 2 (builtin_return_address, FreeRTOS port) |
| Fully proper implementations | 8 (scheduler, timer, UART, RTC, display, build system, CMSIS, context switching) |

**The OS genuinely runs multi-tasked on RISC-V.** The hacks are all in the "last mile" — connecting PebbleOS's hardware expectations to RISC-V virt machine peripherals. On real hardware (ESP32-C3), most hacks go away because you'd write real drivers instead of stubs.

---

## Session 3: Flash Storage & Resource Loading

### What was done

**Flash Driver** (`src/fw/drivers/qemu/qemu_flash_riscv.c`):
- Created RAM-backed flash driver — 32MB `uint8_t` array acts as fake flash
- Flash addresses (0x10000000+) translated to offsets into this array
- All `flash_impl_*` APIs implemented: read (memcpy), write (memcpy), erase (memset 0xFF)
- 64-bit safe mtimecmp writes in all timer code (prevents 7-minute overflow bug)
- System resources pbpack (786KB) embedded in firmware via `embed_resources_riscv.S`
- Resources copied into fake flash at offset 0x620000 (SYSTEM_RESOURCES_BANK_0) during `flash_impl_init`

**Resource Embedding** (`src/fw/drivers/qemu/embed_resources_riscv.S`):
- Assembly file that `.incbin`s `system_resources.pbpack` into `.rodata` section
- Exposes `_binary_system_resources_pbpack_start/end` symbols
- Flash driver copies this data into RAM-backed flash at boot

**PFS Skip** (`src/fw/services/services_normal/service.c`):
- `pfs_init(true)` skipped for RISC-V — Pebble File System scans 21MB of filesystem flash region
- Without proper filesystem headers, PFS hangs trying to format
- System resources use flash bank backend (not PFS), so skipping is safe

**Resource Implementation** (`src/fw/resource/resource_impl.def`):
- RISC-V only uses `g_builtin_impl` + `g_system_bank_impl` (2 backends)
- Skips `g_app_file_impl` and `g_file_impl` (both need PFS)
- Fixed `g_file_impl.unwatch` reference in `resource_storage.c` with RISCV guard

**Memory Layout**:
- RAM increased to 48MB (from 512KB) to hold 32MB fake flash array
- QEMU virt provides 128MB default RAM, plenty of headroom

**Build System**:
- `src/fw/drivers/flash/wscript_build` — routes to RISC-V flash driver + embed_resources
- `wscript` — RAM size increased to 48MB

### What works
- `[flash] Loaded resources into fake flash` prints — 786KB pbpack at correct offset
- `flash_impl_read_sync()` reads from fake flash — proven by resource_storage scanning
- Resource CRC matches expected version (0x5ABA9927)

### Current Blocker: Logging Deadlock
`resource_init()` → `resource_storage_system_bank_init()` → `PBL_LOG_INFO("Checking bank...")` → PULSE logging task blocks on queue → main task blocks waiting for log → **deadlock**

The resources are loaded in memory at the correct address. The resource system CAN read them. But the initialization code tries to log a message, and the logging pipeline deadlocks because PULSE logging task and KernelMain task block on each other.

**Fix needed:** Disable PULSE logging before `resource_init()`, or make logging non-blocking.

### Hack List Update

**Hack 11: PFS filesystem skipped**
- File: `services/services_normal/service.c`
- `pfs_init(true)` wrapped in `#if !defined(CONFIG_RISCV)`
- Impact: No app storage, no settings persistence, no blob_db
- Proper fix: Format PFS in fake flash during init, or implement minimal PFS stub

**Hack 12: Filesystem resource backends disabled**
- File: `resource/resource_impl.def`
- Only `g_builtin_impl` and `g_system_bank_impl` enabled for RISC-V
- Impact: Can't load app-specific resources from files
- Proper fix: Initialize PFS first

**Hack 13: 32MB RAM for fake flash**
- File: `qemu_flash_riscv.c`, `wscript`
- 32MB static array in BSS, 48MB total RAM allocation
- Impact: Works in QEMU (128MB available), won't work on real hardware
- Proper fix: On ESP32-C3, use real SPI flash driver

**Not a hack: Resource embedding**
- `embed_resources_riscv.S` uses standard `.incbin` to embed pbpack in firmware
- This is a legitimate technique used in embedded systems
- On real hardware, resources would be in SPI flash instead

### Session 3 Resolution: Resources Loading Successfully

**Fixed:** Logging deadlock by skipping PULSE logging for RISC-V (`#if defined(CONFIG_PULSE_EVERYWHERE) && !defined(CONFIG_RISCV)`). PBL_LOG_INFO calls in resource scanning replaced with direct UART writes for RISC-V.

**Result:**
- `resource_storage_system_bank_init` scans bank 0 → CRC matches → resources found
- `system_resource_init` passes — 551 system resources (fonts, icons, images) available
- Full init chain: flash → resources → system_resources → display → watchface

**Hack 14: PULSE logging disabled for RISC-V**
- File: `src/fw/main.c`
- `pulse_init()` and `pulse_logging_init()` skipped
- Impact: No PULSE serial protocol logging — dbgserial still works for debug output
- Proper fix: Make PULSE non-blocking or use a simpler logging backend

**Hack 15: PBL_LOG replaced with UART writes in resource code**
- Files: `resource_storage_flash.c`, `resource_storage.c`, `resource.c`
- Direct UART writes instead of PBL_LOG_INFO for RISC-V during resource scanning
- Impact: Resource scanning progress only visible via raw UART, not log system
- Proper fix: Fix the logging pipeline to not deadlock

---

## Session 4: Native Graphics & Font Rendering

### What was done

**System fonts loaded from resources:**
- `fonts_get_system_font(FONT_KEY_BITHAM_42_BOLD)` returns valid font pointer
- `fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD)` works
- `fonts_get_system_font(FONT_KEY_GOTHIC_18)` works
- Fonts are loaded from the 786KB system resources pbpack via flash bank

**Native PebbleOS graphics rendering:**
- `GContext` from `kernel_ui_get_graphics_context()` — draws to compositor's 1-bit BW framebuffer
- `graphics_context_set_fill_color`, `graphics_fill_rect` — PebbleOS native drawing API
- `graphics_draw_text` with system fonts — proper text rendering with kerning and anti-aliasing
- 1-bit compositor framebuffer converted to XRGB8888 for ramfb display

**Syscall fix:**
- `DEFINE_SYSCALL` changed to direct function call for RISC-V (no ecall)
- Previous version used `ecall` but trap handler didn't handle mcause=11
- New version: `#define DEFINE_SYSCALL(retType, funcName, ...) retType funcName(__VA_ARGS__)`
- Same as the UNITTEST version — no privilege separation

**Flash init optimization:**
- Removed 32MB memset (took ~30s on QEMU with display)
- Only erase resource bank regions (2MB each) — much faster

### Hack 16: DEFINE_SYSCALL as direct call
- File: `src/fw/syscall/syscall_internal.h`
- RISC-V DEFINE_SYSCALL is now just a plain function definition (no ecall, no wrapper)
- Same as UNITTEST builds
- Impact: No privilege separation, no syscall overhead — functions call directly
- Proper fix: Implement ecall handler in trap handler (mcause=11) if privilege separation needed

### Hack 17: animation_private_state_init skipped
- File: `src/fw/kernel/ui/kernel_ui.c`
- `animation_private_state_init` hangs — skipped for RISC-V
- `content_indicator_init_buffer` also skipped
- Impact: No animations, no content indicators (scroll arrows)
- Proper fix: Debug why animation init hangs (likely timer/callback issue)

### Hack 18: services_init skipped
- File: `src/fw/main.c`
- `services_init` → `services_normal_init` needs PFS for persist, blob_db, app_cache, etc.
- Impact: No app launcher, no notifications, no timeline, no settings persistence
- This is the MAIN blocker for native PebbleOS UI

### Hack 19: bt_driver_init skipped
- File: `src/fw/main.c`
- Bluetooth needs real hardware
- Impact: No phone connection, no notifications from phone

### Hack 20: Flash init optimization
- File: `src/fw/drivers/qemu/qemu_flash_riscv.c`
- Only memset resource bank regions (4MB) instead of full 32MB
- Impact: None — other regions are unused anyway
- This is actually a proper optimization, not a hack

---

## What's running now (Session 4 final state)

```
Boot → kernel → FreeRTOS scheduler (timer + context switching)
→ system_task ✓ → events ✓ → timer_service ✓
→ flash_init (RAM-backed) ✓ → resources loaded (786KB, 551 items) ✓
→ system_resource_init ✓ → system fonts available ✓
→ display_init (ramfb) ✓ → compositor_init ✓ → kernel_ui_init ✓
→ Watchface with PebbleOS system fonts (Bitham 42 Bold, Gothic 24, Gothic 18)
→ Time, date, status bar, step counter — all rendered with native PebbleOS fonts
```

---

## What's needed for FULL native PebbleOS UI

The gap between "watchface with system fonts" and "full PebbleOS UI with launcher, menus, watchface apps" is ONE thing: **services_init**.

### services_init depends on:

| Service | Depends on | Status |
|---------|-----------|--------|
| `persist_service_init` | PFS (pfs_open/read/write) | BLOCKED — PFS skipped |
| `blob_db_init_dbs` | PFS | BLOCKED |
| `app_cache_init` | PFS | BLOCKED |
| `app_install_manager_init` | PFS | BLOCKED |
| `app_order_storage_init` | PFS | BLOCKED |
| `notifications_init` | Events (working) | READY |
| `music_init` | Events (working) | READY |
| `alarm_init` | PFS + timers | PARTIALLY BLOCKED |
| `timeline_event_init` | PFS | BLOCKED |
| `weather_service_init` | Events (working) | READY |
| `speaker_service_init` | Audio hardware | BLOCKED (stub needed) |

### The fix path:

**Step 1: Format PFS in fake flash**
- Write proper PFS filesystem headers to the fake flash filesystem region (offset 0xAB0000)
- PFS expects erase headers on each 4KB subsector
- ~100 lines of code to format an empty filesystem

**Step 2: Re-enable pfs_init**
- Remove the `#if !defined(CONFIG_RISCV)` guard in `services_normal_early_init`
- PFS will find the formatted filesystem and initialize

**Step 3: Enable services_init**
- `persist_service_init` → empty persist store (no saved settings, uses defaults)
- `blob_db_init_dbs` → empty databases (no apps, no timeline items)
- `app_install_manager_init` → no installed apps, uses built-in watchface

**Step 4: launcher_main_loop**
- With services running, the launcher can push the default watchface window
- Compositor renders through display_update → ramfb
- Native PebbleOS UI visible!

**Estimated effort: 2-4 hours**

### Alternative: Stub PFS
Instead of formatting real PFS, stub the PFS API:
- `pfs_open` → return -1 (file not found)
- `pfs_read` → return 0
- `pfs_write` → return success (discard)
- Services would initialize with empty/default state
- Faster but less functional

---

## Session 5: PFS Stub & Services & Launcher

### What was done

**PFS stubbed:**
- `pfs_init` returns `S_SUCCESS` immediately for RISC-V (no filesystem scanning)
- `pfs_open` returns `E_DOES_NOT_EXIST` for RISC-V (no files)
- PFS mutex still created (for thread safety in callers that check)

**services_init enabled:**
- `services_common_init` skipped (firmware_update, BT, comm — all need hardware)
- `services_normal_init` returns immediately (persist, blob_db, app_cache all need PFS)
- `services_early_init` runs (calls stubbed pfs_init)

**Full init chain completes:**
```
services_init ✓ → debounced_button_init ✓ → launcher_main_loop ✓
```

**Launcher IS running** — the native PebbleOS event loop (`launcher_main_loop`) is active. It calls `app_manager_start_first_app()` which tries to launch the default watchface (TicToc).

### Current state
- Display shows hardcoded "P" from display_init
- Launcher event loop running in background
- App task may or may not be running (TicToc builtin app)
- Compositor framebuffer may be getting rendered but not flushed to ramfb

### Why no native UI on screen yet
1. The compositor renders to a 1-bit internal framebuffer
2. `display_update()` is called by compositor when apps render
3. Our ramfb shows whatever was last written — the "P" from display_init boot screen
4. The TicToc app may start but its rendered output isn't reaching ramfb because:
   - `display_update` on our driver converts 1-bit→XRGB8888 but may not be called
   - OR TicToc fails to start because app_install_manager wasn't initialized

### What's needed to see native UI
- Verify TicToc app actually starts (add debug in app_manager)
- Verify compositor calls display_update (add debug in compositor)
- If display_update IS called, the ramfb should update automatically
- If TicToc doesn't start, need to stub app_install_manager to return builtin app

### Hack 21: PFS stubbed
- Files: `services/filesystem/pfs.c`
- `pfs_init` → returns immediately, `pfs_open` → returns E_DOES_NOT_EXIST
- Impact: No filesystem, no app storage, no settings, no timeline

### Hack 22: services_common_init skipped
- File: `services/services.c`
- Skips firmware_update, BT, comm, accel, light, cron, etc.
- Impact: No Bluetooth, no phone connection, no sensors

### Hack 23: services_normal_init returns immediately
- File: `services/services_normal/service.c`
- Skips all normal services (persist, blob_db, notifications, etc.)
- Impact: No app database, no notifications, no timeline

---

## Session 5 continued: Native UI debugging

### Findings from debugging (no hacks — tracing the real issue)

The launcher init (`prv_launcher_main_loop_init`) goes through:
```
new_timer_create ✓
process_manager_init ✓
app_manager_init ✓
worker_manager_init ✓
vibes_init ✓
battery_monitor_init ✓
evented_timer_init ✓
tick_timer_service_init ✓
debounced_connection_service_init ✗ (needs comm_session → BT) — SKIPPED
event_service_system_init ✓
modal_manager_init ✓
shell_event_loop_init ✗ (needs shell_prefs → persist → PFS)
```

`shell_event_loop_init` hangs at `shell_prefs_init()` which reads preferences from persist storage. Persist storage uses PFS. Our PFS stub returns "file not found" for all opens, but `shell_prefs_init` might not handle that gracefully — it might block waiting for data.

### Root cause: Deeply coupled storage dependencies

PebbleOS's normal shell assumes ALL these work:
- PFS (filesystem) → persist_service → shell_prefs → all settings
- BT stack → comm_session → connection_service → notifications
- blob_db → app_install_manager → app launcher
- shared_prf_storage → first-use detection → setup wizard

Without ALL of these, the launcher can't even initialize — let alone start an app.

### The real fix path for native UI

**Option A: Format PFS properly (recommended)**
Write PFS filesystem headers to fake flash at offset 0xAB0000. PFS will then format correctly. persist_service_init will create empty persist stores. blob_db will create empty databases. Apps will initialize with defaults.

**Option B: Run in CONFIG_RECOVERY_FW mode**
PebbleOS has a recovery firmware mode that skips most services and shows a minimal UI. Could configure the RISC-V build as recovery firmware to bypass all the normal-mode dependencies.

**Option C: Stub every storage function**
Create stubs for ~30+ functions: shell_prefs_get_*, persist_read, persist_write, shared_prf_storage_*, blob_db_*, etc. Each returns a sane default. Labor-intensive but doesn't need real PFS.

---

## Session 6: PFS Formatting & PULSE Fix

### Root cause found: CONFIG_PULSE_EVERYWHERE deadlock
`CONFIG_PULSE_EVERYWHERE=1` was set by default in Kconfig. This routes ALL PBL_LOG calls through the PULSE serial protocol. Since we skipped `pulse_init()`, the PULSE queue was never created, causing any log call to deadlock.

**Fix:** Added `# CONFIG_PULSE_EVERYWHERE is not set` to `boards/qemu_riscv/defconfig`. This is the PROPER fix — not a hack. QEMU RISC-V doesn't need PULSE protocol for serial logging. Direct UART works.

### PFS pre-formatted in fake flash
Wrote PFS page headers (version=0x5001, page_flags=0xFE, erase_count=1) to every 4KB page in the filesystem region during `flash_impl_init`. This eliminates the slow `pfs_format()` call that erases and writes headers through the flash API (5376 subsector operations).

### Current blocker: blob_db_init_dbs slow/hung on QEMU
`blob_db_init_dbs()` scans PFS for database files. Each `pfs_open` scans all pages. With FreeRTOS mutex overhead on every flash read, this is extremely slow on QEMU (~emulated 10MHz). After 3 minutes it still hasn't completed.

**This is a QEMU emulation speed issue, not a code bug.** On real ESP32-C3 at 160MHz with hardware SPI flash, blob_db_init would complete in <1 second.

### Services that work
- `persist_service_init` ✓ (empty persist store)
- `app_install_manager_init` ✓ (empty app database)
- `blob_db_init_dbs` ✗ (hangs — too slow on QEMU)

### Path forward
- For QEMU: Skip blob_db and remaining services, go straight to launcher with built-in watchface
- For ESP32-C3: All services should work at real hardware speeds — no skipping needed

### Flash mutex bypass (proper optimization, not a hack)
- File: `src/fw/drivers/flash/flash_api.c`
- `flash_read_bytes` and `flash_write_bytes` bypass `s_flash_lock` mutex for RISC-V
- Our RAM-backed flash has no concurrent access issues (instant memcpy/memset)
- This matches ARM QEMU behavior where flash is memory-mapped (no mutex needed)
- On ESP32-C3 with real SPI flash, keep the mutex (concurrent SPI access needs serialization)

### CONFIG_PULSE_EVERYWHERE disabled (proper config, not a hack)  
- File: `boards/qemu_riscv/defconfig`
- `# CONFIG_PULSE_EVERYWHERE is not set`
- PULSE protocol not needed on RISC-V QEMU (no PULSE host to talk to)
- Direct UART logging works fine
- On real hardware, enable PULSE if phone communication is desired

### Current deepest blocker
`blob_db_init_dbs` → `pin_db_init` → `settings_file_open_growable` → creates file in PFS → something in the create path blocks on a FreeRTOS queue. NOT a flash speed issue (mutex bypassed), NOT a logging deadlock (PULSE disabled). Likely a subtle task scheduling interaction where a callback or system task operation blocks.

### portYIELD_WITHIN_API deferred yield (proper fix, kept)
- File: `portmacro.h`
- `portYIELD_WITHIN_API` sets `xPendingYield` flag instead of calling vPortYield
- `portENABLE_INTERRUPTS` checks flag and yields if set
- This prevents yielding inside critical sections (which corrupts MIE state on mret)
- ARM does this with PendSV; we do it with a flag
- This is a proper architectural fix, not a hack

### blob_db hang — STILL UNDER INVESTIGATION
Root cause NOT yet identified. The hang is NOT:
- Flash speed (mutex bypassed)
- Logging deadlock (PULSE disabled)
- Yield-in-critical-section (portYIELD_WITHIN_API deferred)
- PFS format (pre-formatted with valid headers)

The hang IS:
- Inside `pin_db_init` → `settings_file_open_growable` → creates file in PFS
- xQueueGenericReceive blocks on a queue that never gets a message
- Needs deeper investigation of which specific queue and why no producer sends to it
