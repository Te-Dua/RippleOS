# ESP32-C6 port (Waveshare ESP32-C6-Touch-AMOLED-2.06)

Work in progress on `port/esp32c6-amoled`, branched from `release/2.3`. The
ESP32-C3 port is untouched: every C6 file and Kconfig symbol is parallel to its
C3 counterpart, never a rename of one, so `--board esp32c3` builds exactly as
it did before.

```
pbl configure --board esp32c6_amoled
pbl build
```

## Hardware

| | |
|---|---|
| SoC | ESP32-C6, RISC-V rv32imac, 160 MHz, 512 KiB HP SRAM, **no PSRAM** |
| Flash | 16 MiB, XIP-mapped at `0x42000000` |
| Panel | Chipone CO5300 AMOLED, 410x502, QSPI |
| Touch | FocalTech FT3168, I2C |
| PMU | X-Powers AXP2101 (charger + battery ADC) |
| IMU | QMI8658 6-axis (not yet wired) |
| RTC | PCF85063 (not used; the SoC's own RTC is) |
| Audio | I2S codec (stubbed) |
| Buttons | BOOT (GPIO9) = Select, PWR (AXP2101 PWRON) = Back |

Pin assignments come from the vendor repo's `docs/hardware.md`
(`waveshareteam/ESP32-C6-Touch-AMOLED-2.06`). The wiki page carries no pin
table.

| Function | GPIO |
|---|---|
| Panel QSPI SCLK / D0-D3 / CS / RST | 0 / 1,2,3,4 / 5 / 11 |
| Shared I2C SDA / SCL | 8 / 7 |
| FT3168 RST / INT | 10 / 15 |
| QMI8658 INT1 / INT2 | 16 / 17 |
| I2S MCLK / BCLK / ASDOUT / LRCK / DSDIN / PA en | 19 / 20 / 21 / 22 / 23 / 6 |

One I2C bus carries four slaves — touch at 0x38, the PMU at 0x34, plus the IMU
and RTC — against the C3's one. A driver that holds the bus across a slow
transaction now stalls the others, which is why every exchange brackets itself
with `i2c_use()` / `i2c_release()`.

**Buttons.** BOOT is GPIO9, as in Waveshare's own firmware for this board (the
wiki's GPIO0 is the panel's SCLK). PWR is not a GPIO: it is the AXP2101's PWRON
input, and its edges latch in IRQ status 2 (`0x49`, bit 1 press, bit 0
release) once enabled in `0x41`. `drivers/esp32c6/button.c` polls both from one
20 ms timer -- BOOT every tick with a two-sample debounce, PWR every 100 ms, as
each read is a transaction on the bus touch shares -- and sends real down and
up events, so holds, long presses and repeats work, which touch's instant
press-and-release cannot do. The PMU's own long-press power-off is untouched.
Up and Down come from touch only.

## Display geometry: 205x251 doubled

The framebuffer is exactly half the panel in each axis and the display driver
expands every pixel into a 2x2 block.

A full 410x502 8-bit framebuffer is 205,820 bytes. Against 512 KiB of SRAM with
no PSRAM that leaves the kernel *less* room than the C3 has out of 400 KiB, and
the C3's kernel heap already peaks at 87%. Half in each axis is 51,455 bytes —
smaller than the C3's 240x240 — covers the whole panel, and being an exact 1:2
means no fractional row or column duplication, which is the artifact the C3's
Chalk upscale shows on text.

The platform is **rectangular**, which is the single biggest difference from the
C3 above the driver layer. `PBL_RECT` and `PBL_ROUND` swap, and with them every
path that reads them. In particular there is no `display_esp32c6.c`: the C3
ships two generated circle-mask tables in `g_gbitmap_data_row_infos`, and every
use of them — `framebuffer_get_line()`, `framebuffer_get_size_bytes()`,
`prv_circular_row_infos()` — sits behind `#if PBL_ROUND`. A rectangular panel
takes the `y * width` path and needs no table.

The board presents to the phone as **emery** (200x228). This is the first panel
in the tree whose geometry matches a stock platform, so an app is handed very
nearly its own screen and nothing is upscaled; the C3's dilemma of a round
240x240 with no stock platform near it does not arise. What is *not* proven is
the RAM: emery apps assume a 132 KiB segment and this board declares the C3's
93 KiB, so a large emery app can still be croaked mid-launch. The headroom to
close that exists on paper — 512 KiB against 400, and a smaller framebuffer —
but it has to be measured on hardware first.

## Display throughput

A frame is 251 rows, and each row is expanded into a 1640-byte panel line sent
twice. Measured over scrolling with SYSTIMER frame counters in the driver
(16 MHz ticks, read over JTAG; removed once the work was done -- they are in
the git history if a frame needs timing again):

| path | frame | fps |
|---|---|---|
| CPU FIFO, 40 MHz | 107 ms | 9 |
| CPU FIFO, 80 MHz, word-wise copy | 38 ms | 26 |
| GDMA, 40 MHz | 29 ms | 35 |
| GDMA, 80 MHz | 18 ms | 56 |

The wire floor at 80 MHz on four lanes is about 10 ms. The CPU path spent
4.3 us per 64-byte chunk on 16 APB writes to fill the buffer, against 1.6 us
of transfer, which is why GDMA is worth having here.

**SPI must not start before GDMA has data.** The first GDMA version showed a
white screen with one correct row. A test pattern of red, green and blue bars
made the failure exact: only the first transfer of a stream worked. That one
carries the command and address, 32 clocks on one lane, which gives GDMA about
a microsecond to fetch its descriptor and first bytes. Later transfers have no
such phase, so SPI starts shifting at once, finds the FIFO empty and sends idle
ones, and GDMA's data is left unread (the out FIFO reads back full after the
transfer ends). The driver waits for `GDMA_OUTFIFO_STATUS` to show data before
triggering SPI.

Things that look like causes and are not: GDMA bursts, chaining the two
descriptors, and the SPI clock all behaved the same either way. The `mcycle`
CSR is not implemented on these cores, so timing code that reads it traps;
use SYSTIMER as `delay_us()` does.

When debugging a display path, dump the framebuffer over JTAG and decode it
before touching the driver. A correct framebuffer with a wrong panel means the
fault is in the transfer, and that settled this in one step.

## Flash speed

The port boots directly, without ESP-IDF's second-stage bootloader, and that
bootloader is what normally configures the flash. Nothing else did, so the
flash ran at the ROM default: **20 MHz, single-bit reads** (`SPIMEM0 CLOCK =
0x30103`, no `FREAD_*` bits in `CTRL`). Everything executes XIP, so every
instruction-cache miss and every resource read waited on 20 Mbit/s.

