<p align="center">
  <img src="docs/rippleos/images/boot.gif" alt="The RippleOS boot animation" width="205">
</p>

# RippleOS

RippleOS is a fork of [PebbleOS](https://github.com/coredevices/PebbleOS) for
smartwatches built on RISC-V. It runs the Pebble firmware, its apps and its
watch faces on Espressif ESP32 chips, and runs store apps built for Pebble's
ARM watches under a Thumb interpreter. It pairs with the Pebble app on the
phone like any Pebble.

> RippleOS is an independent community project. It is not affiliated with,
> endorsed by or supported by Core Devices or Pebble. "Pebble" is a trademark
> of its owner and is used here only to say what this software is compatible
> with.

## Install it on your watch

Download the image for your board from the
[releases page](https://github.com/Te-Dua/RippleOS/releases) and write it
over USB-C, from a browser with [ESP Tool](https://espressif.github.io/esptool-js/)
or from a terminal:

```sh
pip install esptool
esptool --chip esp32c6 write-flash 0x0 rippleos-esp32c6-<version>.bin
```

[Flashing RippleOS onto your watch](docs/rippleos/flashing.md) walks through
both, updating, pairing and recovering a board that will not boot.

## Supported hardware

| Board | Chip | Status |
| --- | --- | --- |
| [Waveshare ESP32-C6 Touch AMOLED 2.06"](https://www.waveshare.com/esp32-c6-touch-amoled-2.06.htm) (`esp32c6_amoled`) | ESP32-C6 | Daily use |
| ESP32-2424S012 1.28" round (`esp32c3`) | ESP32-C3 | Builds; 2.7 and 2.8 untested on hardware |
| QEMU `virt` (`qemu_riscv`) | RV32 | Development only |

### ESP32-C6 compared with Pebble Round 2

How the Waveshare board running RippleOS compares with Core Devices' Pebble
Round 2 running PebbleOS, by what the watch can do.

| | Pebble Round 2 | ESP32-C6 with RippleOS |
| --- | --- | --- |
| Display | 260x260 round, 64-colour memory-in-pixel with backlight | 410x502 AMOLED, drawn at 205x251 in 64 colours |
| Touch | Yes | Yes |
| Buttons | Four: Back, Up, Select, Down | Two: BOOT is Select, PWR is Back; up and down by touch |
| Watch faces and apps | Native | Native for built-in ones; store apps run under the ARM interpreter, slower, and some fail. Older apps can be scaled to fit the screen's rounded corners |
| Notifications, music, weather, timeline | Yes | Yes |
| Step counting | Yes | Yes |
| Raise or flick to wake | Yes | Yes |
| Vibration | Linear resonant actuator | None: notifications chime on the speaker instead |
| Microphone, dictation | Yes | Microphone driver works; dictation untested |
| Compass | Yes | No magnetometer |
| Ambient light sensor | Yes | No: a fixed level is assumed |
| Battery life | See Core Devices | About 2 days measured with normal use, 250 mAh cell, charged over USB-C |
| Firmware updates | Over the air from the phone | Over USB-C ([guide](docs/rippleos/flashing.md)) |
| Hardware | A finished watch | An off-the-shelf development board, no strap or case |

### What the ESP32-C3 board is missing

The ESP32-2424S012 is a bare round display board: it runs RippleOS, but has
none of the sensors a watch needs. Compared with the ESP32-C6:

| | ESP32-C6 | ESP32-C3 |
| --- | --- | --- |
| Battery level | Measured from its voltage curve | Cannot be read: the board has no way to measure the battery |
| Step counting, raise to wake | Yes | No accelerometer |
| Notification chimes | Speaker | No speaker: notifications are silent |
| Microphone | Yes | No |
| Buttons | BOOT and PWR | None the firmware uses; touch only |
| Display | 205x251 AMOLED | 240x240 round LCD, with slower screen updates |
| RAM for apps | More | Less: 400 KiB of SRAM in all, so large apps fail to load |
| Boot animation | Yes | No |
| Tested on hardware | Every release | Not for 2.7 and 2.8: they build, but were not run |

## Building

Set up the toolchain as for PebbleOS (see the
[upstream quickstart](https://pebbleos.readthedocs.io/latest/getting_started/index.html)),
then:

```sh
pbl configure --board esp32c6_amoled -b build-c6
pbl build -b build-c6
esptool --chip esp32c6 write-flash 0x210000 build-c6/system_resources.pbpack
esptool --chip esp32c6 write-flash 0x0 build-c6/pebbleos.bin
```

Board notes, the console and debugging are in
[docs/development/riscv](docs/development/riscv/README.md), and what changed in
each release is in the [changelog](docs/esp32c3-changelog.md).

## Relationship with PebbleOS

RippleOS tracks upstream PebbleOS closely and is rebased onto it regularly.
Fixes that are not specific to RISC-V or ESP32 are sent upstream, and the aim
is to contribute the RISC-V port itself; see the
[upstream audit](docs/rippleos/upstream_audit.md). Issues that also occur on
upstream PebbleOS belong in the
[upstream tracker](https://github.com/coredevices/PebbleOS/issues).

## Contributing

RippleOS follows the PebbleOS [contribution guide](CONTRIBUTING.md): signed-off
commits, small changes, and its rules for AI-assisted work.

## License

Apache License 2.0, as PebbleOS; see [LICENSE](LICENSE). The Espressif
Bluetooth controller libraries in `third_party/esp_bt` are binaries, also
under Apache-2.0. The wordmark in the boot animation is set in Space Grotesk
(SIL Open Font License 1.1).
