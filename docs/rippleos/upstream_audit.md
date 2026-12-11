# Upstream diff audit

What RippleOS changes in upstream PebbleOS's own files, and what to do with
each change so that rebasing stays cheap. Taken on 2026-12-11 at `dev/2.9`
against upstream main `94e3d98da`.

## The numbers

- **190 upstream files edited**, about 3,000 lines. Only these can conflict:
  everything under `soc/esp32*`, `boards/esp32*`, `drivers/*/esp32*`,
  `kernel/arch/riscv` and `third_party/esp_*` is ours alone.
- **128 of the 190** also changed upstream in the two weeks after that base
  (620 commits), so each of them is a likely conflict at the next rebase.
- **120 files** differ by 10 lines or fewer, 53 by 11 to 50, and **17 by more
  than 50**.
- **69 `#if` guards** on RISC-V, ESP32 or a board name sit in 28 shared files.

## Where the edits come from

| Source | Files | What it is |
| --- | --- | --- |
| ARM app interpreter (`498e7fb63`, `cbb8c48ad`) | ~30 | `ARM_INTERP_WRAP_FP` around every callback applib stores (window, click, timers, animations, menus, app_message, services), plus the app manager running the guest |
| Shared-code edits for the port (`9ff3e2a85`) | ~35 | Bring-up work-arounds (`#if !CONFIG_RISCV` skips), board identity, reset reasons, services gated by Kconfig, put_bytes and weather fixes |
| Driver and SoC registration (`7c77c4de5`, `c4651fc8a`, `0e22c8e99`) | ~40 | One to thirteen lines in each class's `Kconfig`/`CMakeLists.txt`, `soc/Kconfig`, the compiler and libc CMake modules |
| Features (scaling, touch navigation, motion, battery, chimes) | ~45 | Real features in shared services, mostly generic |
| Rebase residue (`port: build on upstream vX`) | ~30 | Fix-ups from past rebases that belong in the topic commits above |

## Plan per group

### 1. Switch the ARM app runtime to upstream's Samsa

Upstream now ships **Samsa** (`pebble/samsa`, `CONFIG_SAMSA`), a Thumb-2
interpreter for builds that cannot run ARM code natively. It converts at the
SDK boundary with generated thunks and callback pools, so applib is left
untouched. Our interpreter instead edits about 30 applib and process
management files, and is the largest single source of conflicts.

Moving the C3 and C6 to Samsa would drop all of those edits. To check first:
the speed of watch faces and apps on the C6, RAM on the C3, the store apps
our interpreter's ISA fixes were made for (see `esp32c3_arm_apps` notes and
the Unicorn harness), and whether Samsa's `depends on !CPU_CORTEX_M` builds
for RV32 without changes. If Samsa falls short, fix it upstream rather than
keep a second interpreter.

### 2. Send generic work upstream

Each of these is useful to any PebbleOS watch and has no RISC-V in it.
Ordered from easiest to largest; each line is one small pull request.

| Change | Commits | Files |
| --- | --- | --- |
| Pan velocity saturates instead of wrapping | `111dd33ac` | `recognizer/pan.c`, `test_pan.c` |
| applib malloc caller taken portably | `d99c40b1e` | `tools/applib_malloc_type.template.c` |
| An out-of-memory reboot records its request | `dcca39f3a` | `fault_handling.c`, `reboot_reason.h` |
| `CONFIG_OS_NAME` and `CONFIG_OS_LEGAL_URL` | `1c6c26592` | `pebble/Kconfig`, `settings/system.c` |
| Weather posts one event per burst of writes | `e48082b98` | `weather_service.c` |
| Services built and started only when their Kconfig is on | part of `9ff3e2a85` | `services_normal/service.c`, `services_common/service.c` |
| A board without recovery firmware reports the running one | part of `9ff3e2a85` | `kernel/system_versions.c` |
| App install makes room by evicting cached apps | `45cb603eb` | `app_cache`, `put_bytes.c`, `app_fetch_ui.c` |
| Accept apps from a newer SDK minor | `3f837e9cc` | `app_install_manager.c`, `generate_fw_shim.py` |
| Run time and wakeup counters for power work | `3cf39f556` | `kernel/Kconfig`, `timer.c`, `work.c` |
| Motion Sensor switch | `40148ac89`, `349c6bd2d` | `accel_manager`, `prefs`, `settings/display.c` |
| Raise-to-wake event | part of `369812060` | `events.h`, `event_loop.c`, `accel.h` |
| Notification chimes on boards with no motor | `33e10d0dd`, `f71eb634e`, `f2943c2d6` | `vibes`, `notification_window.c`, `vibe_patterns.c` |
| Battery: fuel gauge level, rest window, 1% steps, history in flash, 100% point | `62cef1dd2`, `9d0f55ce2`, `3305f9105`, `cc0b0aa26`, `f7946ff19` | `services/battery/*`, `bluetooth/battery_level.c` |
| Legacy app scaling: Smooth, Native fit, rounded-corner fit, separate watch-face mode, taps mapped through the frame | `9627357fd`, `3f9a3928e`, `4e46f8a2a`, `cfb4b62db`, `6d8d45ab1`, `51fa0d1fc` | `compositor*`, `pebble_process_md.c`, `touch.c`, `touch_service.c`, `prefs`, `settings/display.c` |
| Touch navigation on a watch with no buttons | `8e7a66826` | `recognizer/*`, `touch*`, `modal_manager.c`, `watchface.c`, `app_state.c`, `prefs` |
| Streamed PNG resources, screen-sized circular bitmaps | `51cae6911` | `gbitmap*.c`, and the `upng` submodule now points at our fork |