`prv_flash_speedup()` in `startup_esp32c6.c` now applies the sequence IDF uses
for an app with no bootloader: `esp_rom_spiflash_config_readmode` with DIO,
`esp_rom_spiflash_config_clk` with divider 2, and the CS setup and hold bits.
That is 40 MHz dual-I/O, about 4x the bandwidth, and it is the standard `0xBB`
read, so it needs no change to the flash chip's status register. Quad mode
would be faster still but does, and this part (XMC, id `0x20` / `0x4018`) also
has an IDF startup flow of its own; DIO avoids all of it.

Things that are easy to get wrong:

- **It must not execute from the flash it is reconfiguring.** The routine is in
  IRAM, runs with interrupts off, and calls only ROM entry points and one
  register write. An instruction fetch from flash mid-change would be read with
  a half-updated mode. It needs the IRAM copy, so it runs right after it.
- **`esp_rom_spiflash_config_clk(div, spi)` needs two calls.** `spi` selects the
  controller: `0` is SPIMEM1 (the command interface, `0x60002000`) and `1` is
  SPIMEM0 (the cache controller, `0x60003000`). With only `(2, 0)` the command
  interface went to 40 MHz while the cache stayed at 20, which is exactly the
  part that matters and exactly what reading back `0x60003014` shows. Read both
  blocks back after changing anything here: both should read `CLOCK = 0x10001`.

How it was found, because it hid well. The launcher ran at about 8 fps while
Settings was smooth. A stopwatch around the launcher's glance drawing showed it
was 86% of each frame, but a stopwatch around `flash_impl_read_sync` showed
explicit data reads were only 4% of that. The rest looked like CPU time, 20 ms
per cell, far more than the work involved. A data-read stopwatch cannot see
instruction fetch, which is where the time was going. Per glance draw:

| | before | after |
|---|---|---|
| average | 20.1 ms | 5.5 ms |
| worst | 136 ms | 15 ms |
| per frame | 105 ms | 33 ms |

The first frames of an animation were 3x slower than the settled ones for the
same reason: they run cold code, and every cache miss was slow.

What is left in the launcher is real compute. A scroll moves every cell, so all
five redraw each frame: about 5 ms each plus 15 ms of display is roughly 41 ms,
just over the 33 ms animation target. Settings stays under it because its rows
are static. Closing the gap means caching each cell's pixels rather than
rebuilding and redrawing its text-node tree every frame, which is a change to
shared launcher code and costs about 10 KB per cell.

## Bluetooth: large packets stalled, then stopped

Apps and watchface syncs failed with `Put bytes failure` while the phone showed
"watchface failed to sync". The log was a loop of about 18 seconds:

```
ppogatt.c: Rolling back from (10, 7) to 7
ppogatt.c: Received retransmitted Ack for sn:6. Ignoring it.
ppogatt.c: Resetting because max timeouts reached...
```

**It was not an app problem.** The PPoGATT transport was failing, and the
settings sync that runs the moment a session opens killed the session, taking
the app transfer with it. A temporary trace in `prv_send_next_packets` and
`prv_handle_ack` showed the exact packet: sn 0 to 6 (payloads 5 to 159 bytes)
were acknowledged, and **sn 7, a 252-byte payload, never was**, every cycle. 252
plus the 1-byte PPoGATT header plus the 3-byte ATT header is the 256-byte MTU,
so the first full-MTU write was lost. The phone repeating its ack for sn 6 is a
receiver seeing later packets out of order. With the MTU lowered to 185 the same
thing happened in the other direction: the phone's sn 7 to 11 never arrived
while payloads up to 173 did.

**Cause, found later:** the esp-radio glue zeroed byte 1 of every outbound ACL
header (`send_hci` in `esp-radio/src/ble/npl.rs`, "makes it getting sent").
That byte holds the packet-boundary flags. NimBLE splits any L2CAP PDU larger
than the controller's 255-byte ACL buffer into a first fragment (`00`) and a
continuation (`01`); zeroing turned the continuation into a second "first", so
the phone got two broken PDUs and dropped both. A 252-byte payload is 256 bytes
of ATT plus 4 of L2CAP, 260 in all, the first size that splits. Every
retransmission split the same way, so the session wedged on that one packet
until PPoGATT reset it. The fix (esp-hal fork `25fca20`) rewrites only the
BR/EDR "first, flushable" value `10` and leaves `00` and `01` alone.

Dictation found it: a voice session streams continuously, and in the failing
capture it hit 1,762 send-buffer failures and three PPoGATT resets, ending in
"Timeout waiting for session result". After the fix the same session showed
none, with exactly one continuation fragment among 1,516 ACL packets. One is
enough to wedge the old code, which is also why the failure looked
intermittent: it needed a payload big enough to split.

Earlier, before the cause was known, the same build had failed five times and
then worked after a reset and reconnect. That fits too: whether anything
splits depends on what is sent.

If it comes back, the signature is `Rolling back from (N, 7)` within seconds of
a session opening. The useful tools are the per-packet trace described above
and logging the LE meta-events in the transport (data length change `0x07`, PHY
update `0x0C`, connection update `0x03`), which the host otherwise never
surfaces.

Separately, apps that do run can still misbehave: an interpreted app that drains
its AppMessage inbox slowly gets `Dropping data, not enough space N vs M`, and
Brandaris peaked at 99% of its heap (65.8 of 66.1 KB). The kernel heap peaks at
about 42 KB of 131 KB, so there is room to give the app segment more.

## Register addresses: use the PAC, not the C3

`~/.cargo/git/checkouts/esp-pacs-*/<rev>/esp32c6/` holds an SVD-derived
register description for this part. Every base in `soc/esp32c6/esp32c6_regs.h`
was read off it. Dump the whole peripheral table with:

```sh
grep -oE "pub type [A-Z0-9_]+ = crate::Periph<[a-z0-9_]+::RegisterBlock, 0x[0-9a-f_]+>" \
  esp32c6/src/lib.rs
```

Two bases that look like they should carry over from the C3 do not, and both
fail silently:

- **SYSTIMER is `0x6000a000`**, not `0x60023000`. That address is AES on this
  part, so arming the tick there writes into the crypto block and the watch
  simply never ticks.
- **USB Serial/JTAG moves to `0x6000f000`** from `0x60043000`. That is the
  early-boot console, so getting it wrong takes out the only output bring-up
  has before `dbgserial` exists — a board that looks dead rather than one that
  reports a fault.

SPI2's register *offsets* turned out to be identical to the C3's, checked field
by field, so only the base moves (`0x60024000` -> `0x60081000`). GPIO's are too
(`PIN` at `0x74`, `FUNC_IN_SEL` at `0x154`, `FUNC_OUT_SEL` at `0x554`), as are
I2C's and the TSENS registers inside SARADC. SYSTIMER is the exception: its
`UNIT1` value registers are at `0x48/0x4c`, where the C3 has `0x38/0x3c` — which
on this part are `target_conf[1]` and `[2]`, so the C3's offsets read a
comparator's mode register and report it as a timestamp.

**Peripheral interrupt sources are renumbered wholesale**, so a forked driver's
matrix offset is wrong even when its base is right:

