# ESP32-C3 Changelog

Every release of this port, newest first. How releases are cut and why the
version numbers look the way they do is in
[ESP32-C3 Releases](esp32c3-releases.md).

| Release | Branch | Tag | Date | Commit |
| --- | --- | --- | --- | --- |
| 2.9 | `release/2.9` | `v4.47.0-r2.9` | 2026-12-12 | `fa40038d` |
| 2.8 | `release/2.8` | `v4.47.0-r2.8` | 2026-12-11 | `cc876ffc` |
| 2.7 | `release/2.7` | `v9.9.9-r2.7` | 2026-11-28 | `67029b78` |
| 2.6.1 | `release/2.6.1` | `v9.9.9-r2.6.1` | 2026-11-17 | `e20ba445` |
| 2.6 | `release/2.6` | `v9.9.9-r2.6` | 2026-11-05 | `1d5f140c` |
| 2.5 | `release/2.5` | `v9.9.9-r2.5` | 2026-10-18 | `c53fd104` |
| 2.4 | `release/2.4` | `v9.9.9-r2.4` | 2026-10-15 | `19626c42` |
| 2.3 | `release/2.3` | `v9.9.9-r2.3` | 2026-09-30 | `2a70b297` |
| 2.2 | `release/2.2` | `v9.9.9-r2.2` | 2026-09-17 | `ee6d9fc6` |
| 2.1.1 | `release/2.1.1` | `v9.9.9-r2.1.1` | 2026-09-12 | `30f3073d` |
| 2.1 | `release/2.1` | `v9.9.9-r2.1` | 2026-09-12 | `030eb05c` |
| 2.0 | `release/2.0` | `v9.9.9-r2.0` | 2026-09-09 | `ba8d7a69` |
| 1.6.1 | `release/1.6.1` | `v9.9.9-r1.6.1` | 2026-08-30 | `8baa17cd` |
| 1.6 | `release/1.6` | `v9.9.9-r1.6` | 2026-08-30 | `79b7782d` |
| 1.5 | `release/1.5` | `v9.9.9-r1.5` | 2026-08-29 | `9123d17f` |
| 1.4 | `release/1.4` | `v9.9.9-r1.4` | 2026-08-25 | `fac6b435` |
| 1.3 | `release/1.3` | `v9.9.9-r1.3` | 2026-08-23 | `6e15750a` |
| 1.2 | `release/1.2` | `v9.9.9-r1.2` | 2026-08-23 | `2c9201ab` |
| 1.1 | `release/1.1` | `v9.9.9-r1.1` | 2026-08-23 | `3abbae21` |
| 1.0 | `release/1.0` | `v9.9.9-r1.0` | 2026-08-22 | `b4eeee95` |

---

## 2.9 — 2026-12-12

`release/2.9`, tagged `v4.47.0-r2.9`: the first release named RippleOS. It is
still built on upstream v4.47, so the watch reports 4.47.0 to the phone and to
apps, as 2.8 did.

> **ESP32-C3: untested.** This release builds and links for the C3 but has
> not been run on one, and neither had 2.8. Flash it only with a way back to
> 2.7 over USB.

The port is now RippleOS, with its own boot animation, and releases come as a
single image that a browser can flash. The ESP32-C6 knows it is charging on
any USB power source, not only a computer, and old watch faces can fill the
screen instead of sitting between black bars.

### RippleOS

| commit | what |
| --- | --- |
| `1c6c2659`, `5e7b6e62` | Settings → System → Information names the OS and its legal terms from the build; the ESP32 boards say RippleOS |
| `0bc36bac`, `53e8b2a8` | The port's own files are credited to Te-Dua, and its early status notes are gone |
| `f0468539`, `5240c06d`, `dc05753b` | The README describes RippleOS: what it runs on, how to install it, and how the boards compare |
| `f6145276` | `docs/rippleos/upstream_audit.md`: every upstream file the port changes, and why |
| `a207b93d` | `docs/rippleos/flashing.md`: flashing a release from a browser or a terminal, updating, pairing and recovery |

### Boot animation

| commit | what |
| --- | --- |
| `49acc70e`, `8d2e27dd` | ESP32-C6: a RippleOS boot animation, a ripple spreading from a dot above the wordmark |
| `4d2a430b`, `9554ffef` | Drawn on a 2x2 pixel grid with dithered fades, a hard-pixel wordmark and a progress bar under it |
| `fa40038d` | The wordmark and the bar are centred on the ripple; they sat a pixel or two to its left |
| `b0703f6b`, `290e5653` | The panel is lit for the animation. It was asleep until the system came up, so the animation was never seen |
| `a88190e2` | The animation runs above the main thread, and still sleeps every frame so the boot is not starved |

### Display and power

| commit | what |
| --- | --- |
| `84ce2949` | ESP32-C6: DMA can reach memory from the first instruction. The access filters blocked it until Bluetooth started, so every display row waited out a timeout: frames before then took 521 ms, now 15 ms |
| `a55464a6` | Legacy App and Legacy Watchface Display gain Stretch to fill: the app is scaled halfway to the screen, sharp, and its edge pixels fill the rest, so a plain background reaches the edges |
| `09b78714` | ESP32-C6: plugged in means 5 V is present, from the power chip. It used to mean a computer was talking over USB, so on a wall charger or power bank the watch charged but showed no charging screen and logged no charge events |

### Checked on hardware

C6: the boot animation on each restart, centred; the 2.8 full image
downloaded from the releases page and flashed from a browser with ESP Tool,
keeping settings and pairing; Stretch to fill on a store watch face; plugged in
on a computer.

Not yet checked: plugged in on a wall charger or power bank.

**C3: builds and links, not run on hardware.** See the warning above.

### Known issues

- About one boot in five after a USB reset stalls in the Bluetooth
  controller, and the task watchdog reboots it. One after a serial
  `sys reset` was seen too.
- After hours connected, Bluetooth can drop every connection at the
  supervision timeout; a reboot clears it.
- `bt host_reset` asserts in the Bluetooth controller and reboots the watch.
- A panic in the Rust radio driver loses its file and line on a power-on
  reset; only the reboot cause survives, in `sys resetlog`.
- The battery cost of Motion Sensor on versus off is not measured yet.

---

## 2.8 — 2026-12-11

`release/2.8`, tagged `v4.47.0-r2.8`: the first release tagged with the
upstream version it builds on, so the watch reports 4.47.0 to the phone and to
apps instead of 9.9.9.

> **ESP32-C3: untested.** This release builds and links for the C3 but has
> not been run on one. It changes the C3's tick alarm and boot path
> (`e6cd26d5`, `344ad475`, `6966ef29`, `fc69a62a`, `04439d8a`); flash it only
> with a way back to 2.7 over USB.

Rebuilt on upstream v4.47 and main, and the ESP32-C6 no longer freezes. Four
separate ways of losing the tick alarm hung the watch in idle; with all four
fixed it ran 7.5 hours on the wrist overnight without a reset, where the night
before had four. Raise or flick to wake, watch faces that fit inside the
panel's rounded corners, and overnight drain down from about 5%/h to about
2.7%/h.

### Upstream

| commit | what |
| --- | --- |
| `355d456a`, `b84d3179`, `16993cb8`, `e93cabde` | Built on upstream v4.44, v4.45, v4.46 and v4.47 in turn |
| `c419e133`, `4c92ff63` | Then on upstream main at `94e3d98da` |
| `6966ef29` | The ESP32 SoCs boot through upstream's `kernel_init()` |
| `3f837e9c` | RISC-V accepts apps built with a newer SDK minor version |

### Freezes and reboots

| commit | what |
| --- | --- |
| `e6cd26d5` | The tick alarm was retargeted 1 µs ahead when missed, which the counter passed before the load took effect; now at least 10 µs and checked. The ESP32-C6 super watchdog's write key was the C3's, so it was never switched off and reset-looped the watch |
| `344ad475` | The tick ISR cleared its source before the interrupt line's latched edge, so an alarm landing in between was never seen again. C3 too |
| `50deb689` | ESP32-C6: a light sleep that ended past the alarm's target left it never firing |
| `5a776945`, `73caf322` | ESP32-C6: idle restarts a tick alarm that is 2 ms overdue. The idle loop spun with a timeout due and no alarm, the "hung in IDLE" resets |
| `04439d8a`, `fc69a62a` | The RTC watchdog resets a hung watch; before, a hang lasted until the battery ran out. The busy-wait rate is set, so short delays are no longer zero |
| `0f652c42` | ESP32-C6: the kernel heap is 70 KB, 16 KB taken from the app segment. Notifications ran the 54.7 KB heap out and rebooted the watch |
| `cc876ffc` | ESP32-C6: the glyph buffer is Emery's 512 bytes. A store face's large font asserted on a glyph over 256 |

### Battery

| commit | what |
| --- | --- |
| `e322934a` | A long touch while the screen is dark is read every 500 ms. A sleeve on the glass kept the touch controller reporting 24 times a second for hours |
| `008fa98a`, `1c902244` | The accelerometer is read only after it reports motion |
| `1e6fdbcf` | ESP32-C6: an idle Bluetooth link may skip 15 connection events |
| `40148ac8`, `349c6bd2` | Settings → Display → Motion Sensor switches the accelerometer off completely |

