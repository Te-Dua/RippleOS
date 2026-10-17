# PebbleOS RISC-V Port — Status & Technical Notes

## CURRENT STATUS: WORKING WATCHFACE ON RISC-V QEMU

PebbleOS boots, initializes FreeRTOS with full multi-tasking, and displays a
live clock watchface on `qemu-system-riscv32 -M virt` via ramfb display.

## Branch: `riscv`

## What Was Accomplished

### From Zero to Running OS
- Started from understanding ISA, ARM vs RISC-V, memory-mapped I/O
- Built bare-metal "Hello World" for both ARM and RISC-V on QEMU
- Ported PebbleOS (1616 source files) from ARM Cortex-M to RISC-V
- OS boots, initializes, and partially runs on `qemu-system-riscv32 -M virt`

### Files Created
```
boards/qemu_riscv/              — Board definition (Kconfig, defconfig)
soc/riscv/                      — SoC layer (init.c, freertos.c)
src/fw/startup/startup_qemu_riscv.c  — RISC-V boot code
src/fw/drivers/qemu/qemu_display_riscv.c — ramfb display driver
src/fw/drivers/qemu/qemu_rtc_riscv.c    — RTC via CLINT mtime
src/fw/drivers/uart/qemu_riscv.c        — 16550 UART driver
src/fw/drivers/mpu/mpu_riscv.c          — MPU stubs
lib/os/mcu/cache_riscv.c               — Cache stubs
lib/os/mcu/interrupts_riscv.c          — Interrupt helpers
lib/os/mcu/fpu_riscv.c                 — FPU stubs
lib/os/mcu/privilege_riscv.c           — Privilege stubs
third_party/cmsis_core/riscv_compat.h  — ARM CMSIS → RISC-V shim
third_party/cmsis_core/riscv_compat.c  — Stub instances
tools/waf/pebble_riscv_gcc.py          — RISC-V GCC toolchain config
```

### Files Modified (key ones)
```
Kconfig                    — Added PLATFORM_RISCV_QEMU, APP_RAM sizes
soc/Kconfig                — Added SOC_RISCV, RISCV32 core
soc/wscript_build          — Route to soc/riscv/
wscript                    — Platform config, memory layout, toolchain, link
src/fw/main.c              — RISC-V debug prints, conditional inits
src/fw/vector_table.c      — RISC-V guard (no ARM vector table)
src/fw/syscall/syscall_internal.h — RISC-V DEFINE_SYSCALL (ecall vs svc)
src/fw/syscall/syscall_internal.c — RISC-V simplified syscalls
src/fw/hardfault_handler.c — RISC-V guards for ARM asm
src/fw/kernel/fault_handling.c — RISC-V guards
src/fw/kernel/pbl_malloc.c — __builtin_return_address instead of ARM lr
src/fw/kernel/core_dump.c  — RISC-V guards for ARM asm
src/fw/kernel/pebble_tasks.c — xTaskCreate instead of xTaskCreateRestricted
src/fw/comm/bt_lock.c      — __builtin_return_address
src/fw/system/passert.c    — __builtin_return_address
src/fw/applib/platform.h   — Added RISCV_QEMU platform type
src/fw/board/display.h     — Added qemu_riscv display
src/fw/board/board_definitions.h — Added qemu_riscv board
src/fw/board/splash.h      — Added qemu_riscv splash
src/fw/board/boards/board_qemu_riscv.c — UART at 0x10000000
src/fw/drivers/otp.h       — Added qemu_riscv
src/fw/drivers/wscript_build — RISC-V MPU, driver routing
src/fw/drivers/display/wscript_build — RISC-V display driver
src/fw/drivers/uart/wscript_build — RISC-V UART driver
src/fw/drivers/rtc/wscript_build — RISC-V RTC driver
src/fw/debug/flash_logging.c — Added qemu_riscv
src/fw/services/battery/voltage/battery_curve.c — Added qemu_riscv
third_party/cmsis_core/cmsis_core.h — RISC-V compat header route
third_party/cmsis_core/wscript_build — RISC-V objects
third_party/freertos/FreeRTOSConfig.h — RISC-V timer config, asserts
third_party/freertos/wscript_build — RISC-V port selection
third_party/freertos/FreeRTOS-Kernel/.../portable.h — portBYTE_ALIGNMENT=16
tools/pebble_sdk_platform.py — riscv_qemu_platform definition
tools/waf/objcopy.py — RISC-V objcopy
resources/common/qemu_riscv → symlink to qemu_flint
resources/normal/qemu_riscv → symlink to qemu_flint
```

