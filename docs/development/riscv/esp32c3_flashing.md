# Running PebbleOS on ESP32-C3 hardware

How to build, flash and get a console on an ESP32-C3 board. Verified on an
ESP32-2424S012 (ESP32-C3 rev v0.4, 4MB XMC flash, GC9A01 round LCD, CST816
touch panel).

The firmware boots to the watchface and touch gestures drive the UI.
See [Limitations](#limitations) for what does not work yet.

## Hardware requirements

- An ESP32-C3 board with the native USB Serial/JTAG pins (GPIO18/19) wired to
  the USB connector. It enumerates as `303a:1001 Espressif USB JTAG/serial
  debug unit`, normally `/dev/ttyACM0`.
- A plain USB data cable. No external programmer or USB-UART adapter is
  needed — flashing and the debug console both go over the one USB connection.

UART0 (GPIO20/21) is *not* the console. On this board it is only broken out on
the JST header; `DBG_UART` is the USB Serial/JTAG controller at `0x60043000`.

## Host requirements

- **Serial port access.** The device node is owned by a group your user must
  belong to — `uucp` on Arch, `dialout` on Debian/Ubuntu:

  ```
  sudo usermod -aG uucp $USER   # then log out and back in, or: newgrp uucp
  groups                        # confirm the group is listed
  ```

  Without this, `esptool` fails with `Errno 13`.

- **esptool** (5.x) and the rest of `requirements.txt`, in a Python venv.
- **A RISC-V toolchain** (`riscv64-elf-gcc` or `riscv-none-elf-gcc`) on `PATH`.
  If your distro packages the compiler without newlib, stage newlib separately;
  `tools/waf/pebble_riscv_gcc.py` picks up local headers when present.
- **The PebbleOS SDK** matching the `SDK_VERSION` file, for host tooling.

- **The `nonfree` submodule**, initialised as usual. There is no ESP32-C3
  cst816 blob upstream, so the build borrows getafix's directory for the
  include path; the blob itself is unreferenced on this SoC. No manual setup
  is needed.

## Build

`pbl` comes from `requirements.txt`, so activate the virtual environment first.
The ESP32-C3 build also needs to be told where the in-tree radio crate is, or
it stops at `esp_radio_rs: set ESP_RADIO_RS_CRATE to the pebble_ble_rs crate`:

```
source /path/to/venv/bin/activate
export ESP_RADIO_RS_CRATE=$PWD/third_party/esp_radio_rs/crate

pbl configure --board esp32c3
pbl build
```

This produces `build/pebbleos.bin` and `build/pebbleos.elf`.

If `pbl` is not on the `PATH` -- it is a package, not a checked-in script, so a
virtual environment that predates `pip install -r requirements.txt` will not
have it -- drive CMake directly. It is the same build:

```
cmake -B build -S . -GNinja -DBOARD=esp32c3
ninja -C build
```

Either way, **editing Kconfig or a defconfig needs the configure step again**.
Ninja tracks source files, not configuration, and will happily rebuild against
the values it already has. Check what you actually got before flashing:

```
grep -E "APP_RAM_ESP32C3|TASK_TIMER_POOL|PRESENT_AS" build/autoconf.h
```

## Flash

`pbl flash` does not support this board (no runner in `boards/esp32c3/`). Use
`esptool` directly:

```
esptool --chip esp32c3 --port /dev/ttyACM0 --baud 921600 \
        --after watchdog-reset write-flash --flash-size 4MB 0x0 build/pebbleos.bin
```

`--after watchdog-reset` leaves the watch running the image that was just
written. Without it the chip stays in the bootloader and looks dead.

The image is written at offset `0x0` and uses the ESP32-C3 **Direct Boot**
layout: the ROM checks a magic value at flash offset 0, jumps to offset 8, and
maps flash XIP at `0x42000000`. There is no second-stage bootloader and no
partition table to flash. See `src/fw/esp32c3_flash_fw.ld.template` and
`src/fw/flash_region/flash_region_esp32c3.h`.

**Check the port every time.** The USB Serial/JTAG controller re-enumerates on
reset, so the device moves between `/dev/ttyACM0` and `/dev/ttyACM1` as you
flash:

```
ls /dev/ttyACM*
```

Confirm the board is reachable before writing:

```
esptool --chip esp32c3 --port /dev/ttyACM0 flash-id
```

### Firmware only, or everything

The command above rewrites the firmware and nothing else, which is what almost
every change needs: pairing, installed apps and settings all survive.

A change to the **flash map** -- anything under `flash_region/`, or a resource
pack that no longer fits -- needs all three regions rewritten, and the watch
comes up with no pairing, apps or settings, because bonding lives in the
filesystem and the filesystem is erased:

```
esptool --chip esp32c3 --port /dev/ttyACM0 --baud 921600 --after no-reset \
        erase-region 0x2a0000 0x150000
esptool --chip esp32c3 --port /dev/ttyACM0 --baud 921600 --after no-reset \
        write-flash --flash-size 4MB 0x190000 build/system_resources.pbpack
esptool --chip esp32c3 --port /dev/ttyACM0 --baud 921600 --after watchdog-reset \
        write-flash --flash-size 4MB 0x0 build/pebbleos.bin
```

Skipping the erase leaves PFS reading the previous layout's remains; skipping
the resource write leaves the bank empty and no system resource loads. The
offsets come from `flash_region_esp32c3.h` -- read them there rather than
copying these if the map has changed.

## Console

The firmware writes the boot banner, all `PBL_LOG` output and panic dumps to
the USB Serial/JTAG port. Any reader will do:

```
cat /dev/ttyACM0
```

Two things about this console will otherwise cost you an afternoon each.

**Only one reader at a time.** Two processes on the same node -- a `cat` and a
log watcher, say -- split the byte stream between them. Captures come back a
few hundred bytes long instead of several thousand, with lines missing in the
middle, and it reads as a firmware that has stopped talking.

**It goes quiet on its own, and reattaching does not revive it.** After the
watch has been idle the console stops producing output, while the USB device
stays enumerated and the node stays bound. It looks exactly like a wedged
watch. Reset the chip to bring it back, without touching flash:

```
esptool --chip esp32c3 --port /dev/ttyACM0 --after watchdog-reset chip-id
```

Because of that, silence is not evidence of a hang. Before concluding the
firmware is wedged, revive the console and see whether the board answers --
`esptool` talking to the chip only proves the ROM is alive, not the firmware.

To catch the first lines of a boot, note that the controller re-enumerates when
the chip resets: a reader that opens the port once and dies on disconnect will
miss them. Reset via an RTS pulse, then reopen the port in a loop:

```python
import os, time, serial

port = "/dev/ttyACM0"
s = serial.Serial(port, 115200, timeout=0.1)
s.setDTR(False)
s.setRTS(True)          # RTS drives CHIP_EN
time.sleep(0.05)
s.setRTS(False)
s.close()

while not os.path.exists(port):
    time.sleep(0.01)

s = serial.Serial(port, 115200, timeout=0.2)
while True:
    d = s.read(4096)
    if d:
        os.write(1, d)
```

For a console on an already-running board, any terminal works
(`pyserial-miniterm /dev/ttyACM0 115200`). Baud rate is ignored -- it is USB CDC.

Console *input* does not work: RX is wired to `SERIAL_OUT_RECV_PKT`, but the
USJ interrupt source is not routed to a CPU interrupt line, so the serial
console prompt never sees keystrokes. Anything that would need typing at the
prompt has to be driven from code instead.

## Reading the logs

Most log lines are hashed to save flash, and the arguments are printed in hex:

```
E - 09:46:42.238 :0> NL:180fc `watch_app_prefs` fffffff9
* - 11:28:41.849 :0> NL:1a880 83c 0 114d8 888 730
```

Resolve `NL:<hex>` against the dictionary emitted by the build,
`build/pebbleos_loghash_dict.json`. Keys are the *decimal* form of the hex:

```python
import json
d = json.load(open("build/pebbleos_loghash_dict.json"))
print(d[str(int("180fc", 16))]["msg"])
# Could not open settings file '%s', %d
```

To dehash a whole capture at once:

```python
import json, re
d = json.load(open("build/pebbleos_loghash_dict.json"))
by = {format(int(k), "x"): v for k, v in d.items() if k.isdigit()}
for line in open("capture.log", errors="ignore"):
    m = re.search(r"NL:([0-9a-fA-F]+)(.*)", line)
    if m and m.group(1).lower() in by:
        e = by[m.group(1).lower()]
        print(f"[{e['file'].split('/')[-1]}:{e['line']}] {e['msg']}  ARGS:{m.group(2).strip()}")
```

It is worth doing this before drawing conclusions from a log. The second line
above dehashes to `CROAK OOM: Failed to alloc 2108 bytes (used 70872, free
2184, max_free 1840)` -- which named an out-of-memory crash that was otherwise
indistinguishable from a hang.

A healthy boot includes `Valid system resources found!`, `Setting runlevel to 4`
and `Starting Launcher`.

## Limitations

- **Console input does not work**, as above, so anything that would be typed at
  the serial prompt has to be driven from code.
- **`pbl flash`, `pbl console` and `pbl debug` are not wired up** for this
  board. Use `esptool` as above.

The two limitations this section used to list -- flash writes being stubs, and
Bluetooth advertising without being able to pair -- were fixed long before this
release. Flash writes, PFS and persistent bonding all work, which is why a
firmware-only flash keeps your pairing and why the three-step reflash warns
that erasing the filesystem loses it. See the
[ESP32-C3 Changelog](../../esp32c3-changelog.md) for what each release fixed.