### Motion

| commit | what |
| --- | --- |
| `36981206` | ESP32-C6: a flick or a raise of the wrist lights the screen |
| `db32be7e`, `d99b98aa` | Arm swings and wrist turns no longer light it; raises made sitting and at a natural angle do |

### Display and touch

| commit | what |
| --- | --- |
| `859a1758` | Emery apps get Emery's screen on the ESP32-C6, not its whole panel, so they are scaled like any other store app. They used to lay out into the rounded corners and be cut off |
| `9627357f` | Scaled apps fit inside the panel's 57 px rounded corners |
| `3f9a3928`, `4e46f8a2`, `46fc9ce4` | Legacy App Display gains Smooth (area-averaged) and Native fit; Smooth is the C6 default |
| `c3846e69`, `e9298a0a` | ESP32-C6: Smooth and Nearest scale at the panel's full resolution |
| `cfb4b62d` | Watch faces have their own setting, Legacy Watchfaces, separate from apps |
| `6d8d45ab` | A tap on a scaled app lands where it is drawn |
| `111dd33a` | A fast fling no longer scrolls a menu the wrong way: the velocity overflowed 16 bits and changed sign |
| `51fa0d1f` | Builds without app scaling compile `compositor_get_app_source` out |

### Diagnostics

| commit | what |
| --- | --- |
| `3cf39f55`, `d9d91aac` | `power stats`: run time and wakeups per thread, light sleep, screen time and wake causes |
| `cb5b57b8` | `sys resets` shows where the watchdog found the watch stuck, and the tick state |
| `def23e4b`, `5fc3453c` | `sys resetlog`: the last 32 reboot causes, kept in flash across a flat battery |
| `dcca39f3` | An out-of-memory reboot records the request, the free memory and the largest block |
| `d99c40b1` | `CONFIG_MALLOC_INSTRUMENTATION` builds on RISC-V |

### Checked on hardware

C6: a night on the wrist (7.5 hours, Motion Sensor on, iPhone) with no resets
and about 2.7%/h; a day on the wrist (12 hours) with no resets and about 3%/h;
a staged lost tick alarm caught and restarted (`sys tick_lose`); raise and
flick to wake while walking and sitting; store watch faces in each scaling mode;
menu flings in both directions.

**C3: builds and links, not run on hardware.** See the warning above.

### Known issues

- After hours connected, Bluetooth can drop every connection at the
  supervision timeout; turning airplane mode on and off does not clear it, a
  reboot does.
- About one boot in five after a USB reset stalls in the Bluetooth
  controller, and the task watchdog reboots it.
- `bt host_reset` asserts in the Bluetooth controller and reboots the watch.
- The glyph buffer fix `cc876ffc` is not yet confirmed on the face that hit
  it. The C3 still has the 256-byte buffer where Gabbro has 512.
- The battery cost of Motion Sensor on versus off is not measured yet.

---

## 2.7 — 2026-11-28

`release/2.7`, tagged `v9.9.9-r2.7`.

Steps and a battery level that can be trusted on the ESP32-C6. The watch now
counts steps from its QMI8658, and the battery level comes from a curve measured
on its 250 mAh cell instead of the AXP2101's built-in gauge, which ran off a
default model and was wrong on it. Over two runs at normal use the watch lasted
42.6 hours from full to low power mode at 2%, and about 6 hours more to standby,
about 48 hours in all.

### Steps

| commit | what |
| --- | --- |
| `af3929a6` | A driver for the QST QMI8658 accelerometer, batching samples through its FIFO |
| `cc0f5e1c` | The accelerometer manager runs on RISC-V boards that have a real accelerometer; it was skipped on all of them |
| `cbd4846d` | The ESP32-C6 uses its QMI8658 on I2C0, with the axes measured on the board. It stood in as a still, face-up watch before |

### Battery level

| commit | what |
| --- | --- |
| `9e4cea0c` | The ESP32-C6 has its own battery curve, measured from full to standby, where each percent is the same share of the runtime. It shared the Silk curve, which put the last 10% where the cell still had about half its charge |
| `3fdac9c1` | The AXP2101's state of charge is no longer used. It read high mid-range, then fell 1% every few minutes |
| `d10f6069` | A full charge reads 100% when unplugged, not 96%: charge complete only ever lowers the 100% point |
| `b747e11f` | `CONFIG_BATTERY_REST_WINDOW_MIN`: while discharging, the level is read from the highest voltage over a window, 20 minutes on the C6, so the sag under load is not kept as lost charge |
| `37c6d1f6` | `CONFIG_BATTERY_PERCENT_1_STEP`: the watch shows the level in 1% steps instead of 10%. On for the C6 |
| `a42c262c` | ESP32-C6: low battery warnings at 25% and 10%; the time-based defaults would fire at about 40% and 30% |
| `3a058d03` | ESP32-C6: charge at 125 mA, half of 1C for the 250 mAh cell; 200 mA fast |

### Battery history

| commit | what |
| --- | --- |
| `55749107` | The battery level and charger events are kept in flash across reboots: boots, unplugging, charging, charge complete, and every 1% on battery. `battery log` on the console prints it, `battery logclear` clears it |

### Console

| commit | what |
| --- | --- |
| `ee09efeb`, `2535a044` | ESP32-C6: the console takes input. The USB Serial/JTAG interrupt bits were wrong and no interrupt line was routed to it. **The C3 driver has the same wrong bits, unfixed** |
| `18bb820f` | Ctrl-C opens the shell prompt on RISC-V boards |
| `ac414f24` | Shell output is flushed once per write instead of once per byte, a USB packet each |

### Other

| commit | what |
| --- | --- |
| `a7b5ed6e`, `67029b78` | ESP32-C6: Settings offers Legacy App Display, to centre store apps or scale them to fill the panel. Centred by default, since scaling about doubles the battery drain while such an app is on screen. `CONFIG_APP_SCALING_DEFAULT_MODE` sets the default; other boards still scale |
| `af665b1e` | A failed I2C transfer logs the device's address |

### Checked on hardware

C6: steps counted on a walk of about 150 steps; two discharge runs, 22.9 hours
from full to 3659 mV and from there to standby, with the history log read back
after each; 1% steps on the watch; console input and long `battery log` output.

**C3: builds and links, not run on hardware.** `18bb820f` and `ac414f24` change
its console, and `55749107` adds the battery history to it; all untested there.

### Known issues

- Once, during the first walk, the Bluetooth controller asserted
  (`r_ble_lll_mmgmt_block_cnt_check:534`) and reset the watch. Not seen since.
- The watch stopped logging for about 8 hours on 22 November, probably a
  freeze, and rebooted once on USB on 23 November; neither has been explained.
- I2C writes on i2c0 failed once a second (`-5`) in one boot while charging.
- The bottom of the battery curve is from one run; the knee below 3.5 V was
  partly measured in low power mode.

---

## 2.6.1 — 2026-11-17

`release/2.6.1`, tagged `v9.9.9-r2.6.1`.

Fixes for the ESP32-C6 on top of 2.6, and a sound for notifications, since the
C6 has a speaker but no vibe motor. This build ran 47 hours on battery with a
phone connected, from a charge that was probably full to 0% at 3446 mV, about
2.1%/h, with the watch in light sleep 96.8% of the time.

### Fixed

| commit | what |
| --- | --- |
| `1d218d77` | ESP32-C6: a woken screen showed the time from when it went dark, for up to a minute. Frames written to the CO5300 while it slept were lost on wake. None are sent to a sleeping panel now, and the wake sends the current frame before the brightness comes up |
| `6b9c81ac`, `9ee18af3` | ESP32-C6: idle could sleep past a timeout set by a thread that ran between reading the next timeout and masking interrupts. It is read again with interrupts masked |

### Notification chimes

| commit | what |
| --- | --- |
| `c4b3b322` | On a board with a speaker and no motor, a vibe pattern plays as bell strikes: every step that would run the motor strikes at that time, higher and louder the stronger the step |
| `d29cbdd3` | Notifications chime with the pattern chosen for them in Sounds & Haptics, under the same rules as the vibe: nothing when the pattern is Disabled, in Quiet Time, or on USB |
| `e20ba445` | Sounds & Haptics previews the Notifications pattern on the speaker |

Mute Speaker and Volume in Sounds & Haptics apply. Incoming calls, the hourly
notice and disconnects stay silent.

### Checked on hardware

C6: a woken screen shows the current time straight away (after 28 minutes dark,
the current frame was on the panel 182 ms after wake); notifications chime on
battery; the 47-hour battery run above.

**C3: builds and links, not run on hardware.** None of these commits change its
behaviour.

---

## 2.6 — 2026-11-05

`release/2.6`, tagged `v9.9.9-r2.6`.

