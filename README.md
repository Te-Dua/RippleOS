<p align="center">
  <img src="docs/rippleos/images/boot.gif" alt="The RippleOS boot animation" width="205">
</p>

<h1 align="center">RippleOS</h1>

<p align="center">
  <strong>The Pebble experience on an off-the-shelf RISC-V watch board.</strong><br>
  Watch faces, notifications, music, the timeline and store apps on an
  ESP32 AMOLED watch, paired with the Pebble app you already have.
</p>

<p align="center">
  <a href="https://github.com/Te-Dua/RippleOS/releases"><img alt="Latest release" src="https://img.shields.io/github/v/release/Te-Dua/RippleOS?include_prereleases&label=release"></a>
  <img alt="Chip" src="https://img.shields.io/badge/chip-ESP32--C6-e7352c">
  <img alt="Architecture" src="https://img.shields.io/badge/arch-RISC--V-283272">
  <a href="LICENSE"><img alt="License" src="https://img.shields.io/badge/license-Apache--2.0-blue"></a>
</p>

<p align="center">
  <a href="#get-started"><strong>Get started</strong></a> ·
  <a href="docs/rippleos/flashing.md">Flashing guide</a> ·
  <a href="#hardware">Hardware</a> ·
  <a href="#building-from-source">Build from source</a>
</p>

<p align="center">
  <a href="https://tedua.dev" target="_blank"><img src="https://img.shields.io/badge/🌐_Visit-tedua.dev-ff6700?style=for-the-badge&logoColor=white" alt="Visit tedua.dev" height="40"></a>
</p>

<p align="center">
  <a href="https://buymeacoffee.com/tedua" target="_blank"><img src="https://cdn.buymeacoffee.com/buttons/v2/default-yellow.png" alt="Buy Me A Coffee" height="40"></a>
</p>

---