| Source | C3 | C6 |
|---|---|---|
| `GPIO` | 16 | 30 |
| `I2C_EXT0` | 29 | 50 |
| `SYSTIMER_TARGET0` | 37 | 57 |

The GPIO matrix *signal* indices move as well — `I2CEXT0_SCL`/`SDA` are 45/46
here against the C3's 53/54. Those live in esp-hal's
`esp-metadata/devices/esp32c6/gpio.toml`, which is in-tree under
`third_party/esp_radio_rs/`. That file lists the input and output tables
separately; for I2C the index is the same in both directions, so one constant
serves both.

The matrix *register fields* move too, which is a nastier version of the same
problem because the offsets do not — see the `FUNC_IN_SEL_CFG` table in the I2C
section below. Any driver in this port that routes a peripheral input through
the matrix needs `(1 << 7)`, not the C3's `(1 << 6)`.

**ROM routine addresses are the sharpest of these.** The flash driver calls
`esp_rom_spiflash_*` and the cache routines at hardcoded addresses, because this
port does not link the ROM linker scripts. Every one of them differs:

| | C3 | C6 |
|---|---|---|
| `spiflash_erase_sector` | `0x40000128` | `0x40000144` |
| `spiflash_write` | `0x4000012c` | `0x4000014c` |
| `spiflash_unlock` | `0x40000140` | `0x40000154` |
| `spiflash_config_param` | `0x40000134` | `0x40000160` |
| `Cache_Suspend_ICache` | `0x40000524` | `0x40000698` |
| `Cache_Resume_ICache` | `0x40000528` | `0x4000069c` |
| `Cache_Invalidate_ICache_All` | `0x400004d8` | `0x4000064c` |

Calling erase at a C3 address on this part jumps into unrelated ROM code with
the flash cache suspended. Worse, the C6 *also* has `_`-prefixed variants of the
spiflash symbols sitting at the C3's addresses — a good way to convince yourself
a wrong address is right. The authoritative list is
`third_party/esp_radio_rs/esp-hal/esp-rom-sys/ld/esp32c6/rom/esp32c6.rom.ld`.

## What is structurally different from the C3

**No `atomic.c`.** The C3 is rv32imc and needs software `__sync` / `__atomic`
helpers. This part has the A extension, so `compiler.cmake`'s existing `else`
branch hands it `-march=rv32imac` and the compiler emits the real instructions.

**One SRAM window.** The C3 sees the same physical byte at two addresses
`0x700000` apart, which `linker-rom-start.ld` corrects for when it stages
`.iram` out of flash. The C6 does not, so `__iram_data_start == __iram_start`.

**Clocks are PCR, not SYSTEM.** The C3 has one bit per peripheral in
`SYSTEM_PERIP_CLK_EN0` / `RST_EN0`. The C6 has one configuration register per
peripheral in PCR, each with `clk_en` in bit 0 and `rst_en` in bit 1. The
sub-blocked ones (UART, TIMERGROUP) are `0x0c` apart.

**Interrupts are split.** `INTERRUPT_CORE0` (`0x60010000`) holds only the source
map, one word per source at `base + src * 4`, plus its own `CLOCK_GATE` at
`+0x140`; the block also needs ungating through `PCR_INTMTX_CONF`, which the C3's
always-on SYSTEM matrix does not. Enable, type, clear, per-line priority,
threshold and claim all live in **PLIC_MX at `0x20001000`** — in the core-local
window, not the peripheral window. The C3's `INTMTX + 0x104..0x194` offsets land
inside this part's source map, so routing a line through them rewrites other
peripherals' routing instead of enabling anything.

Usable external line IDs are **1-2, 5-6 and 8-31**; the gaps are core-local
(CLINT) interrupts. Line 7 is therefore unavailable, so the tick moves from the
C3's line 7 to **8**, and GPIO and I2C shift up to **9** and **10**.
`soc/esp32c6/intr.c` (`LINE_IS_RESERVED`), `soc/esp32c6/idle.c` and
`startup_esp32c6.c` (`SYSTIMER_CPU_INT_LINE`) all have to agree.

**The clock tree is shaped differently, not just renamed.** From esp-hal's
`esp-metadata/devices/esp32c6/clocks.toml`:

```
XTAL 40 MHz; PLL 480 MHz derived from it
SOC_ROOT_CLK  mux: 0 XTAL, 1 PLL, 2 RC_FAST
HP_ROOT_CLK   = SOC_ROOT_CLK / divisor, divisor automatic:
                1 for low-speed sources, 3 for PLL
CPU_CLK       = HP_ROOT_CLK / (CPU_HS_DIV_NUM + 1)
```