Battery life on the ESP32-C6 watch. With Bluetooth connected the 200 mAh pack
drained at about 7%/h before the Bluetooth sleep work; a build with all of it
except the button change drained at about 2.1%/h over 33 hours (about 77% to
9%, start figure approximate, normal use). The button change came after that
run and its saving has not been measured.

### ESP32-C6 power

| commit | what |
| --- | --- |
| `d99efd21` | The HCI task waits for the controller instead of polling every millisecond. **Also runs on the C3** |
| `c1d39603`, `dd07e38b`, `1411eec1` | Tickless idle, the CPU clock gated in `wfi`, and a tick counted only when a period has passed |
| `360da774`, `99926040`, `4f39891b`, `b8452182`, `889a8cc7` | Light sleep in idle gaps, on battery only |
| `74078ac8`, `22207903` | Light sleep with Bluetooth on, between radio events |
| `bc519b4b` | The modem domain powers down in light sleep with Bluetooth off |
| `1995b327` | The regulator drops to about 0.85 V in Bluetooth light sleep |
| `524013e6`, `bad2cfee` | The BLE sleep timer runs from RC_SLOW, so the XTAL and BBPLL stop in Bluetooth light sleep. Fork commits `2a6a085`, `2df2f26` on `Te-Dua/esp-hal` |
| `f847b8ea` | RC_SLOW is calibrated against the SYSTIMER and tracked for temperature drift, for the wall clock and the BLE timer |
| `7fbf8678` | The CO5300 panel sleeps while its brightness is zero |
| `9a443824` | AXP2101 rails nothing uses are switched off |
| `e2d112a1`, `a1f916c2`, `6514c2fd`, `e646cf24`, `b3959e04` | **PWR is read from GPIO18 on an interrupt**, through the key's transistor, rather than polled from the PMU over I2C, so idle buttons no longer wake the watch |

### Fixed

| commit | what |
| --- | --- |
| `94985b83` | ESP32-C6: asking for a GPIO pull-up set the pull-down, because the IO_MUX bits were off by one |
| `0492afc3` | esp-hal's stack guard watchpoint is off; it sat on an unrelated `.bss` word and fired once a debugger attached |
| `1d5f140c` | ESP32-C3: the link failed with IRAM overflowed by 1244 bytes, because the C6's light-sleep entry was built for it too |

### Other

| commit | what |
| --- | --- |
| `190597c3` | One event per burst of weather database writes. **Also runs on the C3** |
| `052769c9` | A Rust panic record names the file |

### Checked on hardware

C6: 9.4 hours on battery with a phone connected and no disconnects (before the
button change); a 33-hour run on battery; PWR click and hold, BOOT click, and
both waking a dark screen from light sleep.

**C3: builds and links, not run on hardware.** `d99efd21` and `190597c3` change
its behaviour and are untested there.

### Known issues

The link has dropped on supervision timeout with the BLE timer on RC_SLOW,
cause not found: 10 times in about 10 minutes in one early battery run with the
XTAL still on, and a few times in later runs, apparently while on USB. Runs after
that on battery had none. Up to a third of Bluetooth wakes came one connection
event apart with the BBPLL off, against a quarter with it on, which may be missed
packets.

---

## 2.5 — 2026-10-18

`release/2.5`, tagged `v9.9.9-r2.5`.

The port rebased onto upstream `main` (`6e85f0be`, 2026-10-17). 2.4 sat on an
upstream from 2026-09-08 and had fallen 1,021 commits behind; this release
carries the same work as 16 commits on top of current upstream. Upstream's
refactors in that window are absorbed: `src/fw` to `fw/` and top-level
`drivers/`, C23, the device model (`pbl_i2c_bus`, `pbl_gpio`), `PBL_SYSCALL`,
the `pbl` shell, the Kconfig-generated NimBLE config, per-board toolchains,
and upng/uzlib as submodules.

### Port changes from the rebase

| commit | what |
| --- | --- |
| `8366dbf5`..`8ed9e940` | The port regrouped by area: build, kernel, RISC-V backend, battery, drivers, SoCs, boards, BLE, interpreter, graphics, app cache, touch, shared firmware edits, docs |
| `294ef5a2` | **PNG resources are still streamed** from flash, so watchfaces with large backgrounds keep working on the C3. Upstream's upng became a submodule; the streaming decoder (`upng_load_stream()`) now lives in the `Te-Dua/upng` fork, branch `pebbleos`, behind `CONFIG_UPNG_STREAM` |
| `040b7594` | The ESP boot hooks (reset reason, brownout backoff, boot diagnostics) moved into `board_early_init`/`board_init`, so `main.c` is upstream's unchanged |
| `8ed9e940` | Console commands ported to the `pbl` shell (`arm load`, `arm install`, `mic_level`) |

### Fixed

| commit | what |
| --- | --- |
| `c53fd104` | **ESP32-C6: some apps never finished installing** (Time Traveler, every time at the same byte). esp-radio forwarded only the first mbuf of an inbound ACL packet; when the controller's 320-byte pool ran dry in a burst it chained 128-byte blocks, and NimBLE silently dropped the truncated packet. Fork commit `0b8fa0d` on `Te-Dua/esp-hal`. The C3 receives through a different path and was not affected |
| `95261f82` | **Selecting a row in an ARM app's SimpleMenuLayer crashed the watch** (illegal instruction). The item callback lives in the app's own array and was called as native code; it now goes through the interpreter. Both boards |

### Checked on hardware

C3: boots, syncs, PNG backgrounds (Digital Blue Layers, TamaTime), 70-minute
soak with no reboot. C6: boots, syncs, touch, app installs including Time
Traveler. The SimpleMenuLayer fix is not yet confirmed on either watch.

### Known issues

- C6: one reset from `event_service` asserting on a full event queue for a
  system task (non-release builds assert; release builds only log). The task
  and event type were not captured.
- C6: one blank screen with the USB console gone and the CPU idle, no reset
  recorded. Cause unknown.
- `GATT write failed (hdl 0x1b): 0x1a2` every 15 minutes is the ANCS
  alive-check and is expected.

---

## 2.4 — 2026-10-15

`release/2.4`, tagged `v9.9.9-r2.4`.

A second board: the Waveshare ESP32-C6-Touch-AMOLED-2.06. It boots, renders,
takes touch and buttons, pairs, syncs and installs apps, reports a real battery
percentage, plays sound and takes dictation, presenting to the phone as Emery.
Its write-up is `docs/development/riscv/esp32c6_port.md`.

Three Bluetooth bugs found there were in code the C3 shares, so the C3 gets
them too, and leaving an app that is slow to close no longer reboots either
watch. The C3 build was checked on hardware against this release: Bluetooth,
app installs and ARM apps.

### Fixed, both boards

| commit | what |
| --- | --- |
| `1b84b800` | **Large BLE writes were dropped.** esp-radio zeroed the packet-boundary flags of every outbound ACL packet, so the second fragment of any L2CAP PDU bigger than the controller's buffer reached the phone as a new PDU and both halves were discarded, on every retry. This was the long-standing `Rolling back from (N, 7)` stall, and dictation ending in "Timeout waiting for session result". Fork commit `25fca20` on `Te-Dua/esp-hal` |
| `f866a691` | **Reset loop once a phone connected.** esp-radio copies outbound HCI into a fixed 256-byte buffer with no bound, and the 256-byte ATT MTU this port asks for reaches 265 with headers: a Rust panic every ~20 s. Now bounded |
| `fcd28ba4` | esp-radio's per-thread semaphore table never freed a slot, so it filled; wakeups then went to semaphores nobody was waiting on and the radio hung |
| `6850f2d9` | `pbl_irq_unlock()` re-enabled interrupts unconditionally, even inside a section masked by other means. The outermost lock now restores the state it found. Every platform builds this; behaviour only differs when nested that way |
| `8296fc4a` | **Leaving an app that took over 3 s to deinit rebooted the watch** on RISC-V ("some apps install, some do not"). The force-kill check reads CONTROL.nPRIV, which RISC-V does not have. The app is killed instead |

### ESP32-C6 board