RippleOS is a fork of [PebbleOS](https://github.com/coredevices/PebbleOS) that
runs the real Pebble firmware on Espressif's RISC-V chips. Built-in watch faces
and apps run natively. Apps from the store, which were compiled for Pebble's ARM
watches, run under a built-in Thumb interpreter.

## On the wrist

<p align="center">
  <img src="docs/rippleos/images/showcase/wrist.jpg" alt="RippleOS showing a pixel-art store watch face on the wrist" width="520">
</p>

<table>
  <tr>
    <td align="center" width="33%"><img src="docs/rippleos/images/showcase/launcher.jpg" alt="The app launcher with battery, music, notifications, alarms and weather"><br><sub>Launcher, with weather from the phone</sub></td>
    <td align="center" width="33%"><img src="docs/rippleos/images/showcase/music.jpg" alt="Music controls showing the track playing on the phone"><br><sub>Music controls</sub></td>
    <td align="center" width="33%"><img src="docs/rippleos/images/showcase/world-clock.jpg" alt="A world clock app with a day and night map"><br><sub>World clock</sub></td>
  </tr>
  <tr>
    <td align="center"><img src="docs/rippleos/images/showcase/moon.jpg" alt="A moon phase app showing rise and set times"><br><sub>Moon phase</sub></td>
    <td align="center"><img src="docs/rippleos/images/showcase/calculator.jpg" alt="A calculator app"><br><sub>Calculator</sub></td>
    <td align="center"><img src="docs/rippleos/images/showcase/todo.jpg" alt="A to-do list app"><br><sub>To-do list</sub></td>
  </tr>
</table>

## Highlights

<table>
  <tr>
    <td width="33%" valign="top">
      <h3>📱 Works with the Pebble app</h3>
      Pair it with the Pebble app on your phone, as you would any Pebble.
      You get notifications, music controls, weather and the timeline.
    </td>
    <td width="33%" valign="top">
      <h3>🧩 Runs store apps</h3>
      An ARM Thumb interpreter runs store watch faces and apps on a RISC-V
      CPU. Older faces can be scaled to fit the screen's rounded corners.
    </td>
    <td width="33%" valign="top">
      <h3>🌈 AMOLED display</h3>
      A 2.06" 410×502 panel, drawn at 205×251 in Pebble's 64 colours, with
      touch for scrolling.
    </td>
  </tr>
  <tr>
    <td valign="top">
      <h3>🏃 Activity</h3>
      Step counting and raise-to-wake, from the board's IMU.
    </td>
    <td valign="top">
      <h3>🔔 Chimes, not buzzes</h3>
      The board has no vibration motor, so notifications play a chime on
      its speaker instead.
    </td>
    <td valign="top">
      <h3>🔋 About two days a charge</h3>
      Measured with normal use on the 250 mAh cell. Charges over USB-C.
    </td>
  </tr>
</table>

## Get started

1. **Get the board:** the
   [Waveshare ESP32-C6 Touch AMOLED 2.06"](https://www.waveshare.com/esp32-c6-touch-amoled-2.06.htm)
   ([Amazon](https://link.amazon/B029DEb8v)).
2. **Download the image** for it from the
   [releases page](https://github.com/Te-Dua/RippleOS/releases).
3. **Flash it over USB-C.** You can use
   [ESP Tool](https://espressif.github.io/esptool-js/) in a browser, or a
   terminal:

   ```sh
   pip install esptool
   esptool --chip esp32c6 write-flash 0x0 rippleos-esp32c6-<version>.bin
   ```

4. **Pair it** from the Pebble app on your phone.

The [flashing guide](docs/rippleos/flashing.md) covers each step in detail. It
also covers updating, and recovering a board that will not boot.

## Hardware

| Board | Chip | Status |
| --- | --- | --- |
| [Waveshare ESP32-C6 Touch AMOLED 2.06"](https://www.waveshare.com/esp32-c6-touch-amoled-2.06.htm) ([Amazon](https://link.amazon/B029DEb8v)) (`esp32c6_amoled`) | ESP32-C6 | ✅ Daily use |
| ESP32-2424S012 1.28" round (`esp32c3`) | ESP32-C3 | 🧪 Builds; 2.7 and 2.8 untested on hardware |
| QEMU `virt` (`qemu_riscv`) | RV32 | 🛠️ Development only |

<details>
<summary><strong>ESP32-C6 compared with Pebble Round 2</strong></summary>

<br>

This compares, feature by feature, the Waveshare board running RippleOS with
Core Devices' Pebble Round 2 running PebbleOS.

| | Pebble Round 2 | ESP32-C6 with RippleOS |
| --- | --- | --- |
| Display | 260x260 round, 64-colour memory-in-pixel with backlight | 410x502 AMOLED, drawn at 205x251 in 64 colours |
| Touch | Yes | Yes |
| Buttons | Four: Back, Up, Select, Down | Two: BOOT is Select, PWR is Back; up and down by touch |
| Watch faces and apps | Native | Built-in ones run natively. Store apps run under the ARM interpreter: they are slower, and some fail. Older apps can be scaled to fit the screen's rounded corners |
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

</details>

<details>
<summary><strong>What the ESP32-C3 board is missing</strong></summary>

<br>

The ESP32-2424S012 is a bare round display board. It runs RippleOS, but it has
none of the sensors a watch needs. Here is how it compares with the ESP32-C6:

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

</details>

## Building from source

First set up the toolchain as for PebbleOS; see the
[upstream quickstart](https://pebbleos.readthedocs.io/latest/getting_started/index.html).
Then build and flash:

```sh
pbl configure --board esp32c6_amoled -b build-c6
pbl build -b build-c6
esptool --chip esp32c6 write-flash 0x210000 build-c6/system_resources.pbpack
esptool --chip esp32c6 write-flash 0x0 build-c6/pebbleos.bin
```

Board notes, the console and debugging are covered in
[docs/development/riscv](docs/development/riscv/README.md). The
[changelog](docs/esp32c3-changelog.md) lists what changed in each release.

## Relationship with PebbleOS

RippleOS tracks upstream PebbleOS closely and is rebased onto it regularly.
The [upstream audit](docs/rippleos/upstream_audit.md) lists every upstream file
the port changes, and why. Issues that also occur on upstream PebbleOS belong
in the [upstream tracker](https://github.com/coredevices/PebbleOS/issues).

## Contributing

RippleOS follows the PebbleOS [contribution guide](CONTRIBUTING.md). That
means signed-off commits, small changes, and its rules for AI-assisted work.

## License

Apache License 2.0, as for PebbleOS; see [LICENSE](LICENSE).

- The Espressif Bluetooth controller libraries in `third_party/esp_bt` are
  binaries, also under Apache-2.0.
- The wordmark in the boot animation is set in Space Grotesk (SIL Open Font
  License 1.1).

---

<sub>RippleOS is an independent community project. It is not affiliated with,
endorsed by or supported by Core Devices or Pebble. "Pebble" is a trademark of
its owner and is used here only to say what this software is compatible
with.</sub>
