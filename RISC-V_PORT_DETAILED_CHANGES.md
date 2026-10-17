# PebbleOS RISC-V Port — Detailed File Changes & ESP32-C3 Guide

## Table of Contents
1. [New Files Created](#new-files-created)
2. [Modified Files](#modified-files)
3. [ESP32-C3 Porting Guide](#esp32-c3-porting-guide)

---

## New Files Created

### Board Definition: `boards/qemu_riscv/`

**`Kconfig`** — Declares `BOARD_QEMU_RISCV` config symbol.
- Why: Every PebbleOS board needs a Kconfig to be selectable via `./pbl configure --board`.

**`Kconfig.defconfig`** — Sets QEMU machine name to `"virt"`.
- Why: Tells the build system which QEMU machine type to use.

**`defconfig`** — Enables all hardware features for our board.
- Why: Selects `CONFIG_SOC_RISCV=y`, `CONFIG_RISCV32=y`, `CONFIG_PLATFORM_RISCV_QEMU=y`, and enables UART, display, flash, battery, RTC, GPIO, etc.
- ESP32-C3: Would have different features (WiFi, BLE, different flash config).

---

### SoC Layer: `soc/riscv/`

**`init.c`** — SoC early initialization.
- Sets `SystemCoreClock = 10000000` (10 MHz for QEMU virt).
- `soc_early_init()` is empty — QEMU needs no early hardware setup.
- ESP32-C3: Would configure PLL, clock tree, power management. SystemCoreClock = 160000000 (160 MHz).

**`freertos.c`** — FreeRTOS platform hooks.
- `vPortSuppressTicksAndSleep()` — uses `wfi` instruction for idle sleep.
- `vPortInCritical()` — stub returning false.
- `watchdog_clear_reset_flag()` — stub.
- `vTaskAllocateMPURegions()` — stub (no MPU on RISC-V QEMU).
- Various voice_window stubs.
- Why: PebbleOS expects these symbols; ARM versions use ARM-specific instructions.
- ESP32-C3: Would implement actual sleep modes, PMP (Physical Memory Protection) instead of MPU.

**`wscript_build`** — Compiles init.c and freertos.c into `soc` library.

**`Kconfig.defconfig`** — SoC-level Kconfig defaults (BT firmware selection).

---

### Startup: `src/fw/startup/startup_qemu_riscv.c`

The RISC-V boot code, equivalent to ARM's `startup_cortex_m.c`.

**What it does:**
1. `_start()` — Placed in `.isr_vector` section at 0x80000000. Written in inline assembly:
   - Sets stack pointer to `_estack`
   - Calls `prv_startup()`
2. `prv_startup()` — C function:
   - Copies `.data` section from flash to RAM
   - Zeros `.bss` section
   - Sets `mtvec` CSR to `TIMER_CMP_INT` (FreeRTOS trap handler)
   - Calls `main()`

**Key differences from ARM:**
- ARM uses `Reset_Handler` with `msr msplim, r0` for stack limit protection
- RISC-V uses `la sp, _estack` and `csrw mtvec` for trap vector

**ESP32-C3:** Would need different startup — ESP32-C3 has its own bootloader that jumps to app entry. No need for .data/.bss copy (ROM bootloader handles it). mtvec setup similar.

---

### Board File: `src/fw/board/boards/board_qemu_riscv.c`

Copied from `board_qemu_flint.c` with one key change:
- UART base address changed from `QEMU_UART2_BASE` (0x40002000) to `0x10000000` (RISC-V virt 16550 UART).
- Display, audio, mic, buttons use PebbleOS custom QEMU addresses (non-functional on virt machine but compile).

**ESP32-C3:** Would define ESP32 UART0 address, SPI display connection, GPIO button pins, etc.

---

### Drivers

**`src/fw/drivers/uart/qemu_riscv.c`** — 16550 UART driver.
- Why: QEMU virt machine has a standard 16550 UART at 0x10000000. PebbleOS's custom QEMU UART driver talks to a non-standard `pebble-simple-uart` device that doesn't exist on RISC-V virt.
- Key registers: THR (offset 0), LSR (offset 5), LSR_THRE bit for TX ready.
- ESP32-C3: Would use ESP32's UART peripheral registers at `0x60000000`.

**`src/fw/drivers/qemu/qemu_display_riscv.c`** — ramfb display driver.
- Why: RISC-V QEMU virt doesn't have PebbleOS's custom display device. Uses QEMU's `ramfb` device instead.
- How: Scans fw_cfg file directory to find `etc/ramfb`, configures it via DMA write with framebuffer address/format/size, then writes pixels directly to RAM.
- Format: 144x168 XRGB8888 (32-bit per pixel).
- Also contains hardcoded boot screen drawing in `display_init()`.
- ESP32-C3: Would use SPI-connected e-paper or LCD display. Completely different driver — SPI transactions, display controller commands.

**`src/fw/drivers/qemu/qemu_rtc_riscv.c`** — RTC via CLINT mtime.
- Why: PebbleOS's QEMU RTC driver reads from custom `pebble-rtc` device at 0x40005000 which doesn't exist on virt. RISC-V virt has mtime counter at 0x0200BFF8.
- Provides: `rtc_get_time()`, `rtc_get_time_ms()`, `rtc_get_ticks()`, `rtc_set_time()`, timezone stubs.
- Uses mtime (10 MHz) with a base timestamp to derive wall-clock time.
- ESP32-C3: Would use ESP32's RTC hardware, or external RTC chip.

**`src/fw/drivers/mpu/mpu_riscv.c`** — MPU stubs.
- Why: ARM Cortex-M has MPU for memory protection. RISC-V QEMU virt has no PMP configured. All functions are no-ops.
- ESP32-C3: Could implement PMP (Physical Memory Protection) if available.

---

### MCU Abstraction: `lib/os/mcu/`

**`cache_riscv.c`** — Cache stubs (icache_enable, dcache_flush, etc.).
- Why: ARM Cortex-M7 has I/D cache. RISC-V QEMU virt has no cache controller.
- ESP32-C3: Has instruction cache, would need real implementation.

**`interrupts_riscv.c`** — Interrupt state helpers.
- `mcu_state_are_interrupts_enabled()` — reads mstatus MIE bit.
- `mcu_state_disable_interrupts()` — clears MIE, returns old state.
- `mcu_state_restore_interrupts()` — restores MIE.
- ESP32-C3: Same CSR access, identical implementation.

**`fpu_riscv.c`** — FPU stub (`fpu_init()` = no-op).
- Why: rv32imac has no FPU. ESP32-C3 also has no FPU.

**`privilege_riscv.c`** — Privilege mode stubs.
- Always returns `true` for `mcu_state_is_privileged()` — everything runs in M-mode.
- ESP32-C3: Same approach unless using U-mode for apps.

---

### CMSIS Compatibility: `third_party/cmsis_core/`

**`riscv_compat.h`** — The heart of the port. Maps ARM CMSIS intrinsics to RISC-V:

| ARM Intrinsic | RISC-V Equivalent |
|---|---|
| `__DSB()` | `fence` instruction |
| `__ISB()` | `fence.i` instruction |
| `__WFI()` | `wfi` instruction |
| `__disable_irq()` | `csrc mstatus, 8` |
| `__enable_irq()` | `csrs mstatus, 8` |
| `__set_BASEPRI()` | no-op (no BASEPRI on RISC-V) |
| `SCB->VTOR` | stub struct |
| `NVIC_SetPriority()` | no-op (RISC-V uses PLIC, not NVIC) |
| `NVIC_EnableIRQ()` | no-op |
| `NVIC_SystemReset()` | writes to QEMU test finisher at 0x100000 |

Also provides stub structures for: SCB, NVIC, MPU, DWT, CoreDebug.
Defines IRQn enums for QEMU devices.

**`riscv_compat.c`** — Instantiates the stub structures.

**ESP32-C3:** Would keep most of these but implement PLIC-based interrupt control instead of no-ops.

---

### Toolchain: `tools/waf/pebble_riscv_gcc.py`

Configures the RISC-V GCC toolchain for WAF build system:
- Cross-compile prefix: `riscv64-unknown-elf-`
- Architecture flags: `-march=rv32imac_zicsr_zifencei -mabi=ilp32`
- Additional flags: `-fshort-enums` (ARM compatibility), `-ffreestanding`
- No FPU flags (soft-float only)

**ESP32-C3:** Same toolchain, but `-march=rv32imc` (no A extension on ESP32-C3).

---

### SDK Platform: `tools/pebble_sdk_platform.py`

Added `riscv_qemu_platform` definition:
- Name: `riscv_qemu`
- Display: 144x168, BW, rectangular
- Max app binary: 64K, max app memory: 64K

---

## Modified Files

### Build System

**`wscript`** (main build script):
- Added `CONFIG_SOC_RISCV` → loads `pebble_riscv_gcc.py` toolchain
- Added `PLATFORM_RISCV_QEMU` → sets platform name, SDK version
- Set flash origin to `0x80000000` for RISC-V (vs 0x00000000 for ARM QEMU)
- Set RAM at `0x80800000`, 512KB
- Added `cmsis_core_riscv` to link libraries
- Added APP_RAM size mappings for RISC-V

**`Kconfig`**:
- Added `PLATFORM_RISCV_QEMU` to SDK platform choice
- Added `PLATFORM_RISCV_QEMU` defaults for all APP_RAM size configs

**`soc/Kconfig`**:
- Added `SOC_RISCV` SoC choice
- Added `RISCV` derived config
- Added `RISCV32` CPU core choice
- Extended `QEMU` alias to include `SOC_RISCV`

**`soc/wscript_build`**:
- Added `SOC_RISCV → recurse("riscv")` before QEMU ARM check

---

### Firmware Source (conditional `#ifdef CONFIG_RISCV` changes)

**`src/fw/main.c`**:
- Added `rv_puts()` debug function and `RV_DBG()` macro for serial debug
- Replaced `print_splash_screen()` with direct UART output for RISC-V
- Skipped `SCB->VTOR` and `NVIC_SetPriorityGrouping` (ARM-only)
- Skip `boot_splash_start` for RISC-V (conflicts with watchface)
- Skip hardware-dependent inits: `init_drivers`, `clock_init`, `regular_timer_init`, `task_watchdog`, `debug_init`, `services_early_init`, `resource_init`, `system_resource_init`
- Keep working inits: `kernel_applib_init`, `system_task_init`, `events_init`, `new_timer_service_init`, `display_init`
- Added custom watchface rendering loop for RISC-V (draws time from RTC)

**`src/fw/vector_table.c`**:
- Added `#if defined(CONFIG_RISCV)` to skip ARM vector table and IRQ definitions
- RISC-V uses trap handler via `mtvec` CSR instead

**`src/fw/syscall/syscall_internal.h`**:
- Added RISC-V `DEFINE_SYSCALL` macro using `ecall` instead of ARM `svc 2`
- RISC-V version: `addi sp, sp, -4; sw ra, 0(sp); call skip_privilege; ecall; j __funcname`

**`src/fw/syscall/syscall_internal.c`**:
- Added complete RISC-V simplified syscall implementation (no privilege separation)
- Everything runs in M-mode on RISC-V QEMU
- Stubs for `syscall_failed`, `syscall_assert_userspace_buffer`, `mcu_call_unprivileged`

**`src/fw/syscall/syscall.c`**:
- `sys_test`: Replaced ARM `mrs ipsr` with constant 0 for RISC-V

**`src/fw/kernel/pbl_malloc.c`**:
- Replaced all `register uintptr_t lr __asm("lr")` with `__builtin_return_address(0)`
- Why: ARM `lr` register name doesn't exist on RISC-V

**`src/fw/kernel/fault_handling.c`**:
- Wrapped `MemManage_Handler`, `BusFault_Handler`, `UsageFault_Handler` in `#if defined(CONFIG_RISCV)` guards
- RISC-V versions call the C handler directly without ARM inline assembly

**`src/fw/kernel/core_dump.c`**:
- Wrapped `NMI_Handler` ARM assembly in `#if defined(CONFIG_RISCV)` guard
- RISC-V version calls `core_dump_handler_c()` directly

**`src/fw/kernel/pebble_tasks.c`**:
- Uses `xTaskCreate` instead of `xTaskCreateRestricted` for RISC-V (no MPU)

**`src/fw/hardfault_handler.c`**:
- Wrapped ARM assembly in `HardFault_Handler` with RISC-V guard

**`src/fw/comm/bt_lock.c`**:
- Replaced ARM `lr` register access with `__builtin_return_address(0)`

**`src/fw/system/passert.c`**:
- Same `lr` → `__builtin_return_address(0)` fix

**`src/fw/debug/flash_logging.c`**:
- Added `CONFIG_BOARD_QEMU_RISCV` to platform check

---

### Board/Platform Headers

**`src/fw/applib/platform.h`** — Added `CONFIG_PLATFORM_RISCV_QEMU` mapping to `PlatformTypeFlint`
**`src/fw/board/board_definitions.h`** — Added `CONFIG_BOARD_QEMU_RISCV` → includes `board_qemu_flint.h`
**`src/fw/board/display.h`** — Added `CONFIG_BOARD_QEMU_RISCV` → includes `display_qemu_flint.h`
**`src/fw/board/splash.h`** — Added `CONFIG_BOARD_QEMU_RISCV` → includes `splash_obelix.xbm`
**`src/fw/drivers/otp.h`** — Added `CONFIG_BOARD_QEMU_RISCV` to OTP slot enum guard
**`src/fw/services/battery/voltage/battery_curve.c`** — Added `CONFIG_BOARD_QEMU_RISCV` to battery curve guard

---

### FreeRTOS

**`third_party/freertos/FreeRTOSConfig.h`**:
- Added `configTICK_CLOCK_HZ = 10000000` for RISC-V
- Changed `configASSERT` to simple `while(1)` for RISC-V (avoids ARM-specific crash handling)
- Changed `configCHECK_CALL_SAFETY = 0` for RISC-V
- Added `traceISR_EXIT_TO_SCHEDULER` and `traceISR_EXIT` stub macros

**`third_party/freertos/wscript_build`**:
- Added `RISC-V` port name selection for `CONFIG_RISCV32`
- Fixed `GCC_RISC-V` → `GCC_RISC_V` (hyphen invalid in C macro)
- Added `.S` assembly file compilation for RISC-V port

**FreeRTOS RISC-V Port** (`third_party/freertos/FreeRTOS-Kernel/.../portable/GCC/RISC-V/`):
- Replaced upstream FreeRTOS RISC-V port with simpler QEMU_FreeRTOS port (Technolution B.V.)
- **`portASM.S`**: Simple 32-word context save/restore, `mret`-based task switching, `vPortYield` as function call (not ecall), `TIMER_CMP_INT` trap handler. Added mtimecmp update in `portRESTORE_CONTEXT` to prevent immediate timer interrupt on mret.
- **`port.c`**: CLINT timer setup at 0x0200bff8/0x02004000, safe 64-bit mtimecmp writes, `pxPortInitialiseStack` for 32-word frame
- **`portmacro.h`**: Complete rewrite with PebbleOS compatibility (portYIELD as vPortYield, portBYTE_ALIGNMENT=4, PebbleOS types: xPORT_TASK_INFO, xCANONICAL_REG, portIN_CRITICAL, etc.)
- Old upstream port backed up to `RISC-V_backup/`

**`third_party/freertos/.../include/portable.h`**:
- Added `portBYTE_ALIGNMENT == 16` mask (0x000f) for upstream port compatibility

---

### CMSIS & Tooling

**`third_party/cmsis_core/cmsis_core.h`**:
- Added `#if defined(CONFIG_RISCV) → #include "riscv_compat.h"` before ARM headers

**`third_party/cmsis_core/wscript_build`**:
- For RISC-V: exports only `.` include path (not ARM CMSIS headers), compiles `riscv_compat.c`

**`tools/waf/objcopy.py`**:
- Uses `riscv64-unknown-elf-objcopy` instead of `arm-none-eabi-objcopy` for RISC-V

---

## ESP32-C3 Porting Guide

### What stays the same from QEMU RISC-V port
Everything above the HAL (Hardware Abstraction Layer) is already ported:
- All `#ifdef CONFIG_RISCV` guards in kernel, syscalls, fault handling
- CMSIS compatibility layer (`riscv_compat.h`)
- FreeRTOS RISC-V port (portASM.S, port.c, portmacro.h)
- Build system (pebble_riscv_gcc.py, Kconfig, wscript)
- MCU abstractions (interrupts_riscv.c, privilege_riscv.c, cache_riscv.c)
- Syscall system (DEFINE_SYSCALL with ecall)

### What changes for ESP32-C3

#### 1. New Board: `boards/esp32c3/`

```
boards/esp32c3/
  Kconfig          — CONFIG_BOARD_ESP32C3
  Kconfig.defconfig — machine type, features
  defconfig         — CONFIG_SOC_RISCV=y, CONFIG_RISCV32=y, ESP-specific configs
```

Features to enable: UART, SPI, display, flash, BLE, GPIO, RTC.

#### 2. New SoC: `soc/esp32c3/`

```
soc/esp32c3/
  init.c           — Clock/PLL init, GPIO mux setup, power config
  freertos.c       — ESP32 FreeRTOS hooks (deep sleep, etc.)
  wscript_build
  Kconfig.defconfig
```

**`init.c`** key changes:
```c
uint32_t SystemCoreClock = 160000000;  // 160 MHz

void soc_early_init(void) {
  // Configure PLL to 160 MHz
  // Set up GPIO matrix
  // Initialize flash controller
  // Set up interrupt controller (PLIC)
}
```

#### 3. Startup: `src/fw/startup/startup_esp32c3.c`

ESP32-C3 uses its own bootloader, so startup is simpler:
```c
void app_main(void) {
  // ESP-IDF entry point
  // Set up mtvec for FreeRTOS
  // Call PebbleOS main()
}
```

Or bare-metal:
```c
SECTION(".isr_vector") _start(void) {
  // Set up stack
  // Init SRAM (no external flash copy needed — XIP from flash)
  // Set up mtvec
  // Call main()
}
```

#### 4. Drivers to Create

| Driver | QEMU Address | ESP32-C3 Address | Notes |
|--------|-------------|------------------|-------|
| UART | 0x10000000 (16550) | 0x60000000 (ESP UART) | Different register layout |
| Display | ramfb (fw_cfg) | SPI + display controller | Completely new — SPI transactions to e-paper/LCD |
| RTC | 0x0200BFF8 (CLINT) | RTC_CNTL registers | ESP32 has dedicated RTC hardware |
| Flash | QEMU flash device | SPI flash via cache | ESP32 XIP from flash |
| GPIO | N/A | 0x60004000 (GPIO) | Button input, LED output |
| BLE | Stub | ESP32 BLE stack | Major driver — use ESP-IDF BLE |
| Battery | Stub | ADC reading | Simple ADC driver |
| Backlight | Stub | PWM output | LEDC peripheral |

**Display driver** is the biggest new work — options:
- **SPI e-paper** (like original Pebble) — SHARP LS013B7DH01 or similar
- **SPI LCD** (IPS, TFT) — ST7789, GC9A01, etc.
- **I2C OLED** — SSD1306 (128x64, too small but easy to prototype)

Recommended: **ST7789 SPI LCD** (240x240 round or 240x280 rect, cheap, fast, good color)

#### 5. Memory Layout Changes

```
# ESP32-C3 memory map
Flash:    0x42000000 (XIP, up to 4MB)
IRAM:     0x40380000 (400KB instruction RAM)
DRAM:     0x3FC80000 (400KB data RAM)
RTC_RAM:  0x50000000 (8KB, survives deep sleep)
```

Update `wscript`:
```python
elif bld.env.CONFIG_PLATFORM_ESP32C3:
    flash_origin = 0x42000000
    total_ram = (0x3FC80000, 400 * 1024)
```

#### 6. Linker Script

Need new `esp32c3_flash_fw.ld.template`:
```ld
MEMORY {
  IRAM  (rwx) : ORIGIN = 0x40380000, LENGTH = 400K
  DRAM  (rw)  : ORIGIN = 0x3FC80000, LENGTH = 400K  
  FLASH (rx)  : ORIGIN = 0x42000000, LENGTH = 4M
}
```

#### 7. FreeRTOS Timer

ESP32-C3 uses SYSTIMER instead of CLINT:
```c
// In port.c
volatile uint32_t* mtime = (volatile uint32_t*)0x600230A0;   // SYSTIMER
volatile uint32_t* timecmp = (volatile uint32_t*)0x600230B0;  // SYSTIMER_TARGET
```

Or use ESP-IDF's HAL for timer setup.

#### 8. Toolchain

Same xPack toolchain works, but change architecture flag:
```python
# In pebble_riscv_gcc.py (or new pebble_esp32c3_gcc.py)
"-march=rv32imc",   # No 'A' extension on ESP32-C3
"-mabi=ilp32",
```

#### 9. Build Integration Options

**Option A: Bare metal** (like current QEMU port)
- Full control, smallest binary
- Must handle flash mapping, cache config manually

**Option B: ESP-IDF component**
- Use ESP-IDF for HAL (UART, SPI, BLE, flash, etc.)
- PebbleOS runs as a FreeRTOS task within ESP-IDF
- Easier BLE integration
- Recommended approach

#### 10. Summary: Effort Estimation

| Task | Effort | Complexity |
|------|--------|-----------|
| Board/SoC definitions | Low | Config files |
| Startup code | Low | ESP32 bootloader handles most |
| UART driver | Low | Register map change |
| SPI display driver | Medium | New protocol, depends on display |
| RTC driver | Low | Different register addresses |
| Flash driver | Medium | ESP32 flash API |
| GPIO/buttons | Low | Pin configuration |
| BLE stack | High | Use ESP-IDF BLE |
| Battery/ADC | Low | ADC reading |
| Power management | Medium | Deep sleep integration |
| **Total** | **~2-4 weeks** | For a working prototype |

The QEMU RISC-V port proved the entire OS can run on RISC-V. For ESP32-C3, most work is swapping virtual hardware addresses for real ones.