## Current State

### What Works
- **Build**: `./pbl configure --board qemu_riscv && ./pbl build` — 1616 files compile + link
- **Boot**: `_start` → `prv_startup` → copies .data, zeros .bss → `main()`
- **Kernel init**: heap, UART (16550), RTC (CLINT mtime), memory layout
- **Display**: ramfb framebuffer driver renders to QEMU window via fw_cfg DMA
- **Boot splash**: PebbleOS boot animation renders on display
- **FreeRTOS tasks created**: KernelMain + Idle task created successfully
- **Timer interrupts**: CLINT timer fires at ~1024 Hz
- **Context switching (partial)**: Timer handler saves/restores context + calls xTaskIncrementTick

### FreeRTOS Scheduler — FIXED
**Root cause was:** Timer interrupt firing immediately during `mret`, corrupting initial task context.

**Fix:** Replaced upstream FreeRTOS RISC-V port with simpler QEMU_FreeRTOS port (Technolution B.V.), plus pushing `mtimecmp` ahead after `vPortSetupTimer` to prevent immediate timer interrupt during first `mret`. Also fixed 64-bit CLINT register access (write high=0xFFFFFFFF first to prevent spurious match).

### Remaining Limitations

The `mret` instruction should jump to `mepc` which should contain the task function address.
But the system resets (jumps to 0x1000) instead of jumping to `main_task`.

Two FreeRTOS RISC-V ports were tried:
1. **Upstream FreeRTOS RISC-V port** (from FreeRTOS-Kernel repo) — complex, uses portContext.h macros, chip_specific_extensions. Stack frame mismatched with PebbleOS FreeRTOS fork.
2. **QEMU_FreeRTOS port** (from ~/Downloads/QEMU_FreeRTOS) — simpler, proven working. Backed up old port to `RISC-V_backup/`. Currently installed but `mret` still goes to wrong address.

### Root Cause Analysis
The `pxPortInitialiseStack` stores task entry (pxCode) at slot 31 of a 32-word stack frame. `portRESTORE_CONTEXT` loads mepc from `31 * 4(sp)`. Both should match. But `mret` jumps to 0x1000 (reset vector) instead.

**Theories to investigate next:**
1. `pxCurrentTCB->pxTopOfStack` might point to wrong memory after `vTaskStartScheduler` creates idle task
2. The heap-allocated stack might get corrupted between `pxPortInitialiseStack` and `xPortStartScheduler`
3. `mret` behavior on QEMU when not entered via trap — may need to enter via a software trap first
4. Stack alignment issue — the new port uses `portBYTE_ALIGNMENT=4` but kernel_malloc might return differently aligned memory

### What Was Proven Working (with C bypass)
When bypassing `xPortStartFirstTask` with a direct C function call, the full OS init works:
```
kernel_applib_init       ✓ (mutex creation works)
system_task_init         ✓ (FreeRTOS task creation works)  
events_init              ✓
new_timer_service_init   ✓
regular_timer_init       ✓ (needs ecall/portYIELD for context switch)
task_watchdog_init       ✓
display_init             ✓ (ramfb renders)
compositor_init          ✓
kernel_ui_init           ✓
```

The `ecall` handler for `portYIELD` was fixed by advancing `mepc+4` in the saved context and calling `vTaskSwitchContext`. Context switches via `portYIELD` work.