So selecting PLL yields 160 MHz without writing `HS_DIV_NUM` at all. Mind the
two conventions in the same register pair: `HP_ROOT` divides by the field
value, `CPU_HS_DIV` by the field value *plus one*. The valid CPU divisors are
0, 1 and 3, giving 160, 80 and 40 MHz. `ets_update_cpu_frequency` is at
`0x40000048` (the C3's is `0x40000588`); the ROM's `ets_delay_us()` is
calibrated against what it stores.

**The panel needs the GPIO matrix.** The C3's display sits on that chip's
IO_MUX FSPI pins, so its driver can note that SPI2 drives it "with no
GPIO-matrix hop". The C6's FSPI functions are on GPIO 2, 4, 5, 6, 7, 16 and 17,
and this board wires the panel to GPIO 0-4, so every line is routed through the
matrix instead: IO_MUX function 1, the pad's output enable, and the peripheral
signal in `GPIO_FUNC<n>_OUT_SEL_CFG`.

**RTC_CNTL does not exist.** It is replaced by PMU, LP_WDT, LP_CLKRST and
LP_AON. Consequences, each of which was a silent miss waiting to happen:

- The RTC watchdog and super watchdog are in **LP_WDT** (`0x600b1c00`), at
  offsets unrelated to the C3's. `SWD_DISABLE` is still bit 30, but
  `SWD_AUTO_FEED_EN` is **bit 18**, not 31. The C3 learned the expensive version
  of this with a different bit: aim at the wrong one and the super watchdog
  stays live and resets the chip whenever anything holds interrupts off long
  enough. That reset takes the USB PHY with it, so the board vanishes off the
  bus rather than rebooting visibly.
- The reset cause is **`LP_CLKRST + 0x10`, five bits**. The C3 reads
  `RTC_CNTL + 0x38` with a six-bit mask; that address is TIMG0 here.
- The C3 disables its brownout detector at `RTC_CNTL + 0xd8`, which is also
  TIMG0 here. The write is deliberately **absent** rather than carried over.
  The C6's detector is in the PMU block; no write is safer than the wrong one.
- `esp32c6_restart()` takes the watchdog route rather than a software reset: the
  backstop is already armed and already escalates, so spinning with interrupts
  off reaches the same place within `WDT_STAGE_MS`. Slower than a direct reset,
  but built only out of registers that have been read off the PAC.

**`prv_enable_bbpll()` is deleted, not ported.** It is marked unused on the C3 —
the ROM has already started the PLL by the time direct boot reaches us — and
every register it touches belongs to a block this part does not have. Porting
dead code by guesswork only creates a trap for whoever reaches for it later.

Direct boot itself is unchanged: the same `0xaedb041d` magic at flash offset 0,
and the ROM jumps to offset 8.

## `CONFIG_SOC_ESP32`

Around fifteen sites in shared code tested `CONFIG_SOC_ESP32C3`, and almost none
of them were making a statement about that chip. They meant "this is an
Espressif watch with no vendor RTOS under it, running third-party ARM apps under
the interpreter" — `main.c`'s tick ordering, `event_loop.c`'s
`board_launcher_post_init()`, `reset.c`'s teardown and core-dump decisions,
`app.c`'s windowless-guest handling, the `arm_thumb_interp.c` diagnostics,
`voltage_monitor.h`, `bootbits.c`, `rtc_registers.h`.

Those now test the derived `CONFIG_SOC_ESP32`, so a third Espressif part needs
no edits in `src/`. This is the bug class where an upstream refactor quietly
drops a port decision, and spreading the same decision over fifteen chip-named
guards is what makes it easy to drop.

Two guards still name `SOC_ESP32C3`, deliberately:

- **`applib/ui/animation.c`** — the delay-ratchet workaround exists because the
  C3's display is *bit-banged* and frames cost more than 33 ms. This panel is
  QSPI on SPI2 with real transfers, so the C6 should use the stock PID
  controller. Inheriting the workaround would re-create the stranded-compositor
  freeze on a board that has no reason for it.
- **`main.c`'s brownout backoff** — there is no backoff path here.

A handful of entry points are genuinely per-chip because the symbol names are
(`esp32c6_reset_reason_name`, `esp32c6_report_boot_diagnostics`,
`esp32c6_fault_record`, `esp32c6_arm_restart_watchdog`), and those keep explicit
`#elif defined(CONFIG_SOC_ESP32C6)` branches.

## First boot on hardware

Flashed 2026-10-07 to the attached board (ESP32-C6 rev v0.2, 40 MHz crystal,
16 MB flash confirmed by `esptool flash-id`, so the region map above matches the
real part). Both images wrote and hash-verified:

```sh
esptool --chip esp32c6 --port /dev/ttyACM0 --baud 921600 --after no-reset \
        write-flash --flash-size 16MB 0x210000 build/system_resources.pbpack
esptool --chip esp32c6 --port /dev/ttyACM0 --baud 921600 --after watchdog-reset \
        write-flash --flash-size 16MB 0x0 build/pebbleos.bin
```

`DIS_DIRECT_BOOT` is unset and secure boot and flash encryption are off, so the
direct-boot path is available on this part as it is on the C3.

**Flash both, every time.** A rebuild regenerates `system_resources.pbpack`,
and the firmware checks the pack's version against the one compiled into it.
Reflashing only `pebbleos.bin` therefore leaves a stale pack, and
`system_resource_init()` responds by resetting into PRF -- deliberately, with
`PBL_LOG_ERR("System resources are missing or corrupt! Going to PRF")`.

That failure looks nothing like its cause. The watch reboots about a second
into boot, forever; the reset cause reads `0x03` ("sw core") because the reset
is orderly rather than a fault; `g_esp32c6_fault_sticky` stays empty because
nothing went through `trigger_fault()`; and the console cannot say so because
its host handle does not survive the reset. It is easy to spend a long time
reading it as a crash in whatever was most recently changed.

**What works.** The firmware boots, the kernel starts, the scheduler runs and
the idle task executes — confirmed over JTAG, with `PC` inside the image and
symbols resolving to `pbl_soc_idle` and `kernel/sched.c`'s `prv_idle_entry`.

**The tick now fires** at roughly 1008/second, after three bugs that only
hardware could have found:

- **Lines 3, 4, 7 and 8 do not deliver.** An earlier revision of this port
  claimed the usable set was 1-2, 5-6 and 8-31, on the strength of a search
  summary rather than a measurement, and put the kernel tick on line 8. The
  real set is **1-2, 5-6, 9-31**, measured by pointing a
  continuously-asserting source at each line in turn and watching the PLIC's
  `emip_status`. Line 8 is *writable* in `mxint_enable`, so the register reads
  back as though the line were armed — and every other link looked right. GPIO
  now takes 9, I2C 10, the tick 11.
- **`mie` is never set.** Nothing in this tree writes `mie`, and on the C3
  nothing needs to: its matrix is the only gate. The C6's PLIC raises the line
  number as a bit in `mip`, so a line whose `mie` bit is clear sits pending in
  the PLIC and invisible to the core. `emip_status` showed the tick pending
  while `mip` stayed 0 and the idle loop's `wfi` returned immediately forever.
  `esp32c6_intr_init()` writes all ones, as esp-radio's PLIC path does.
- **`mxint_clear` is level-held**, not write-1-to-clear like the C3's. A bit
  left standing holds that line cleared permanently; the I2C driver's bare
  assignment had left bit 10 set. Every clear is now a pulse.

If a line ever looks correctly configured and still never fires, check that
it is in the delivering set before anything else.

**PFS works.** The first flashed build asserted in `app_db_init()` because
`services_normal_early_init()` guarded `pfs_init(true)` with
`#if defined(CONFIG_RISCV) && !defined(CONFIG_SOC_ESP32C3)` — so this SoC, being
RISC-V and not the C3, never initialised the filesystem. Flash at the filesystem
offset now comes back with page headers after boot where it used to be all
`0xff`.

The flash driver itself was never the problem. A throwaway self-test in
`flash_impl_init()` confirmed `esp_rom_spiflash_config_param()` returns 0, an
erase leaves `0xffffffff`, and a write reads back exactly. IDF agrees with the
addresses and the signature:
`/opt/esp-idf/components/esp_rom/esp32c6/ld/esp32c6.rom.ld` and
`components/esp_rom/include/esp_rom_spiflash.h` are worth checking first for
anything ROM-related, and `esp_rom_caps.h` confirms this part has a ROM flash
driver at all.

That self-test also reproduced the `.rodata` hazard in miniature, which is worth
knowing because it looks like a hardware fault and is not: the first version
used a `static const` pattern, which lives in flash, and `prv_flash_op` runs
with the flash cache suspended — so the ROM read the source as zeros and
faithfully programmed `0x00000000` while reporting success. Anything that
function touches has to be in RAM or ROM.

**The watch runs.** It boots, ticks, initialises PFS, passes `app_db_init()`,
survives service init with no fault and no reboot reason, and reaches the
display driver: `s_initialized` set, `s_spi2_failed` clear, `SPI2_USER` showing
FWRITE_QUAD + USR_MOSI, `SPI2_CMD` idle between transfers. Whether anything is
visible on the panel is still unverified — the CO5300 init sequence is the
generic DCS subset rather than the vendor's table, and `PANEL_X_OFFSET` is a
guess at zero.

The low-battery shutdown that used to end service init is gone. This board runs
from USB-C with the MX1.25 connector empty, and `battery_get_millivolts()` was
reading the AXP2101's unverified registers, getting something under 3300 mV, and
the system shut down as instructed. A reading is now used only when it is
plausible for a lithium cell; otherwise a nominal placeholder is reported. USB
presence comes from the USB Serial/JTAG start-of-frame counter, as on the C3,
rather than from a guessed register.

**Resets reboot.** They used to hang. `NVIC_SystemReset()` in
`third_party/cmsis_core/riscv_compat.h` dispatches on the chip name, so the C6
took the QEMU arm, stored `0x5555` to an address that does not exist on silicon
and spun — `esp32c6_restart()` was never called. That file's own comment
describes the C3 hitting the same thing, which is what makes naming chips there
the wrong shape. `esp32c6_restart()` was also incomplete: it armed the watchdog
and waited, and the watchdog does not fire on its own. IDF's
`esp_restart_noos()` arms the watchdog *and* calls the ROM's software reset, so
this now does too — `software_reset` at `0x40000090`, confirmed from the
debugger to reboot the chip before being wired in.

### I2C: solved — matrix inputs were taken from the wrong bit

Five real bugs were found on the way here, each verified at the register or pad
level, but only the last one was why the bus never worked:

| Bug | Was | Is |
|---|---|---|
| **Inputs inverted and off the pad** | `GPIO_FUNC_IN_SEL_CFG` written as the C3's `(1 << 6) \| gpio`. On this part that is `in_inv_sel`, and `sig_in_sel` stayed clear. | `(1 << 7) \| gpio` |
| SDA never routed | `prv_configure_gpio()` set the matrix function only for pins 4,5,6,7,10 — the C3's pin list. SCL is 7 (in it by luck), SDA is 8 (not). | unconditional |
| FSM never reset | `CTR_FSM_RST` = bit 12, which is `slv_tx_auto_start_en` here | bit 10 |
| Controller held in reset | `prv_hw_reset()` ended with the line low; `active_high=false` means `true` drives low | ends released |
| Power-on delay skipped | guarded on `s_tick_running`, which is not set until long after `touch_sensor_init()` | always waits, busy-waiting when the scheduler cannot |
| Clock 11x too fast | divider written to the I2C block's `CLK_CONF` (C3's location); PCR's `div_num` stayed 0, so SCL ≈ 1.1 MHz | PCR, `div_num` 7 → ~98 kHz |

