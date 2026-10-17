# ESP32-C3 Stability — Resets, Hangs and UI Freezes

Record of four separate faults that all presented as "the watch is unstable" on
the ESP32-2424S012 board, how each was localised, and what fixed it. Written
after the port went from surviving minutes to running for over a day.

The faults were independent and had overlapping symptoms, which is why they
took so long to separate. Read the summary, then the section for whichever
symptom you are looking at.

---

## Summary

| Symptom | Root cause | Fix |
| --- | --- | --- |
| Resets every few minutes, cause `0x0f` | Battery driver swept the brownout comparator's threshold across the live rail | `b2c9c10d` |
| UI unresponsive, touch "dead" | `mutex_lock(NULL)` in blob_db storages whose init is skipped | `16f23753`, `f03ec183` |
| UI freezes after idle, recovers on app launch | Animation frame-delay ratcheted until animations stopped, stranding the compositor | `a27aea9b` |
| Board vanishes from USB | Not firmware — physical connection fault | — |

---

## 1. Brownout resets (`0x0f`)

The watch reset at random intervals of minutes, and once it started it kept
going until the board was unplugged for a while.

**Cause.** `battery_get_millivolts()` bracketed the 3.3V rail by sweeping the
brownout comparator's trip threshold over the analog REGI2C bus, every 30
seconds, walking down from 3270mV. On a healthy 3.3V rail that first step parks
the trip point at the edge of the actual supply. Clearing `BOD_RST_ENA` for the
sweep, which the original commit relied on, was not enough to make it safe.

**Evidence.** Removing the sweep took the board from 4–12 minute lifetimes to
2h13m with nothing else changed, and later to 29 hours.

**What made it look like hardware**, and cost the most time:

- Die temperature was flat and cold (23–29 °C) right up to each reset. Heat was
  correctly ruled out — but "not thermal" was wrongly read as "not firmware".
- Load did not predict lifetime: a backlight-off run died *soonest*, and a
  five-second replug outlasted a seventeen-minute cooldown.
- The board also failed with no firmware running (dying mid-erase in the ROM
  bootloader, then dropping off USB). That was a *second*, genuinely physical
  fault, and it masked the first.

**Lesson.** A reset with an electrical cause code does not clear firmware. Ask
what firmware writes to the analog block — on this SoC that is REGI2C, which
carries the brownout threshold, PLL and regulator trim.

## 2. NULL-mutex hangs (`!ML`)

The UI stopped responding while the console kept printing touch interrupts and
the phone kept seeing the connection. Only the calling task was dead.

**Cause.** `services_normal_init()` returns early on RISC-V, so
`blob_db_init_dbs()` never runs and those databases keep a NULL mutex — while
the launcher and the phone-sync paths still reach them. `mutex_lock(NULL)`
spins forever behind a guard that prints `!ML 0x<caller>`.

**Reading the guard.** The console drops leading characters, so `!ML 0x8eb72`
is really `0x4208eb72`. Prefix `42` and decode:

```
riscv64-elf-addr2line -f -e build/pebbleos.elf 0x4208eb72
```

**Fix shape.** Make the storage inert; do *not* create the mutex, which only
lets the caller run on into an unopened settings file. Inertness has to match
what callers expect: returning an error from `timeline_item_storage_each()`
turned the hang into an assert in `timeline_model_init()`, because
`timeline_init()` passes that status straight to `PBL_ASSERTN`. Read paths must
answer *empty*; only write paths return `E_INVALID_OPERATION`.

**Timescale.** `ios_notif_pref_db` took 29 hours of uptime to be reached. A
hang after a long, otherwise clean run is worth decoding before suspecting
anything electrical.

## 3. UI freeze after idle

The screen stopped updating for long stretches while touch still worked, and
recovered when something launched an app. It got worse the longer the watch was
left alone.

**Cause.** The ESP32-C3 frame-delay giveback in
`animation_private_timer_callback()` fed `frame_interval_ms` back into the
delay. That interval is the gap between animation *callbacks*, so it already
contains the previous delay — every frame added its own render time to the next
one and it ratcheted to tens of seconds within minutes.

The freeze itself comes from the compositor: starting a transition sets
`CompositorState_Transitioning`, and both `compositor_app_render_ready()` and
`compositor_modal_render_ready()` decline to render in that state. With the
animation no longer progressing, nothing ever left it.

**Fix.** Cap the delay at 200ms. The CPU protection the giveback was written
for is preserved — a too-slow animation runs at 5fps instead of stopping.

## 4. Still open: the board leaves the USB bus

Distinct from everything above: the device disappears from USB entirely, with
no reset and no re-enumeration, and stays gone until physically touched. The
host logs a bare `USB disconnect` with no error, no failed descriptor read and
no over-current report — what it logs when a device stops driving the bus
electrically. It also happens with no firmware running.

Suspect the cable first, then the board's USB connector solder joints.

---

## Diagnostic techniques that worked

**Reset-cause ring in `.noinit`.** `[resets] N total, last M: ...` survives a
warm reset and is the only way to see why the watch restarted when nothing is
attached. `0x0f` brownout, `0x15` USB-serial-JTAG reset from the host, `0x03`
software reset. Note that *every console open resets this chip*, so a capture
script that reconnects on error manufactures its own reset loop.

**Counters along the input-to-pixels chain**, printed from the event loop —
never from an ISR — rate limited, and only when a counter moves:

```
btn    button events reaching the event handler
comp   compositor_display_update() calls
upd    display_update() calls
state  compositor state, and whether its animation is scheduled
```

Stuck read `btn` climbing with `comp` frozen at `state=Transitioning`, which
separated "input never arrives" from "input arrives, nothing is drawn" in a
single line.

**On-die temperature** (`drivers/temperature/esp32c3.c`) turned "it feels
thermal" into a measurement, and disproved it.

**A KernelMain loop-latency detector** stayed silent throughout, which ruled out
locks and busy-waits early and pointed at the render pump instead.

## Traps specific to this board

- **`rv_puts()` and `uart_write_byte()` busy-wait on the USB endpoint.** With
  no host draining the port the wait always expires, so every print burns the
  full spin in whatever context called it — including, at one point, the touch
  ISR. Both now stop after one spin and drop output until a host reattaches.
- **A full-screen repaint is expensive.** The panel is bit-banged: one frame is
  roughly 1.8 million GPIO writes. The compositor's dirty rectangle is honoured
  per row, with a full repaint on the first update and every ten seconds after
  to heal any divergence the damage tracking misses.
- **Console opens reset the chip**, so hold one connection and never reconnect
  in a tight loop.
