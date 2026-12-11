# RippleOS

RippleOS is a fork of [PebbleOS](https://github.com/coredevices/PebbleOS) for
smartwatches built on RISC-V. It runs the Pebble firmware, its apps and its
watch faces on Espressif ESP32 chips, and runs store apps built for Pebble's
ARM watches under a Thumb interpreter.

> RippleOS is an independent community project. It is not affiliated with,
> endorsed by or supported by Core Devices or Pebble. "Pebble" is a trademark
> of its owner and is used here only to say what this software is compatible
> with.

## Supported hardware

| Board | Chip | Display | Status |
| --- | --- | --- | --- |
| Waveshare ESP32-C6 Touch AMOLED 2.06" (`esp32c6_amoled`) | ESP32-C6 | 410x502 AMOLED, touch | Daily use: Bluetooth to the Pebble app, notifications, steps, raise to wake, about two days per charge |
| ESP32-C3 round (`esp32c3`) | ESP32-C3 | 240x240 GC9A01 | Builds; recent releases untested on hardware |
| QEMU `virt` (`qemu_riscv`) | RV32 | ramfb | Development |

## Getting started

Set up the toolchain as for PebbleOS (see the
[upstream quickstart](https://pebbleos.readthedocs.io/latest/getting_started/index.html)),
then build and flash an ESP32-C6:

```sh
pbl configure --board esp32c6_amoled -b build-c6
pbl build -b build-c6
esptool --chip esp32c6 --port /dev/ttyACM0 write-flash 0x0 build-c6/pebbleos.bin
```

Releases with ready-built images are on the
[releases page](https://github.com/Te-Dua/RippleOS/releases). Board notes,
the console and debugging are in [docs/development/riscv](docs/development/riscv/README.md),
and what changed in each release is in the [changelog](docs/esp32c3-changelog.md).

## Relationship with PebbleOS

RippleOS tracks upstream PebbleOS closely and is rebased onto it regularly.
Fixes that are not specific to RISC-V or ESP32 are sent upstream, and the aim
is to contribute the RISC-V port itself. Issues that also occur on upstream
PebbleOS belong in the [upstream tracker](https://github.com/coredevices/PebbleOS/issues).

## Contributing

RippleOS follows the PebbleOS [contribution guide](CONTRIBUTING.md): signed-off
commits, small changes, and its rules for AI-assisted work.

## License

Apache License 2.0, as PebbleOS; see [LICENSE](LICENSE). The Espressif
Bluetooth controller libraries in `third_party/esp_bt` are binaries, also
under Apache-2.0.