## How to Build & Run

```bash
# Setup
export PATH=<path-to-riscv-toolchain>/bin:$PATH

# Build
cd <path-to-PebbleOS>
git checkout riscv
./pbl configure --board qemu_riscv
./pbl build

# Run (serial only)
qemu-system-riscv32 -M virt -bios none -nographic -kernel build/pebbleos.elf

# Run (with display)
qemu-system-riscv32 -M virt -bios none -device ramfb -kernel build/pebbleos.elf -serial stdio
# Press Ctrl+A then X to exit
```

## Toolchain
- **Compiler**: riscv-none-elf-gcc 15.2.0 (xPack) via symlinks on `PATH`
- **Architecture**: `-march=rv32imac_zicsr_zifencei -mabi=ilp32`
- **QEMU**: qemu-system-riscv32 11.0.2, machine `virt`

## Architecture Decisions

### Memory Layout
```
0x80000000  Flash/Code (firmware)     — 4MB
0x80800000  RAM (kernel + app)        — 512KB
  Kernel RAM: heap, stacks, BSS
  App RAM: above kernel
  Worker RAM: above app
```

### Display: ramfb
- Uses QEMU's `fw_cfg` MMIO at `0x10100000` to configure framebuffer
- Finds `etc/ramfb` file selector via fw_cfg directory scan
- Writes ramfb_cfg struct (addr, fourcc=XRGB8888, 144x168) via DMA
- Direct pixel writes to RAM buffer → QEMU renders in window

### UART: 16550
- QEMU virt machine UART0 at `0x10000000`
- Standard 16550 compatible (THR at offset 0, LSR at offset 5)

### RTC: CLINT mtime
- Uses RISC-V CLINT mtime register at `0x0200BFF8`
- 10 MHz timebase
- Provides rtc_get_time(), rtc_get_ticks(), rtc_get_time_ms()

### FreeRTOS Port
Currently using the simpler QEMU_FreeRTOS port (from ~/Downloads/QEMU_FreeRTOS):
- `portYIELD()` = function call to `vPortYield` (not ecall)
- `TIMER_CMP_INT` = trap handler for timer interrupts
- `portRESTORE_CONTEXT` uses `mret` to jump to task
- 32-word stack frame: 31 registers + mepc at slot 31
- Old upstream port backed up to `RISC-V_backup/`

### CMSIS Compatibility
`riscv_compat.h` provides:
- `__DSB/__ISB/__WFI` → fence/fence.i/wfi
- `__disable_irq/__enable_irq` → csrc/csrs mstatus
- `SCB/NVIC/MPU/DWT/CoreDebug` → stub structs
- `NVIC_SetPriority/EnableIRQ/etc` → no-ops
- IRQn enum for QEMU devices

### Syscalls
ARM `svc 2` → RISC-V `ecall`. No privilege separation on RISC-V QEMU (everything runs in M-mode). `DEFINE_SYSCALL` macro has `#if CONFIG_RISCV` path.

## Next Steps (Priority Order)

1. **Fix `xPortStartFirstTask` / `mret`** — Debug why mepc gets wrong value. Try:
   - Add debug print in portRESTORE_CONTEXT to print mepc before mret
   - Verify pxCurrentTCB->pxTopOfStack[31] contains pxCode after task creation
   - Try setting mepc manually before mret in xPortStartScheduler
   - Consider using `ret` instead of `mret` if mret doesn't work without prior trap entry

2. **Re-enable all OS services** — Currently system_task_init, events_init, timers, watchdog, init_drivers, clock_init are conditionally skipped for RISC-V

3. **Display the actual PebbleOS UI** — Once scheduler works, compositor + kernel_ui_init → window manager → watchface renders to ramfb

4. **Button input** — Map keyboard or serial input to Pebble buttons

5. **Port to real RISC-V hardware** — ESP32-C3 or similar