The scaling, touch navigation and battery series are features, not fixes:
open a discussion with the maintainers before sending them.

### 3. Ask upstream for out-of-tree boards, SoCs and drivers

The build finds boards at `${PBL_BASE}/boards/<name>` and each driver class
lists its drivers in its own `Kconfig` and `CMakeLists.txt`. That is why
adding a SoC touches about 40 upstream files, one or two lines each. Zephyr
solves this with `BOARD_ROOT`, `SOC_ROOT` and extra modules, which add
directories to search from outside the tree. Proposing the same upstream
would let RippleOS keep its SoCs, boards and drivers in their own directory
and remove all of group 2's registration lines. Until then they stay, but in
one commit, so a conflict there is a single place to fix.

### 4. Remove or isolate what is RISC-V specific

| Edit | Where | Action |
| --- | --- | --- |
| Bring-up skips: backlight press emulation, worker and communication start, resource CRC check, file watching | `event_loop.c`, `resource_storage.c`, `resource_impl.def` | Retest without them; most were for a FreeRTOS-era port and may no longer be needed |
| Board identity (present as robert, getafix, Chalk, Basalt), serials, partitions, firmware metadata | `mfg_serials.c`, `firmware_metadata.h`, `platform.h`, `partitions.h` | Kconfig values set in the board's defconfig |
| Reset reasons, boot bits, RTC registers, fault handling | `reboot_reason.c`, `bootbits.c`, `rtc_registers.h`, `fault_handling.c` | SoC hooks (weak functions or a device), so the shared files keep no ESP32 branches |
| C3: weather falls back to the first stored location | `weather_service.c` | Check whether the phone now sends the order; if so drop, else make it generic |
| C3: GC9A01 full repaints | `compositor_display.c` | Move into the C3 display driver |
| App and legacy stack sizes | `app_manager.c` | Goes away with Samsa; otherwise a Kconfig value |
| Toolchain, libc and linker support for RV32 | `cmake/modules/*.cmake`, `kernel-ram.ld`, `tools/cmake/firmware.py` | Part of the RISC-V architecture series for upstream |

### 5. Fork-only, kept on top

- `README.md`, `docs/rippleos/`, the changelog and release notes in
  `docs/esp32c3-*.md`.
- The `CONFIG_OS_NAME` and `CONFIG_OS_LEGAL_URL` values in the board
  defconfigs.
- `.gitmodules` entries for our `upng` and `esp-hal` forks, until those
  changes are taken by their upstreams.
- The `AGENTS.md` additions: move them to `docs/development/riscv/` so
  upstream's file stays untouched.

## Stack order for the next rebase

1. Fixes and features headed upstream (group 2), one commit each, so they
   drop out as they merge.
2. RISC-V architecture: kernel/arch, toolchain, linker.
3. SoCs (ESP32-C3, ESP32-C6, QEMU virt), with their registration lines.
4. Drivers, one commit per class.
5. Boards.
6. ARM app runtime: our interpreter until Samsa replaces it.
7. Fork-only (group 5).

The `port: build on upstream vX` commits are folded into the commit each fix
belongs to. `git rerere` is on in the main checkout, so a conflict resolved
once is replayed on the next rebase.