`FUNC_IN_SEL_CFG` is the trap, and it is the same shape as the other C3→C6
casualties in this port: the register keeps its offset, so a port that checks
addresses sees nothing wrong, while the *fields* move. The C6 has more GPIOs,
so `in_sel` is six bits instead of five and everything above it shifts up one.

| Field | C3 | C6 |
|---|---|---|
| `in_sel` | bits 0:4 | bits 0:**5** |
| `in_inv_sel` | bit 5 | bit **6** |
| `sig_in_sel` | bit 6 | bit **7** |

`FUNC_OUT_SEL_CFG` is *not* affected — `out_sel` is bits 0:7 on both — which is
exactly why this was so hard to see. The output path worked: a START went out on
the wire and `det_start` fired. Only the readback was broken, so the controller
drove SCL high, read its own line back inverted as low, and parked the SCL state
machine in its positive-edge state until `scl_st_to` and `scl_main_st_to` fired.

#### Why the symptom pointed the wrong way

The frozen aftermath — `SR = 0x4404c010`: `BUS_BUSY` set, a byte abandoned in
the TX FIFO, `scl_main_state_last` at 4 — with `TIME_OUT` raised and `NACK`
clear reads exactly like an unpopulated bus, and both pads measured high, so the
pull-ups were visibly fine. That sent the search towards pull-ups, open-drain
versus push-pull, the filter and the clock tree, all of which were already
correct. Two decodes mattered in the end:

- `scl_main_state_last = 4` is "Tx data", and on this controller the address
  byte *is* the first byte of a `WRITE` command — the "Address shift" and "ACK
  address" states are slave-mode only. So reaching state 4 does **not** mean the
  address was acknowledged, which is how it was first read here. Nothing had
  been acknowledged.
- The full `INT_RAW` (`0x0000e302`) carries `det_start` and `trans_start`
  alongside the two FSM state-unchanged timeouts. A driven START plus a frozen
  SCL FSM is an output path that works and an input path that does not.

#### The method that settled it

The chip's I2C block runs on its own clock, so with the CPU halted a full
transaction can be driven straight from OpenOCD — no rebuild, no reflash. That
turned a build-flash-observe cycle into seconds and ruled out four hypotheses
(push-pull vs open-drain, filter on vs off) in one run, all four identical. Then
writing `FUNC_IN_SEL` by hand and rerunning the same transaction confirmed the
cause outright. `scratchpad/i2c_live.tcl` and `i2c_insel.tcl` are that pattern.

With it fixed, a bus scan answers with the board itself:

| Address | Device |
|---|---|
| 0x34 | AXP2101 PMU |
| 0x18 | ES8311 audio codec |
| 0x6b | QMI8658 IMU |
| 0x38 | FT3168 touch — NACKed at the time; it was still held in reset. Works now. |

Three devices at their datasheet addresses is good corroboration. The touch
controller not answering is the next thing to look at; 0x38 is the FocalTech
family default but remains unverified for this part, and it may also need a
reset or rail it is not getting.

Checked against the PAC and matching, so not worth re-checking: the COMD base
and its opcode/ack/byte_num fields, the opcode values (RESTART 6, WRITE 1, READ
3, STOP 2, END 4 — these differ from the older ESP32s), every `CTR` bit, the
`SR` and `INT_RAW` layouts, `FIFO_CONF`, the `TO` register, and the
`SCL_ST_TIME_OUT`/`SCL_MAIN_ST_TIME_OUT` reset value of 0x10, which neither IDF
nor esp-hal writes.

### The panel: SPI_ADDR is sent from the register's MSB

The glass lights. It never had, and the cause was eight bits.

The DCS command rides in the middle byte of the QSPI 24-bit address, so the
address wanted is `0x00cc00` for command `cc`. But **`SPI_ADDR` is clocked out
from the register's most significant bit downwards**, not from the bottom of the
configured address length. ESP-IDF's HAL states it plainly --
`spi_ll_set_address()` writes `addr << (32 - addrlen)`, commented "output
address will be sent from MSB to LSB of addr register". With a 24-bit address
the value therefore has to sit in bits 31:8, so the register holds `cmd << 16`.

The driver had `cmd << 8`, which put every command one byte late:

| | on the wire |
|---|---|
| was | `0x02, 0x00, 0x00, cc` |
| correct | `0x02, 0x00, cc, 0x00` |

Every transaction, so the controller misparsed all of them -- SLPOUT, the
`0xC4` that enables quad pixel writes, DISPON, RAMWR. Nothing took effect.

#### Why it took so long

Nothing ever reported an error, because there was none to report: SPI2 was
doing exactly what it was told. `s_spi2_failed` stayed clear and `SPI2_CMD`
went idle on every transfer, so the driver looked healthy. That sent the search
repeatedly at things that were already correct, each of which was verified and
is not worth re-checking:

- pin routing and the matrix signal indices (FSPICLK 63, FSPID 65, FSPIQ 64,
  FSPIWP 67, FSPIHD 66, with D0-D3 in that order)
- `GPIO_OUT` showing CS idle high and reset released
- the SPI clock (80 MHz / 2 = 40 MHz, matching Waveshare's `pclk_hz`) and mode 0
- `CTRL = 0x003c0000`: MSB-first bit order, idle-high polarities, and
  `fcmd_*`/`faddr_*` clear so command and address go out single-lane
- `USER1` addr_bitlen 23 with zero dummy cycles, `USER2` command `0x32`
- the init table, which is Waveshare's own
- every AXP2101 rail

**`s_spi2_failed == 0` means only that SPI2 finished its own transfer.** QSPI
carries no acknowledge, so it says nothing about whether the panel received or
understood anything. Treating it as evidence the panel was being fed was a
mistake that cost several rounds.

#### What actually narrowed it

Two things, both eliminations rather than guesses:

- **A panel-only smoke test** (`CONFIG_DISPLAY_CO5300_SMOKETEST`, removed after
  bringup; it is in the git history). It brought
  the panel up and flashed solid colours with no task, service or compositor in
  existence, which removed the framebuffer, the 2x2 doubling, the dirty-row
  logic and the light service in one step.
- **Reading the PMU instead of writing it.** Every rail is enabled at its
  schematic voltage out of reset: DCDC1 3.3V, ALDO1/2 3.3V, ALDO3 3.0V, ALDO4
  1.8V, BLDO1 1.2V, BLDO2 2.8V. That killed the power theory outright. It also
  avoided real damage: the alternative was copying Waveshare's sequence
  verbatim, which clears `DCDC_EN` and would have switched off live rails.

#### Black is not a symptom on an AMOLED

There is no backlight -- the pixels are the light, and
`DISPLAY_BACKLIGHT_PIN` is `GPIO_NUM_NC` in Waveshare's config. Brightness is
DCS `0x51`. So a panel told to draw black is pixel-identical to a dead one, and
`display_init()` used to end on `display_clear()`, which fills black. "Blank, no
glow" therefore could not distinguish the two, and the question stayed
unanswerable for several rounds because of it. Bright fills are the fix; the
self-test now runs in place of that clear-to-black.

#### A dead end worth not repeating

Reading a panel register back (opcode `0x03`) looked like the way to give the
panel a voice. It took the board off JTAG twice -- the Debug Module reporting
"could not read abstractcs", which is what a chip that keeps resetting looks
like. Bus contention on D1 was the obvious explanation and releasing the pad
did not change it, so the cause was never established. The code is deleted: it
was also sending the same malformed address, and the question it existed to
answer is settled.

### Reference firmware for this board

`github.com/78/xiaozhi-esp32` has a board file for this exact part at
`main/boards/waveshare/esp32-c6-touch-amoled-2.06`, and the user confirmed that
firmware runs on this hardware. It is the most useful single reference in the
port: it gives the panel's real init table, the PMU rail values, the I2S codec
pins and the boot-button GPIO, all for the right board rather than a relative.
Prefer it over inference from the CO5300/SH8601 datasheets.

Two things it settles that guesswork had got wrong: the panel is driven as an
**SH8601**, and its window starts at column 22 (`set_gap(0x16, 0)`), which is
where `PANEL_X_OFFSET` comes from.

### Capturing the console

Resetting the chip tears down the USB CDC and re-enumerates it, so a reader
holding the port across a reset ends up on a dead descriptor and reports a
silent board. Reset, close, wait for the device node, reopen. There is a
`boot_capture2.py` pattern in the session notes that does this; the first
instant of boot is still lost either way.

Two ways to get this wrong, both of which produce a convincing "the console is
broken" result when it is not:

- Flashing with `--after hard-reset` and *then* opening the port. The board has
  already booted and printed by the time the reader attaches, so what arrives is
  whatever the one-second flush timer pushes next — often a single stale byte.
- Reading nothing at steady state and concluding the console is dead. With no
  periodic INFO logging there is nothing to print, so silence says nothing.

Because neither is dependable during bringup, prefer a JTAG-readable global for
anything a bringup step needs to report — `g_axp2101_probe` is the pattern.

## Status

**It runs on hardware.** `pbl configure --board esp32c6_amoled && pbl build`
completes clean, and the firmware boots from flash via direct boot: the kernel
tick runs at ~1008 Hz, the scheduler and idle task run, PFS formats and writes,
`app_db_init` passes, full service init completes with no fault, and resets
actually reboot. **I2C works** as of the matrix-input fix, and **the panel
lights** as of the `SPI_ADDR` fix — colours confirmed on the glass.

| | |
|---|---|
| `.text` | 933,910 of 2,097,152 (`FIRMWARE_SLOT_0`) — 44.5% |
| RAM, data + bss | 96,766 |
| Framebuffer, 8bpp | 51,455 (205x251) |
| Resource pack | 1,039,823 of 2,097,152 — 49.6% |

Done:

- `soc/esp32c6/` — SoC layer, PLIC-based `intr.c`, linker fragments
- `startup_esp32c6.c` — PCR clock gating, LP_WDT watchdogs, corrected bases
- Forked drivers: GPIO (ported), EXTI, UART, I2C, RTC, temperature, flash
- New drivers: CO5300 display, FT3168 touch, AXP2101 battery, panel brightness
- Every forked driver repointed at this chip's registers, interrupt sources,
  matrix signal indices and ROM routines
- CPU clock ramp to 160 MHz through PCR, and the C6's reset-reason codes
- `boards/esp32c6_amoled/`, the `esp32c6` SDK platform, resources

In progress:

- **The UI renders and touch drives it.** The watchface and menus are on the
  glass, and touch navigates them. What has *not* been checked carefully is
  colour order and whether `PANEL_X_OFFSET` leaves the image exactly centred.
- **Touch works, including Back.** The FT3168 answers at 0x38; the earlier NACK
  was the controller still being held in reset, not a wrong address. Three
  things had to be fixed on top of the bus itself, and they are worth knowing
  because two of them do not look like touch problems:

  - `ft3168.c` ignored `CONFIG_TOUCH_ONLY_INPUT`, so a board with no buttons
    had no Back. The C3's CST816 has always carried that block; port it.
  - The light service is woken by `PEBBLE_BUTTON_DOWN_EVENT`, so with nothing
    injecting buttons the screen could go black with no way to bring it back.
  - The idle watchface is guarded separately, and that guard is *by design*:
    `touch_session_is_active()` is false there once the light is out, so
    `event_loop.c` drops the touch. A watch with buttons arms the session with
    a button; this one has none. `BacklightTouchWake` (double tap by default)
    exists for exactly this but needs a `PEBBLE_GESTURE_EVENT`, and
    `touch_handle_gesture()` is **driver-reported** -- only `cst816.c` called
    it, so no gesture was ever reported here. The driver now classifies a
    contact itself, calls `light_enable_interaction()` on a deliberate tap or
    swipe (as `cst816.c` does from its chip's gesture engine), and reports
    Tap/DoubleTap. Menus were never affected: any non-watchface UI is
    unguarded.
  - `light_enable(true)` is the wrong way to hold the panel on: `app_manager`
    clears its `s_user_controlled_state` on every app exit through
    `light_reset_user_controlled()`, which drops straight to
    `LIGHT_STATE_OFF`. Use `light_enable_interaction()` as the C3 does.

  Sample rate is about 79 per contact-second with interrupts and reads 1:1.
  `FT3168_REARM_DELAY_MS` is 0: the C3's 20 ms exists for the CST816's
  data-consumed edge, which this part does not produce (`ID_G_MODE` reads 1,
  one pulse per report), so the mask only discarded reports.
- **AXP2101 registers.** Marked `CHECK 1..5` in the driver, kept together so a
  datasheet pass is one edit. The rail registers are read back and correct.
- **The console.** Steady-state logging works now that each line is committed as
  a USB packet, but the boot log is still lost to re-enumeration. `g_axp2101_probe`
  is the pattern to copy when a bringup step needs to report what it saw:
  a JTAG-readable global beats a log line that may never arrive.

- **Bluetooth advertises.** The watch comes up as `Pebble C625` and the phone
  app sees it. See the section below for what it took.

Deliberately last:

- The QMI8658 IMU and the I2S codec, both stubbed.

## Bluetooth

Mostly a chip-selection change, as expected — `third_party/esp_bt` needed the
C6 blobs and ROM linker scripts, `Cargo.toml` needed the chip behind a feature
instead of hardcoding `esp32c3`, `glue.c` needed this part's vector table and
interrupt sources, and `HAS_BLUETOOTH` needed a `SOC_ESP32C6` default. Two
things were not chip selection and cost the most time.

### Interrupt lines, again

The controller's two sources route through the interrupt matrix per-source on
this part, not per-line as on the C3: line 1 = `BT_MAC` (source 4), line 2 =
`LP_TIMER` (source 7). The dead-line problem from the tick (see above) applies
here too — pick from the usable set.

### Two interrupt-masking schemes that did not compose

This is the one worth carrying to any port that hosts a vendor stack with its
own critical sections.

The radio reached HCI and then panicked at `esp-sync/src/lib.rs:449` with
`"lock is not reentrant"`, *after* the first successful command/event exchange.
The mechanism:

- esp-radio's `BT_STATE` is a `NonReentrantMutex` (`esp-radio/src/ble/mod.rs`)
- `ble/npl.rs` does `Box::from(&data[..])` — a heap allocation — **inside**
  `BT_STATE.with()`
- esp-sync masks interrupts with `csrrci mstatus, 8`, which **saves** the prior
  bit into a token
- that allocation reaches `kernel_malloc`, which takes `pbl_irq_lock()`, and
  `pbl_irq_unlock()` called `arch_irq_enable()` — `csrsi mstatus, 8`,
  **unconditional**

So PebbleOS dropped a mask it did not own, the controller ISR fired inside
esp-sync's critical section, took `BT_STATE` while it was held, and the reentry
check panicked.

Fixed in `kernel/irq.c`: the outermost `pbl_irq_lock()` captures the interrupt
state it found and the outermost unlock restores it, rather than forcing
interrupts back on. Identical whenever they were on beforehand, and it also
stops the old code enabling nested interrupts from inside an ISR. Needed a new
`arch_irqs_enabled()` — the RISC-V port already had it as a static helper, ARM
reads `BASEPRI`, POSIX is always true since masking there is a no-op.

**This is shared kernel code, not C6 code.** It affects every platform.

A dead end on the way: a `"lock is not reentrant"` panic was blamed on
CompatTimer and `PebbleTimer` was written to replace it. CompatTimer was never
at fault — it was a symptom of a thread-semaphore lifetime bug in
`crate/src/rtos.rs` (semaphores were handed out per call instead of per thread
lifetime). `PebbleTimer` was kept anyway, since implementing
`esp_rtos_timer_*` is the documented path.

### Method

The USB-CDC console is unreliable here and **hardware breakpoints on this part
are worse** — several missed outright, one reported a hit the counters
contradicted, and failed `rbp` left stale triggers. Use JTAG-readable globals
instead. Bringup used `g_bt_init_stage` (1..6 through `bt_driver_init`) and
`g_hci_*` counters in the transport, both removed since and recoverable from
the git history. `g_rust_panic` stays: a `.noinit` record (magic `0x52555354`,
line, message, trace) that survives the reset the panic causes.

## Presented platform: Emery

The board tells the phone it is a Pebble Time 2 (Emery). Four things must
agree, or the phone gets contradictory answers:

- `include/pebbleos/firmware_metadata.h` — `FirmwareMetadataPlatformPebbleRobertEVT`.
  **Robert is Emery.** This byte goes into both the Pebble Protocol version
  reply and the BLE scan response, and the app reads it before it ever
  connects, so it picks which slice of a store app arrives. The companion maps
  it through a table of known revisions and greys out the whole locker for
  anything it does not recognise — which is what `Unknown` gets you.
- `src/fw/mfg/mfg_serials.c` — `DUMMY_HWVER` `"robert"`. There is no OTP here,
  so this string is what actually reaches the phone.
- `src/fw/mfg/qemu/mfg_info.c` and the colour choice in the board Kconfig — the
  **watch colour is the watch model**: `watch_info_get_model()` is a plain
  switch over it. Use the PT2 colours, which map to
  `WATCH_INFO_MODEL_COREDEVICES_PT2`. The PR2 set carried over from the C3 is a
  *round* watch.
- `TOUCH_APP_COORD_WIDTH` 200, in `Kconfig.defconfig` so it follows the choice.

Emery is 200x228 against this panel's 205x251, so it renders near-native —
unlike the C3's Chalk experiment, where 180 into 240 duplicated every third row
and column and text read as low resolution.

Verify with the last bytes of `.fw_version`: `00 0d 01` is Emery.
`-DCONFIG_ESP32C6_PRESENT_AS_BASALT=y` flips to 144x168, upscaled further but
always fits.

## Host notes

A fresh worktree needs the project venv on `PATH`, not just its interpreter —
CMake's `find_program(MESON)` searches `PATH`, and the SDK ships only an
arm-none-eabi toolchain, so RISC-V always builds picolibc from source.

```sh
source ~/pebble-next/venv/bin/activate
git submodule update --init
```

## RAM distribution

512 KiB SRAM at `0x40800000`, no PSRAM. Read the live numbers from the ELF
(`nm` for `_heap_start`, `_heap_end`, `__APP_RAM__`) rather than trusting this
table after a Kconfig change.

| Region | KiB | Notes |
|---|---|---|
| IRAM code | 64 | `.iram` (61 used): kernel and radio code, flash-speedup routine, Speex |
| Kernel statics | ~120 | framebuffer 50, BLE ACL pool 9, mbufs 7, host stack 5 |
| Main and BG stacks | 8 | 4 KiB each |
| Kernel heap | ~69 | peaks at about 42 KB |
| App RAM | 222 | segment 161,320 B (heap) + runtime 67,032 B (`AppState`) |
| Reserved | 4 | top of SRAM |

The app segment started at the C3's 95,784 bytes, which left the interpreted
apps short of heap (Brandaris at 99%) while ~150 KB of kernel heap sat idle.
It now takes 64 KiB of that. Dropped AppMessages in interpreted apps are an
interpreter-speed limit, not a heap one, and this does not change them.
Re-measure the kernel heap peak before moving more.

## Audio: speaker and microphone

The board has an ES8311 (speaker DAC, I2C `0x18`) and an ES7210 (microphone
ADC, I2C `0x40`), both slaves on the shared I2C bus and both taking MCLK from
the SoC. I2S0 is the master: MCLK 19, BCLK 20, DIN 21, WS 22, DOUT 23, speaker
amplifier enable 6. Everything runs at 16 kHz, 16-bit, stereo on the wire:
MCLK = 256 * fs (PLL 160 MHz / 39.0625), BCLK = MCLK / 8.

`src/fw/drivers/audio_i2s/` owns the hardware. Transmit and receive are two
rings of 10 ms blocks on GDMA channels 1 (out) and 2 (in), serviced by a 5 ms
timer that refills every block whose descriptor the DMA has handed back
(owner bit clear; transmit needs `OUT_AUTO_WRBACK`); there is no GDMA
interrupt. `drivers/speaker/esp32c6` and `drivers/mic/esp32c6` are thin
adapters: the speaker expands the service's mono samples to both slots through
a FIFO, the microphone hands up the left slot. The codec sequences are
Espressif's `esp_codec_dev`, reduced to this board.

What cost the time, in the order it was found:

- **`SIG_IN_SEL` is bit 7 of `GPIO_FUNCn_IN_SEL_CFG`, bit 6 inverts it.** The
  C3 has them one bit lower. Using bit 6 inverted the data input and left it
  unrouted.
- **The receiver is a slave of the transmitter.** ESP-IDF makes the later
  channel of a full-duplex pair a slave sharing BCLK and WS
  (`sig_loopback`). A master receiver samples garbage.
- **`TDM_EN` (bit 19) is what turns the serialiser on**, standard framing
  included. Without it the FIFO fills once and the DMA stops after two blocks.
- **Never store a whole value into `TX_CONF` / `RX_CONF`.** They reset with
  `PCM_BYPASS` set; clearing it leaves the A-law compander on. Playback is
  then audibly noisy and capture is quantised to a handful of levels. The tell
  was `0xEA80` (-5504) and `0x0350` (848) in every slot with a constant input:
  those are the A-law decodes of `0x00` and `0xFF`.
- **Do not infer ring progress from the current-descriptor register**
  (`OUT_DSCR` / `IN_DSCR`). It runs ahead of what is being played, so a
  refill that trusted it wrote the block about to be played, splicing fresh
  data onto data a lap old once per block: a buzz under every note, with the
  I2S data itself clean and bit-exact. It measured as sidebands 10-15 dB below
  each note at exactly +/-100 Hz (the block rate); 20 ms blocks moved them to
  +/-50 Hz, and a ring filled once and never refilled was clean. Using the
  descriptors' owner bits instead took them to -52 dB, the measurement floor.
- **Not the cause, though plausible:** MCLK jitter from the fractional divider
  (an integer divide sounded the same), and the ES8311's own data output
  contending on DIN (muting it changed nothing).

Looping DOUT back into the receiver through the GPIO matrix (`IN_SEL` of
signal 15 = `0x80 | 23`, input enable on pad 23) compares what was sent with
what was received: it is bit-exact, which separates the I2S from the codec.
Constant-high and constant-low matrix inputs (`0x38`, `0x3C`) separate the
receive engine from the pads.

**Measure with a laptop microphone, not by ear.** Record the watch with
`ffmpeg -f pulse` at a low capture gain (the input clips easily) and look for
sidebands and harmonics around a known tone. That found the splice above,
which listening had mistaken for a speaker resonance, and it separates a
hardware floor from a signal-dependent fault: silence measured at the room
floor, so the amplifier itself adds nothing.

The speaker driver runs the signal through two cascaded 600 Hz high-pass
biquads (`prv_biquad` in `speaker/esp32c6/audio.c`) and caps the DAC at
-45..-18 dB. Both were chosen by ear while the splice was still there, so
part of their justification has gone; measured since, the speaker does
overload at full DAC level (300 Hz comes out with its third harmonic louder
than itself, and 1-2 kHz grow subharmonics), but at the -18 dB cap a 300 Hz
tone is clean. A higher cap with a gentler high-pass is likely possible and
was not pursued; re-measure before changing either.

The microphone reads a laptop's 1 kHz tone at +26 dB over everything else
(99.7 % of the energy at 1 kHz, against about 5 % in a quiet room) and ran
for over a minute at exactly 16 kHz. Under the old ring logic, a copy of the
transmitted signal also appeared on DIN while the speaker played, whatever
the codec settings; that has not been re-checked since the ring fix, so
treat full-duplex use (speaker and microphone together) as unverified.

Dictation encodes each 20 ms frame with Speex on KernelBG, which runs above
the app task here, so encode time is taken straight from the app's UI. At the
library's `-Os` from flash it was 18.2 ms per frame (91% of the CPU, the app
crawled); `-O2` made it 13.0 ms; running the library from IRAM made it 8.4 ms
(worst 19.7 ms, no dropped samples). The IRAM came out of the kernel heap
(~128 to ~69 KiB). Measured with a SYSTIMER stopwatch around the mic data
handler, read over JTAG.

Not done: the fixed 30 dB mic gain,
and powering the pins down between uses.

The console prompt takes no keystrokes on this board, so the audio path was
exercised by a temporary boot-time smoketest (a tone, then a recording whose
level statistics were read over JTAG), removed once audio worked; dictation in
an app and the laptop microphone are the checks to use now.