| commit | what |
| --- | --- |
| `3c8ff8eb`..`0f231653` | SoC layer, PLIC and PCR, 160 MHz, kernel tick, reset and fault records, 16 MB flash layout |
| `9b81b696`, `58a39193` | Port decisions shared with the C3 behind `CONFIG_SOC_ESP32`; no change for the C3 |
| `842b9e0b`..`1e84d10b` | CO5300 AMOLED over QSPI, rendering 205x251 pixel-doubled to 410x502; brightness is DCS `0x51`, not a backlight |
| `ff7f91e8`, `6a7307e5` | Frame time 107 ms to 18 ms: 80 MHz SPI, then rows over GDMA |
| `7492731f` | Flash read at 40 MHz dual-I/O instead of the ROM's 20 MHz single-bit, which nothing set without a bootloader. Launcher ~8 to ~30 fps |
| `678b9f31` | applib built at `-O2` |
| `c64af276`..`c79ba78c` | FT3168 touch: gestures become buttons, touch wakes the screen, every report is read (~79 per contact-second) |
| `190be667`, `9830aa8b` | **Physical buttons: BOOT is Select, PWR is Back.** Real press and release events, so holds, long presses and repeats work, which touch cannot do |
| `029360ee`, `81e58021`, `c29243f9` | I2C: SDA routing, state-machine reset, function clock in PCR, matrix input select |
| `3d6edb0f`..`e56cced1` | AXP2101: panel rails, and a real state of charge from its fuel gauge, also published over BLE BAS |
| `72acd4cf`..`745c71d4` | Bluetooth: controller and NimBLE host linked, one CPU line per controller interrupt, esp-radio timers on `new_timer` |
| `9fd7c717`, `34ba6b80` | Presents as Emery, and reports a recovery firmware so the phone syncs |
| `8ba514e7` | Apps get 64 KiB more heap: segment 161,320 bytes, from an idle kernel heap |
| `6a5b139d`..`0f12ae6a` | **Speaker and microphone**: ES8311 and ES7210 on I2S. Fixed the I2S setup that turned audio into noise, and a 100 Hz buzz from refilling blocks the DMA still owned |
| `185c6117` | Microphone data is handed up on the system task; tapping the mic in Checklist crashed |
| `38324aa1`, `3c4d8b2b` | **Dictation no longer starves the UI.** Speex encode 18.2 to 8.4 ms per 20 ms frame, from `-O2` and running from IRAM. Kernel heap now ~69 KiB against a measured peak of ~42 KB |

### Known limits, C6

The IMU and the external RTC are not wired. Up and Down are touch only. Mic
gain is fixed at 30 dB. Speaker and microphone together are unverified. The
PMU's long-press power-off on USB power alone is unchecked.

---

## 2.3 — 2026-09-30

`release/2.3`, tagged `v9.9.9-r2.3`.

Store watchfaces that could not run now do. Four were fixed here, each failing
differently -- a background that never loaded, one that rendered as garbage, a
crash loop, a missing clock -- and all for the same underlying reason: apps
built for a platform with more RAM than this board hands them.

Apps get 33% more heap than in 2.2, and none of it came out of the kernel heap.
Two real bugs turned up while reading the code around them, one of them a heap
overflow reachable from an app the phone installs.

### App RAM

An app's heap is the segment minus its own image, an 8 KiB stack and the 4 KiB
ARM guest stack, so it varies per app. For a small watchface:

| | 2.2 | 2.3 |
| --- | ---: | ---: |
| app segment | 75,776 | **95,784** |
| runtime half | 69,632 | 67,032 |
| heap, 2,592 byte app | 60,896 | **80,904** |
| kernel heap | 59,392 | 59,360 |

| commit | where the 20,008 bytes came from |
| --- | --- |
| `44732666` | `WORKER_RAM`'s 12,288 bytes. No worker can launch here -- the boot launch is compiled out on RISC-V, and a store app's worker is ARM code needing a second interpreter instance the port does not have. Kernel RAM is SRAM minus WORKER_RAM minus APP_RAM, so moving bytes between those two leaves the kernel heap where it is. `worker_manager_launch_new_worker_with_args()` now refuses a launch rather than asserting into a reboot |
| `f18c9b13`, `a9a85f51` | The TaskTimer pool, 192 slots to 64. Hardware peaks at 28 with a watchface running and a phone paired, so 64 is over twice what has ever been used, and exhaustion is fatal so the margin is deliberate. 5,120 bytes |
| `a9a85f51` | 2,600 bytes of the runtime half. `sizeof(AppState)` is 63,672 of it; what is left is reachable by nothing but a legacy 2.x app's 1-bit framebuffer, which needs about 3,054, and 3,360 remains for it |

That puts the app segment within 2,520 bytes of the 96 KiB apps had before the
kernel migration.

### Fixed

| commit | what |
| --- | --- |
| `9ea11ab4` | **The inflate destination had no bound at all.** `tinflate_uncompress()` wrote `*destLen` into `destRemaining` and `tinf_uncompress_dyn()` then overwrote it with `destSize` -- a field nothing ever assigns, read out of a freshly `task_malloc`'d struct. Nothing checked it either: the literal and match path decremented `destRemaining` without ever comparing it, and the match copy trusted its back-reference distance. The buffer is sized from a PNG's IHDR and filled from its IDAT, both inside an app the phone installed, so a malformed file wrote past it. `destSize` is assigned, every literal, match and stored block is bounded, and a distance reaching before the start of the output is rejected |
| `c3301a08` | `gbitmap_create_blank()` refused any circular bitmap that was not exactly panel-sized, because the check compared against `DISP_COLS`/`DISP_ROWS`. That is the same number on a watch whose apps are built for its own screen and not here, where a Chalk app is handed 180x180 on a 240x240 panel. An app reading the frame buffer's format and allocating to match got NULL, then dereferenced `data + min_x` on a row info whose `addr` was never set. The row table is now chosen by size, and `g_gbitmap_legacy_3x_data_row_infos` was already there for it |
| `c03ce926`, `45cce37b` | A PNG resource was loaded whole and held for the entire decode, so the compressed file and the inflated image were live at once -- 17,351 beside 67,860 for a full-screen background, against a heap of 73,184. Nothing reads the source backwards, so `tinflate` takes a refill callback and a 512 byte window and uPNG keeps only the head of the file resident. Peak fell to 70,952 |
| `d215a9cb` | The head window was then held across the big allocation for no reason: after the chunk walk, PLTE and tRNS have been copied out and the IDAT payload arrives through the stream. Releasing it first is worth 1,280 bytes at exactly the moment the heap is tightest, which is what got TamaTime's background to load |
| `2764c913`, `45e49d1c` | Sixteen SDK entry points carried a guest function pointer that nothing wrapped, so the firmware stored an ARM address and would later call it as native code. Fifteen needed only a mask bit -- the gesture recognizers, the dictionary and AppSync callbacks, dictation, the action menu, the draw-command and health iterators, the speaker finish callback, the custom animation curve. `number_window_create` and `menu_layer_legacy2_set_callbacks` needed real marshalling: their callback structs are over two words, which ARM passes by value and RISC-V ILP32 by reference, so the generic path read the first callback as the struct's address. The legacy2 one was the whole of SDK 2.x menu support |
| `14742dee` | `test_png` and `pdc2png` had not linked since the PNG failure logging landed in 2.2 -- `gbitmap_png.c` reports a CRC of the bytes a failed decode was handed and neither build had `lib/util/crc32.c`. Seventeen PNG tests were silently unbuildable |
| `79b9e5ee`, `a1bea702` | A stack figure added to the app exit report read a thread that was being torn down. Guarding the pointer was not enough -- it stays valid there, and walking the stack hangs the board anyway. The reservations are measured from tasks that are running instead |

### Added

| commit | what |
| --- | --- |
| `bccc4631` | The platform this watch presents to the phone is a Kconfig choice. The companion sends one slice per platform with assets sized for that platform's screen, so the choice decides how much heap an app expects: Chalk apps assume a 66 KiB segment, less than this board gives, and fit with room to spare; Gabbro apps assume 132 KiB. Gabbro is the default because an app is then handed the panel's own 240x240 and renders 1:1, where Chalk means 180x180 upscaled by 4:3 and every third row and column duplicated. Build with `-DCONFIG_ESP32C3_PRESENT_AS_CHALK=y` to compare. Four things have to agree or the phone gets contradictory answers: the metadata byte, the hardware-version string, the model string, and the watch colour -- which *is* the model, since `watch_info_get_model()` switches on it |
| `a174be50`, `cf9ab7e6`, `045d224a` | The Thumb decoder builds for the host. It was 2,900 lines sharing a file with the SDK bridge, so it could only be exercised by running an app on hardware; `arm_thumb_isa.c` knows nothing about the firmware and reaches outside itself three times. `tools/arm_isa_vectors.py` records machine states from a real ARM core and `tests/fw/test_arm_thumb_isa.c` replays 1,688 of them, diffing fifteen registers, the flags, memory and the program counter. Fragments that return run to a landing pad, which handles IT blocks and jump tables that a fixed instruction count cannot; those that branch away are single-stepped with the program counter compared |
| `21bbf164` | `tools/arm_abi_report.py` reads the built firmware's DWARF and jump table rather than a header, and reports NULL jump-table slots, struct arguments over two words passed by value, and struct returns of five to eight bytes -- each against what the bridge handles, so it is empty when the bridge is complete. It is, apart from the fourteen NULL slots, which match stock PebbleOS exactly and are not a gap |
| `7fa04540`, `bd3377c8` | A failed PNG allocation reports the size it wanted against the heap's use, peak and total; a faulting callback reports its entry point, the arguments it was handed and r0-r7. Both read lock-free fields only, which is what makes them safe: `heap_calc_totals()` takes the heap lock and walks the block list, and calling it from applib hangs the watch |
| `064e4ba6`, `ef7ebe28` | The kernel heap's peak and the kernel stacks' untouched bytes are reported when a process exits. 59,360 bytes of kernel heap and 16,644 of stacks had never been measured here, because `pbl_analytics_external_collect_stack_free()` sits inside a block ending `#endif /* !CONFIG_RISCV */`. Measurement only; nothing is resized on it yet |
| `36299bb3` | `docs/development/riscv/esp32c3_flashing.md` describes the build and flash that exist now, including two console behaviours that otherwise read as a dead watch |

