# Flashing RippleOS onto your watch

RippleOS releases come as one file per board that holds the whole flash
image: firmware and system resources together. You write it once at address
`0x0` over the board's USB-C port. No programmer, no build tools.

Download the image from the
[releases page](https://github.com/Te-Dua/RippleOS/releases):

| Board | File |
| --- | --- |
| Waveshare ESP32-C6 Touch AMOLED 2.06" | `rippleos-esp32c6-<version>.bin` |

The `pebbleos-esp32c6-<version>.bin` file next to it is the firmware alone,
for developers; it only boots over the system resources of the same release.

## From a browser

Needs Chrome, Edge or another browser with Web Serial, on a computer.

1. Plug the watch into the computer with a USB-C cable that carries data.
2. Open [ESP Tool](https://espressif.github.io/esptool-js/), Espressif's
   flasher, which runs in the page.
3. Set the baud rate to 921600, press **Connect**, and pick the port called
   *USB JTAG/serial debug unit*.
4. Under **Program**, set the flash address to `0x0`, choose the downloaded
   `.bin`, and press **Program**.
5. When it reports the hash verified, restart the watch. Unplugging is not
   enough, as the battery keeps it running: hold **PWR** until the screen
   goes off, then press it again. The RippleOS boot animation plays, then
   the watch face.

## From a terminal

With Python 3:

```sh
pip install esptool
esptool --chip esp32c6 write-flash 0x0 rippleos-esp32c6-<version>.bin
```

esptool restarts the watch when it is done. It finds the port by itself when
only one board is plugged in; add `--port /dev/ttyACM0` (Linux),
`--port /dev/cu.usbmodem*` (macOS) or `--port COM5` (Windows) if not. On Linux, your user must be in the group that
owns the port: `dialout` on Debian and Ubuntu, `uucp` on Arch.

## Updating

Write the new release's full image the same way. Settings, installed apps
and watch faces, and the phone pairing are kept: they live in the filesystem
at `0x410000`, after the end of the image.

To start clean instead, erase the flash first (`esptool --chip esp32c6
erase-flash`), then write the image. The watch then needs pairing again, and
the phone must forget it first.

## Pairing

On the phone, install the Pebble app, then add a watch. RippleOS advertises
as **Pebble** followed by four hex digits. Accept the pairing request on the
watch by swiping, and the app sets it up as it would any Pebble.

## If the watch does not come back

A board that resets in a loop may not stay connected long enough for the
flasher. Hold its **BOOT** button while plugging in the cable, then flash:
the chip waits in its ROM loader and cannot run the firmware until reset.

The USB console is at 115200 baud on the same port. Press Ctrl-C for a
`pebble>` prompt; `sys resets` lists why the watch last rebooted.