### Known open

Gabbro apps are authored for a 260x260 screen and handed the panel's 240x240,
so one that assumes the platform's geometry rather than reading its layer
bounds sits ten pixels off. Cropping full-screen art at decode would fix it
cheaply; giving apps a 260x260 framebuffer would fix it completely and costs
about 10 KiB of every app's heap. The kernel heap and stack figures now being
logged are what decides whether the second is affordable.

`CONFIG_SERVICE_ACTIVITY` is on with no accelerometer on this board, holding
1,152 bytes of `.bss` and whatever it takes from the kernel heap. Untested.

---

## 2.2 — 2026-09-17

`release/2.2`, tagged `v9.9.9-r2.2`.

Store apps built for other Pebbles run correctly on this port, and large ones
fit. Seven of the fixes are in the ARM interpreter, where a mis-decoded
instruction made an app compute or branch wrongly without ever failing; the
rest are the three separate reasons an app could not install or could not
allocate once it had.

**This release is not an over-the-air upgrade.** The flash map changes, so a
device has to be reflashed in three steps and comes up empty -- see
"Reflashing" below.

### Fixed

| commit | what |
| --- | --- |
| `c7df8c47` | `TBB`/`TBH` with a PC-relative table word-aligned the table base. `Align(PC,4)` is right for a literal load and wrong here: a `tbb` at an odd halfword read every entry two cases early, so a `switch` ran the wrong arm. A calculator's `x` key did `+`, `/` did `-`, `+` did nothing and `-` crashed the app. Which switches broke depended only on where their tables landed, which is why digits worked and operators did not |
| `c7df8c47` | 16-bit data-processing instructions set flags inside an IT block. They share encodings with their flag-setting forms -- `moveq r0,#11` and `movs r0,#11` are both `0x200b` -- so the `eq` arm cleared `Z` and the `ne` arm after it ran too. Both arms of every `ite` executed |
| `c7df8c47` | Shifts produced no carry-out and `RRX` consumed none. Soft-float carries 64-bit intermediates through `lsls`/`adcs`/`rrx` chains, so every shift dropped a mantissa bit |
| `c7df8c47` | Shift-by-register used the whole register as the amount instead of bits [7:0], so `r5 = 0x100` shifted by 32 rather than not at all |
| `c7df8c47` | `REVSH` reversed an unmasked `(src >> 8) | (src << 8)`, dragging byte 2 into the result; `STM` skipped writeback when the base register was in the reglist, which is an `LDM` rule |
| `c7df8c47` | Three encodings were missing outright, each of which faults a real app: `ldr.w`/`ldrb.w` with a negative PC offset -- how the compiler reaches a literal pool placed behind the code -- the flag-setting shift-by-register forms, and `PLD`/`PLI` |
| `2301fc3e` | Rendering scaled a larger-than-panel app by default while tap mapping was off by default, so an app hit-tested taps against controls it had drawn somewhere else. The error is zero at the top-left and grows downward, so the lower rows of a keypad pressed the row above. The mapping now follows the render mode and reads the app's own framebuffer size |
| `6f804c77` | `tinf_decode_trees` never checked its allocation: on a full heap it wrote through NULL and inflated garbage, and uPNG reported that as a malformed file. An app whose heap was exhausted was told its PNG was corrupt |
| `67a01609` | `sizeof(AppState)` is 63,672 against a 79,872 byte reservation, leaving 16,200 bytes reachable by nothing. Ten kilobytes of it go to the app segment, where the heap comes from; the halves still sum to 145,408 so the kernel region does not move. A 46 KiB watchface went from 6,816 bytes of heap, too few to decode its own bitmaps, to 17,056 |
| `8c7a0348` | Nothing freed filesystem space before a fetch, and the only cleanup ran after a *successful* install -- so once the filesystem filled, every fetch was refused at init and nothing ever freed anything again. Space is now freed before the request, and again at `put_bytes` init where the object's real size is first known |
| `ee6d9fc6` | The firmware slot held 2048K for a 1300K image while an 832K filesystem could not fit one store app beside the databases. The slot is 1536K and the filesystem 1344K |

### Added

| commit | what |
| --- | --- |
| `fb5b0443` | The interpreter reports each SDK entry point an app reaches **by name**, with whether the bridge wraps its callbacks or its 8-byte return. Fourteen jump-table slots are NULL -- exports removed upstream -- and are named too, so "jumped to address 0" reads as "called `app_message_out_send`" |
| `fb5b0443` | `tools/arm_compat_report.py`: of 52 SDK entry points carrying a function pointer, 35 are wrapped and 17 are not. An app using one of the 17 hands the firmware an ARM pointer it will later call as native code |
| `ebc2d235` | PNG failures carry the decoder's verdict, its source line, the byte count and a CRC of the bytes it was handed -- which distinguishes a storage problem from a decoding one |

### How the interpreter bugs were found

By differential testing rather than by reading the ARM ARM. Two harnesses,
both comparing against `unicorn`, a real ARM core: one runs a soft-float
routine out of the app's own binary with random operands, the other executes
every distinct instruction encoding in a pbw from an identical machine state
and diffs all 15 registers, the flags, memory and PC. Final run: 19,286
single-instruction cases and 16,000 soft-float calls, no disagreement.

Two lessons are worth keeping. Compare against the hardware, not against
IEEE -- libgcc's soft-float is about 1 ULP off on `large - tiny`, and hours
went into chasing that before Unicorn showed the same answer. And PC has to be
in the comparison: without it the harness cannot see a jump table at all,
which is exactly how the `TBB` bug survived a clean sweep.

### Reflashing

The filesystem and resource bank both move, so the firmware alone is not
enough. With the watch in the bootloader:

```sh
esptool --chip esp32c3 --port /dev/ttyACM0 --baud 921600 --after no-reset \
    erase-region 0x2a0000 0x150000
esptool --chip esp32c3 --port /dev/ttyACM0 --baud 921600 --after no-reset \
    write-flash --flash-size 4MB 0x190000 build/system_resources.pbpack
esptool --chip esp32c3 --port /dev/ttyACM0 --baud 921600 --after watchdog-reset \
    write-flash --flash-size 4MB 0x0 build/pebbleos.bin
```

The watch comes up with no pairing, apps or settings: bonding lives in the
filesystem, and the filesystem is erased. Skipping the erase leaves PFS trying
to read the previous layout's remains; skipping the resource write leaves the
bank empty and no system resource loads.

### Known open

A store watchface renders its bezel, text and bitmaps but never draws its
hands. Resources, heap, the OS-call bridge, stack-argument marshalling,
callback wrapping and animation progress were each ruled out by measurement:
the app draws 16 primitives per frame and never asks for the hands. Whether
this is ours is still unestablished -- deciding it needs the same app rendered
by stock firmware for comparison.

---

## 2.1.1 — 2026-09-12

`release/2.1.1`, tagged `v9.9.9-r2.1.1`.

Fixes a hang shipped in 2.1 and two reasons an app fetched from the phone
could never start. **2.1 should not be used** — the watch stops responding
entirely, and only a reset brings it back.

### Fixed

| commit | what |
| --- | --- |
| `61cab89d` | The SPI2 completion poll allowed 100000 iterations as a backstop that was never meant to be reached. The BLE blob ungates SPI2's peripheral clock behind us, which 2.1 already works around by re-asserting the clock at the start of each frame -- but when it happens mid-frame every remaining chunk pays the full spin. A frame is about 1900 chunks with two polls each, so the display path burns hundreds of millions of iterations with every other task behind it, and repeats on the next frame. The bound is now 5000, a transfer that fails is recorded, the frame is abandoned where it stopped, and the next frame reconfigures |
| `791e151c` | The app fetch progress window subscribes BACK, UP and SELECT to the same cancel handler. With buttons that is odd; where every gesture becomes one of those buttons, a tap on the progress screen aborts the download, and the app is re-requested and tapped away again forever. Only BACK cancels where touch is the only input |
| `791e151c` | The fetched app is launched by the success animation's stopped handler, so an animation that never finishes strands a fully-downloaded app on the progress screen. A fallback timer launches it instead, latched so both paths cannot fire |
| `30f3073d` | App cache evictions were logged at DBG, so an app that installs and is immediately re-requested showed as a fetch loop with no cause. They are INFO now, with the size and remaining space at install |

### How the hang looked

Worth recording, because none of it pointed at the display: the console went
completely silent -- not even the BLE chatter that never stops -- and esptool
could not write to the port at all (`Write timeout`), because the firmware had
stopped draining its USB endpoint. The chip itself was fine and answered a
reset driven on the strap lines. A spin inside the render path with everything
queued behind it looks exactly like a dead watch.

### Still open

The app cache evicting a freshly installed app is suspected but unproven --
the filesystem is 896K and the reserve the cache keeps free is 128K, so
installing several store apps in a row can push each one out as the next
arrives. The logging added here is what will name it the next time an app
re-downloads itself.

---

## 2.1 — 2026-09-12

`release/2.1`, tagged `v9.9.9-r2.1`. **Superseded by 2.1.1**, which fixes a
hang this release introduced.

Touch. 2.0 inherited upstream's touch navigation and could not use any of it:
the gate that arms it was never called on this port, and the sensor was never
asked for the samples the recognizers read. Both are fixed here, along with
the display path that made the result feel slow, and the watch is now driven
entirely by the screen.

### Touch navigation reaches the watch

| what was wrong | effect |
| --- | --- |
| `shell_prefs_init()` skipped its touch block on RISC-V | `touch_nav_set_enabled()` never ran, so no twin subscribed and every touch was dropped at the first line of the dispatcher |
| IrqCtl bit 4 was written as EnChange; it is EnMotion | the chip interrupted only on its own recognized gestures, so pan, fling and swipe had no samples to measure and could never complete |
| the touch panel's x runs opposite the display's | BACK and SELECT were mirrored, and taps landed in the wrong action-bar zone |
| contacts never ended | a liftoff edge arriving while the interrupt is masked is lost, so the next swipe was appended to the last one and measured from a stale touchdown |

The last is the one that made gestures feel unreliable rather than absent:
every gesture that worked lasted about 200ms, and every one that failed lasted
two to thirteen seconds because it was two gestures glued together.

### Places that had no touch at all

The touch service declines watchfaces, and third-party apps are left out of
touch navigation unless they opt in. Both are deliberate upstream choices that
assume buttons exist. Here they meant the watchface could not be left and a
store app could not be escaped.

- The kernel touch twin now drives the watchface when no modal is focused, with
  its effects pointed at the watchface's click manager: tap opens the launcher,
  swipes become the buttons they stand for.
- Every app participates in touch navigation. An app that drives touch itself
  still overrides the bridge through its raw subscription.

Both are gated on the new `TOUCH_ONLY_INPUT`, which marks a watch with no
buttons. Boards with buttons compile the predicates to constant false.

### Scrolling is a setting

Settings -> Display -> **Scrolling**, cycling three modes:

| mode | behaviour | redraws |
| --- | --- | --- |
| Steps | a swipe is one button press | one per gesture |
| Drag | content follows the finger, settles where it left | one per sample |
| Drag + Fling | drag plus momentum | per sample, and after liftoff |

Stored as `touchScrollMode`, latched per gesture. With navigation switched off
entirely the driver falls back to translating gestures into button presses
itself, which is how this board navigated before upstream had touch at all --
and the answer to 2.0's known issue about the two input models overlapping.
They no longer run at once.

### The panel is no longer bit-banged

The GC9A01 sat on three pads that are this chip's own SPI2 pins, driven by
hand: two GPIO register writes per bit, 1.84 million per frame, 134ms of
pinned CPU for a screen that then sat still. Driving it from SPI2 costs about
fifteen thousand register writes and **37ms a frame**.

Two faults had to be found first. The module clock select was left on its
default, which gave SPI2 no clock: its APB-domain registers read back
correctly, but `CMD.USR` lives in the module clock domain and never latched, so
every transfer completed instantly having shifted nothing. And one of the
prebuilt Espressif blobs the BLE bring-up pulls in clears peripheral
clock-enable bits behind us, which the backlight driver already works around
for LEDC; while SPI2 is ungated its registers read as zero and every write
vanishes.

### Boot loop

`shell_prefs_init()` opened the shell preferences file without the preferences
lock while the BlobDB settings writer takes it. A phone that connects during
bring-up -- which this board does every boot -- made the two race, and PFS
refusing the second open is a croak, not an error return. Pre-existing
upstream; it needed a watch that connects this fast to surface.

### Gesture thresholds are a board setting

Tap duration and drift, swipe duration, length and straightness now come from
Kconfig with upstream's numbers as defaults. This board reads its sensor at
roughly 40 samples a second and spends part of every window on pipeline
latency, so right-swipes were being thrown away at 306ms against a 300ms cap
and a single off-axis sample failed the straightness test.

### Known issues

- The launcher is slow to scroll. `window_render` costs 200-250ms there
  against 6-100ms elsewhere, because every visible row redraws its app glance
  on every frame. The panel is no longer the bottleneck; this is. Steps mode
  avoids it by redrawing once per gesture.
- Force-quit (BACK held) and quick launch (a button held) have no touch
  equivalent. Both need a hold gesture the recognizers do not model.
- Opening the USB serial port resets this chip, and DTR is wired to BOOT, so a
  reset taken that way often lands in the ROM download loader with the screen
  dark. Flash and reset with `--after watchdog-reset`; see
  [ESP32-C3 Flashing](development/riscv/esp32c3_flashing.md).

---

## 2.0 — 2026-09-09

`release/2.0`, tagged `v9.9.9-r2.0`.

The port moves onto current upstream. 1.6.1 was 599 upstream commits behind and
built with waf on a FreeRTOS that upstream has since deleted; this release sits
directly on `upstream/main` with 30 commits on top.

Nothing about the board changed. It is the same watch, rebuilt on a different
foundation, and the reason for a major bump is that everything under the port
was replaced at once.

### What changed underneath

| what | from | to |
| --- | --- | --- |
| build system | waf | CMake + Ninja |
| kernel | FreeRTOS (forked for RISC-V) | upstream's native kernel |
| RISC-V context switch | the FreeRTOS port layer | `kernel/arch/riscv`, ours |
| base | 599 commits behind | `upstream/main` |

The FreeRTOS fork is gone. It existed only to carry `portable/GCC/RISC-V`, and
the kernel that replaced it needed a RISC-V backend instead: 451 lines
implementing the 14-function contract in `kernel/arch/arch.h`, plus the trap
entry and context switch.

### What upstream brings

599 commits, of which the port can use: touch navigation and the recognizer
framework, which 1.6.1 did not have at all -- inertial fling on liftoff,
rubber-band overscroll with spring-back, a transient scrollbar while dragging;
alarms that fire when missed and survive a clock change; per-mode backlight
intensity floors; notification timestamps on round displays; weather units and
localisation. The AW86225 vibration work does not apply -- this board has no
motor.

### Fixed on the way

Seven faults in the new kernel backend, none of which the compiler could catch:

| what | why it mattered |
| --- | --- |
| `mtvec` needs 256-byte alignment | the C3 masks the low bits, so a 16-byte-aligned table left `mtvec` short of it and the first trap ran whatever preceded the table |
| the trap handler cannot recover its frame from `sp` | inside it `sp` is its own frame; the ecall advance wrote into locals and `mret` returned onto the same ecall forever |
| a switch request must not switch | the kernel asks under its own irq lock and drops it right after -- that is when Cortex-M's pended PendSV fires |
| traps had no stack of their own | Cortex-M uses MSP; this core has one stack pointer, so every trap nested onto the interrupted thread and overflowed KernelMain's 4 KiB into the kernel's globals |
| FreeRTOS semaphores are queues | `xSemaphoreGive`/`Take` are macros over the queue calls, so the BLE controller reached a semaphore through them and read it as a msgq whose wait list was heap poison |
| the trap exit was not atomic | dropping the depth before picking the next thread let an interrupt believe it was outermost and park an interrupt-stack pointer into the running thread |
| GPIO and I2C interrupts were dropped | the FreeRTOS vector table called their ISRs from assembly; neither driver registers with the interrupt-matrix dispatcher, so every I2C transfer timed out and touch was dead |

The fourth is the one that mattered: it alone produced most of the symptoms
chased as separate faults.

Also fixed: `.sdata`/`.sbss` were never initialised, because upstream's linker
script is ARM-only and RISC-V's small-data sections fell outside the ranges
startup copies and zeroes; every small global held garbage. `AppState` was 184
bytes larger than the segment the board gave it, so no app could start. The
kernel heap ran out during a phone's GATT discovery. The backlight defaulted to
half brightness, which on this panel is barely visible.

### Known issues

- Apps get 142 KiB of RAM where 1.6.1 gave 192. Measured, not guessed: with a
  phone paired the kernel heap peaks at 87% of what is left, and every larger
  app segment was tried. 1.6.1's figure was only possible because FreeRTOS
  allocated queues and task stacks from its own heap rather than this one.
- Double-tap does not open an app. The port injects button events for CST816
  gestures -- swipe up/down become UP/DOWN, a click becomes SELECT -- and
  double-tap emits only the gesture, which upstream's touch navigation expects
  to drive the UI directly. The two input models overlap and double-tap falls
  between them.
- `qemu_riscv` does not link. It has no memory geometry and never has.

---

## 1.6.1 — 2026-08-30

`release/1.6.1`, tagged `v9.9.9-r1.6.1`.

Fixes the app scaling shipped in 1.6, which crash-looped the watch. **1.6
should not be used** — it boots to a blank screen with a legacy watchface
installed.

### Fixed

| commit | what |
| --- | --- |
| `8baa17cd` | `framebuffer_get_as_bitmap()` chose the circular row-info table from `fb->size` but took bounds and stride from its `size` argument. `compositor_get_app_framebuffer_as_bitmap()` passes the size `app_manager_get_framebuffer_size()` reports at that moment, which is the full display whenever no app md is set — during a launch transition, for instance. A legacy app then paired the 180-entry table with 240x240 bounds, and `data_row_infos[y]` read past the end of the table for y >= 180, handing back a wild pointer. Only the scaling path walks per-row info for every row, so nothing hit it until 1.6 turned scaling on. Shared graphics code: any platform passing a size other than `fb->size` had the same latent bug |

### How it was found

No console on this board, so it was bisected on hardware. Scaling compiled in
with the bezel default: stable. The scaling loop writing a constant to the
destination: stable. The same loop reading the source: crash loop. That put it
in the source row info rather than the scaling arithmetic, which had read as
correct.

---

## 1.6 — 2026-08-30

`release/1.6`, tagged `v9.9.9-r1.6`.

> **Superseded by 1.6.1.** The app scaling below crash-loops the watch with a
> legacy watchface installed. Use 1.6.1.

Interpreted apps render their text correctly for the first time, and the watch
stops shutting itself down on a battery level it cannot measure. Both of the
interpreter bugs below were found by disassembling a store watchface rather
than by reading firmware — every theory drawn from the firmware alone was
wrong.

### Fixed

| commit | what |
| --- | --- |
| `cc623a7e` | **The interpreter never computed carry or overflow.** `prv_set_nz()` wrote N and Z only, so unsigned conditions read a stale carry and the range check every compiler emits — `sub`/`cmp`/`bhi` — never took its branch. A watchface uppercasing its date subtracted 0x20 from *every* byte: "Sun, Aug 30" drew as `3UN !UG`, and the digits landed on 0x10-0x19, which have no glyphs, so the clock vanished. This was never about text: every `bhi`, `bls`, `bcc`, `bcs` and all `adc`/`sbc` arithmetic in every interpreted app was wrong |
| `b1dd6492` | **Half of all string literals were replaced by callback trampolines.** `prv_wrap_guest_fn_args()` wrapped any *odd* argument word, guarded only by a code-range check covering the whole image including `.rodata`. String literals are byte-aligned, so roughly half sit at odd addresses. `strftime` received a thunk instead of `"%d"` and formatted nothing, leaving the previous month in the shared buffer: `SUN, AUG AUG` with no digits. Replaced with a table of which arguments are genuinely callbacks |
| `1fba2933` | **The watch reset itself every two hours on battery.** With no voltage sense, the charge level is modelled as time on battery — 200mAh over an assumed 100mA draw, which is exactly 7200 seconds. At 0% `battery_monitor` read critical and called `enter_standby()`, and with no PMIC that is a hard reset. The model lives in `.noinit` and survives it, so every later boot re-entered critical on the 2-second first-run timer, turning one false shutdown into a reset loop |
| `5a689b72` | The modelled level is no longer reported at all. A constant nominal replaces a countdown to an arbitrary deadline; the model still runs and checkpoints to flash, which is the only way this watch's real runtime is ever learned |

### Changed

| commit | what |
| --- | --- |
| `79b7782d` | Legacy apps are scaled up to the panel instead of sitting in a bezel. Chalk apps render at 180x180 on a 240x240 screen; the compositor already had nearest and bilinear paths behind `CONFIG_APP_SCALING`, which this board never enabled. Settings > Display switches modes at runtime |

### Verified on hardware

Mario Time (chalk slice, SDK 5.86) renders its date and clock correctly and
fills the screen. The two-hour reset was reproduced and traced by its own
arithmetic: after a brief reconnect the watch ran for exactly the five minutes
that the charge-recovery rate bought back.

### Known issues

The USB-Serial-JTAG console is silent once the watch is idle:
`uart_write_byte()` never sets `WR_DONE`, so output only escapes when the
64-byte FIFO fills. Two attempted fixes both hung the boot and were reverted;
a RAM ring buffer dumped on demand is the next approach. Every diagnosis in
this release was made without it.

---

## 1.5 — 2026-08-29

`release/1.5`, tagged `v9.9.9-r1.5`.

Recorded retroactively: this release was branched and shipped but never
tagged or written down. BLE reliability during app installs, the memory
headroom to support it, and a faster display path.

### Fixed

| commit | what |
| --- | --- |
| `0f32a0d3` | The HCI transport dropped ACL packets when the NimBLE host could not keep up, disconnecting BLE mid app-binary transfer. Added backpressure so the RX task blocks on an empty pool, and grew the pools |
| `82e7a7f4` | NimBLE would not build: `riscv64-elf-gcc` ships no sysroot, so host sources including `<errno.h>` failed. Added a minimal header, and fixed the BT startup order |
| `82fad99a` | `kernel_zalloc` failed during PutBytes transfers — full service init, the 32-buffer ACL pool and the interpreter together left no headroom. SRAM raised 320k to 360k of 384k usable, app segment to 64k |
| `54744d01` | Watchfaces with several animated, scroll or menu layers registered more than 32 ARM callbacks; past that, callbacks fell through as raw ARM addresses and crashed on first use. Doubled to 64 |

### Changed

| commit | what |
| --- | --- |
| `09549864`, `9123d17f` | Display and animation throughput: unrolled bit-bang SPI with direct GPIO writes, a colour LUT, one panel window per frame instead of per row, and an animation delay floor replacing the giveback that had ratcheted animations down to 5 fps |

---

## 1.4 — 2026-08-25

`release/1.4`, tagged `v9.9.9-r1.4`.

Third-party ARM apps run on this RISC-V watch, install from the phone, and talk
to it. The Thumb interpreter comes from PebbleOS-RISC-V `riscv-arm-compat`
(`9bedfe77..e26cc4ef`); the interpreter itself needed no changes.

### Added

| commit | what |
| --- | --- |
| `00559f0a` | The Thumb interpreter and the ARM/RISC-V SDK bridge, ported to hardware. Guest Thumb runs interpreted; calls leaving the guest map become native calls through the jump table, and guest function pointers handed to the SDK are wrapped so callbacks re-enter the interpreter. The QEMU plumbing from that branch is not included |
| `6dea52ee` | Sideload a prebuilt store slice from `apps/pbw/<name>/`, selected by `ARM_SIDELOAD_APP`, so a real .pbw can be tried without an app store |
| `64008d11`, `829c304c`, `72c73917` | Persistent storage, the app cache, notifications, alerts, alarms, wakeup and app glances -- all of it stranded behind the RISC-V early return since this board had no filesystem |
| `a65d6980` | The interpreter rejects OS call targets that cannot be code instead of jumping to them. A stray guest pointer used to take the whole watch down |

### Fixed

| commit | what |
| --- | --- |
| `fac6b435` | **Apps could not talk to the phone.** The launch announcement was compiled out on RISC-V, so the phone was never told which app was running. Its companion starts an app's PebbleKit JS only on that announcement, so no JS ever ran and nothing answered -- every app showed a connection error while its UI worked. Broken on both iOS and Android |
| `a9fc8697` | **App messages went nowhere.** `app_outbox_service_init()` ran but `app_message_sender_init()` did not, so apps wrote into an outbox with no consumer. Open, write and send all reported success |
| `1243fe66` | **Installing from the phone failed.** The ACL pool held 10 buffers; the Android companion emptied it 106 times in one burst and PutBytes timed out. Now 32 |
| `b5d690ca`, `ad9553b6` | **Kernel heap was ~99% full at boot**, which is why the buffer fix above first ran the watch out of memory. Reclaimed the 12k worker region (workers never launch here) and 3.4k of LE Audio buffers for a feature compiled out: 64.0k to 78.5k, 72.1k after the ACL pool |
| `6c89035d` | The app cache kept 4MB free on a 896k filesystem, so every install was evicted moments later -- phone installs included |
| `ee2c1682` | A sideloaded app launched App Fetch instead of running: no cache entry, and re-inserting a known UUID read as an upgrade that deleted the entry again |
| `a9d01909` | Flash erases starved the radio until the link dropped mid-transfer |
| `dcf7d21d`, `b8d67a50` | Two upstream workarounds removed: a windowless guest was kept alive forever (back is a left swipe here, so leaving an app stranded the watch), and `app_window_stack_pop_all` was swallowed |

### Verified on hardware

PebGoBrrrr (gabbro slice, 5784 bytes, 19 relocations) and Abfahrt! (15k) run
interpreted, draw their UI, take callbacks back into ARM and exit cleanly. The
Calculator installs from the phone over PutBytes and runs. App messages leave
the watch, are acknowledged, and the phone's JS replies.

### Known issues

- The OS call bridge special-cases each callback-taking SDK function by
  address; an unshimmed one fails quietly. Guest callbacks share one fixed
  stack at the midpoint of a 4k guest region.
- Something still produces a bad guest function pointer -- the Calculator
  branched into its own heap. `a65d6980` contains the damage; the cause is
  unknown.
- Interpretation is roughly 20-60x slower than native on a 160MHz core that is
  already bit-banging the display.
- The kernel heap is still tight, and the 57.6k framebuffer dominates RAM.
- Attaching a charger resets the watch (carried over from 1.1).

## 1.3 — 2026-08-23

`release/1.3`, tagged `v9.9.9-r1.3`.

Weather works, and the phone's app locker populates. Both were blocked by the
same thing: the companion app had never considered this watch fully connected.

### Fixed

| commit | what |
| --- | --- |
| `c41a84b4` | **The phone never synced anything.** A watch that reports no recovery firmware is treated as broken -- `PebbleConnector` puts the connection into recovery mode and returns *before* it initialises the blob databases, the locker or app fetch. This board has no PRF image, so it reported none, and the app quietly did nothing for the entire life of the port. It now reports the running firmware in the recovery slot |
| `6e15750a` | The hardware platform byte was the Gabbro *emulator* value `0xf2`, which the app's revision table does not contain; it falls back to Emery, so a round 240x240 watch was taken for a rectangular 200x228 one and every app in the locker read as incompatible. Now reports `getafix_dvt2` (21) |
| `ed545963` | Log the capability flags sent to the phone, printed as two halves -- the dehasher renders a single 64-bit argument misleadingly, which cost an hour of chasing a bit that was set all along |

### How this was found

The phone's `capabilities` word was a red herring: the app leaves its own
`SupportsWeatherApp` bit deliberately unset (`LibPebbleModule.android.kt`) and
gates on the **watch's** bit instead, which was correct all along. Logging every
inbound Pebble Protocol endpoint showed negotiation reaching app-run-state and
stopping dead, with nothing on `0xb1db` or `0xb2db`. Reading the app source
(`coredevices/mobileapp`, `libpebble3`) turned up the recovery-firmware check
sitting between negotiation and `blobDB.init()`.

### Known issues

- **The watch claims a recovery firmware it does not have.** Nothing falls back
  to it, and a firmware update that tries to reach one will not find it.
- Apps in the locker are authored for Gabbro's 260x260 screen; this panel is
  240x240, so layouts are cropped rather than scaled.
- Attaching a charger resets the watch. Cause not yet captured (carried over
  from 1.1).

## 1.2 — 2026-08-23

`release/1.2`, tagged `v9.9.9-r1.2`.

The watch can finally accept what the phone sends it. Every blob database write
from the phone had been rejected since the port began, silently.

### Added

| commit | what |
| --- | --- |
| `dd36cece` | Blob database endpoint enabled. It answers `TRY_LATER` until `blob_db_enabled(true)` runs, and that only happens through the runlevel table, which `services_set_runlevel()` skips on RISC-V. Nothing the phone sent -- pins, reminders, notification prefs, app glances, weather -- could ever be stored. The reject path logged nothing, so the watch looked idle rather than closed; it now logs deferred messages |
| `dd36cece` | Weather service started, so blob database updates are noticed as they arrive rather than only when the app is opened |
| `1810a8fd` | The watch identifies itself as `gabbro` instead of `XXXXXXXX` / `qemu`, which is what made companion apps show it as an unknown platform |

### Fixed

| commit | what |
| --- | --- |
| `2c9201ab` | Weather app reported no location information while holding forecasts. The location ordering and the nominated default both live in watch app prefs, which arrive from the phone alongside weather; without them every stored forecast was skipped as having "no known ordering". Falls back to insertion order and to the first stored location. The launcher gate on the phone's `weather_app_support` bit is also lifted on this board |

### Known issues

- **The phone does not send weather.** Verified on hardware: the watch side is
  complete -- a forecast injected directly into `weather_db` renders correctly
  in the app -- but the companion app reports `capabilities=0x8391331`, with
  `weather_app_support` (bit 11) clear while neighbouring bits are set. The
  Pebble protocol has no watch-initiated pull: `sync.c` only pushes dirty items
  to the phone, so weather arrives only if the phone volunteers it.
- Settings blob database sync retries every 30 seconds and times out; the phone
  does not report `settings_sync_support` either. Harmless, but it logs.
- The other databases are now doing real flash writes for the first time on a
  board whose filesystem is only a release old.
- Attaching a charger resets the watch. Cause not yet captured (carried over
  from 1.1).

## 1.1 — 2026-08-23

`release/1.1`, tagged `v9.9.9-r1.1`.

Battery: the watch reports a charge level that means something, and the screen
stops burning power when nobody is looking at it.

### Added

| commit | what |
| --- | --- |
| `811b7e6e` | Battery charge estimate. The cell cannot be measured on this board -- every ADC pin is taken, there is no divider, and the ESP32-C3 has no internal supply channel -- so this counts time on battery against expected runtime and reports it through the existing discharge curve, which brings the battery UI, low-battery warning and critical shutdown to life |
| `7eaecfb3` | That estimate calibrates itself, and the calibration survives a flat battery: it checkpoints to flash as it discharges, so the next boot learns what the watch really managed. Measured on hardware at **125 minutes** on a 200mAh cell, against a starting guess of 120 |
| `561eee5a` | Screen off after ten seconds, touch to wake. The backlight is the largest continuous load on this board and it had been lit permanently |

### Fixed

| commit | what |
| --- | --- |
| `b665ef67` | `display_init()` repointed GPIO3 away from the LEDC backlight driver and drove it high, pinning the backlight on for the life of every boot. Also `light_allow()` was never called, and `shell_prefs_init()` was skipped on RISC-V, so every preference sat at zero rather than its default -- backlight intensity included, which is a blank screen |

### Known issues

- Partial PWM does not dim this panel: GPIO3 appears to drive the enable pin of
  a constant-current LED driver, so it restarts on each pulse rather than
  averaging. 100% is bright, 50% is barely visible. The useful states are on
  and off; the timeout is what saves power.
- The charge estimate cannot see a cell that starts part-charged, and a wall
  charger supplies VBUS without sending SOF, so charging from one looks like
  discharging. An I2C fuel gauge would remove both.
- Attaching a charger resets the watch. Cause not yet captured.

## 1.0 — 2026-08-22

`release/1.0`, tagged `v9.9.9-r1.0`.

First release where the watch runs unattended and remembers its phone. Earlier
builds survived minutes; this one has run for over a day, and reconnects to a
paired phone about four seconds after boot without any pairing interaction.

### Added

| commit | what |
| --- | --- |
| `db60ad86`, `cb0ce9ee` | Flash write and erase. ROM SPI routines called from IRAM with the instruction cache suspended, since the firmware executes XIP from the same chip. Previously both were stubs, and the write stub reported success while discarding the data |
| `c52959c4` | PFS filesystem. Settings files open instead of failing, which everything from shell prefs to notification storage had been tripping over |
| `3b65bf1c` | Bluetooth bonding, CCCDs and identity root keys survive reboots — the watch no longer has to be re-paired every boot |
| `b0ee8cf2` | On-die temperature sensor (`drivers/temperature/esp32c3.c`) |
| `32c5963e` | Brownout backoff: after repeated brownouts a boot waits before bringing the display up and stays at 80 MHz, instead of boot-looping until someone unplugs it |

### Fixed

| commit | what |
| --- | --- |
| `b2c9c10d` | **Random resets.** The battery driver measured the 3.3V rail by sweeping the brownout comparator's trip threshold every 30 seconds, starting at 3270mV — the edge of a healthy rail. Removing it took lifetimes from 4–12 minutes to hours |
| `16f23753`, `f03ec183` | **Watch became unresponsive.** `mutex_lock(NULL)` in blob_db storages whose init is skipped on RISC-V. The timeline storage went first; `ios_notif_pref_db` took 29 hours of uptime to be reached |
| `a27aea9b` | **UI froze after being left alone.** The animation frame-delay giveback fed the callback interval back into the delay, so it ratcheted until animations stopped — stranding the compositor mid-transition, where it refuses to render |
| `dc04169e` | **Super watchdog was never disabled.** The disable wrote bit 28 (`SWD_RST_FLAG_CLR`); `SWD_DISABLE` is bit 30. It fired whenever interrupts were masked, and `SYS_SUPER_WDT` resets the RTC module too, so the board vanished off USB rather than rebooting |
| `b2701e47` | `rv_puts()` busy-waited up to 50000 iterations on an idle USB endpoint — from inside the touch interrupt handler |
| `1974ccd3`, `ea1bde63` | Display ignored the compositor's row addresses, so partial updates landed at the top of the screen; and repainted all 240 rows on every update |
| `074bde05` | Timeline event service asserted every 30 seconds once a phone connected, using a timer it never created |

### Known issues

- A flash erase masks interrupts for tens of milliseconds. Heavy filesystem
  activity can show as brief hitches.
- Shared PRF storage is still a stub, so the root keys are re-pushed to it on
  every boot. Harmless, but it logs a line each time.
- First boot after erasing the filesystem region spends about nine seconds
  formatting.
- The board occasionally drops off USB. Long suspected to be a cable or
  connector fault; `dc04169e` is a better explanation for at least some of it,
  and it has not recurred since.
