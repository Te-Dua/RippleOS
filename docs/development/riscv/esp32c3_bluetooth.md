# Bluetooth LE on ESP32-C3

How BLE is brought up on the ESP32-C3 port, how to build it, and what is known
to work. Verified on an ESP32-2424S012 (ESP32-C3 rev v0.4): the watch boots to
the watchface with touch working *and* advertises as `PebbleC3`, visible from a
phone.

Preserved on the branch `esp32c3-ble-working`.

> Do **not** tag this state with a plain name. `tools/waf/gitinfo.py` runs
> `git describe --dirty` and rejects anything that is not `v<major>[.minor[.patch]]`,
> so a tag like `esp32c3-ble-advertising` fails the build outright -- and because
> waf still leaves the previous image in place, you then flash a stale binary and
> debug a result that is not in front of you.

## What works

- The controller initialises, calibrates the PHY and accepts HCI.
- The link layer transmits: **34–36 link-layer interrupts per two seconds**,
  the same range as Espressif's own reference builds on this board.
- The advertisement is visible externally as `PebbleC3`, and holds: soaked for
  five minutes at 92-98 link-layer interrupts per five seconds, flat, with no
  stall or reset.

Not done yet: no host stack, so nothing can connect. See
[Next steps](#next-steps).

## How it is put together

```
  PebbleOS
    │
    ├─ third_party/esp_radio_rs/glue.c ....... bring-up, HCI pump, vector stubs
    │    └─ crate/ (Rust staticlib)
    │         ├─ esp-radio ................... BLE controller driver
    │         └─ src/rtos.rs ................. scheduler on PebbleOS FreeRTOS
    │
    └─ third_party/esp_bt/ ................... blob archives + ROM linker scripts
```

The controller itself is Espressif's prebuilt binary, the same one ESP-IDF
ships. What differs between ports is the *OS interface* the blob calls back
into — semaphores, queues, tasks, timers, interrupt registration.

PebbleOS drives that blob through **esp-radio**, the bare-metal Rust driver
from [`esp-rs/esp-hal`](https://github.com/esp-rs/esp-hal), rather than a
hand-written C shim. esp-radio already solves "run these blobs without
ESP-IDF", which is exactly our situation, and it is known to advertise on this
board standalone.

`esp-radio-rtos-driver` exists precisely to let the host platform supply the
scheduler — it "abstracts the capabilities of FreeRTOS". PebbleOS *is*
FreeRTOS, so `crate/src/rtos.rs` implements the scheduler, semaphore and queue
traits directly on it, and Rust's global allocator is wired to
`kernel_malloc()`. **esp-radio runs on our scheduler and our heap**; it does
not bring its own.

Interrupts stay ours. esp-hal would normally take its vector table from
`esp-riscv-rt`, but PebbleOS owns `mtvec`, so `glue.c` defines the
per-peripheral handler names purely to satisfy the linker. The only one that
matters, `RWBLE()`, is exported by esp-radio and called from
`esp32c3_intr_dispatch()`.

## Building

Needs a Rust toolchain with the bare-metal RISC-V target, plus a checkout of
`esp-rs/esp-hal` that the crate depends on by path:

```
rustup default stable
rustup target add riscv32imc-unknown-none-elf
git clone --depth 1 https://github.com/esp-rs/esp-hal.git
```

Then configure and build, pointing `ESP_RADIO_RS_CRATE` at the crate:

```
./pbl configure --board esp32c3 -DCONFIG_ESP_BT_RUST_CONTROLLER=y -DCONFIG_ESP_BT_AUTOSTART=y
export ESP_RADIO_RS_CRATE=$PWD/third_party/esp_radio_rs/crate
./pbl build
esptool --chip esp32c3 --port /dev/ttyACM0 --baud 921600 write-flash 0x0 build/pebbleos.bin
```

`CONFIG_ESP_BT_RUST_CONTROLLER` and the C shim in `third_party/esp_bt` are
mutually exclusive: both register an OSI table and VHCI callbacks. With the
Rust controller selected, `esp_bt` contributes only the blob archives and the
ROM linker scripts.

> **waf does not track `.ld` files.** After editing a linker script, delete
> `build/pebbleos.elf` or you will flash a stale image and debug a result that
> is not in front of you.

## Verifying it works

**Do not trust HCI status codes.** `LE Set Advertising Enable` returning
`0x00` means the controller *accepted* the command — it says nothing about
whether anything reached the antenna. This port shipped a "BLE now advertises"
claim on that basis once, and it was wrong.

The reliable on-device signal is the **link-layer interrupt count**. The
RW-BLE core raises `RWBLE_IRQ` only while it is actually keying the radio, so
the boot log prints:

```
esp-radio: advertising as PebbleC3
esp-radio: link-layer ISRs in 2s: 36
```

Calibration, measured on this board:

| build | ISRs / 2 s |
|---|---|
| Espressif `bleprph` (NimBLE host) | 62 |
| Espressif `controller_vhci_ble_adv` | 24–26 |
| esp-radio `bas_peripheral` | 24–26 |
| **PebbleOS** | **34–36** |

Zero means it is not transmitting, whatever HCI reported. Confirm externally by
scanning for `PebbleC3` — and rescan or toggle Bluetooth off/on first, because
phones cache scan results long after a board has been reflashed.

## The HCI pump, and why it matters

`glue.c` keeps a task resident that polls `pebble_ble_rs_hci_read()` forever.
That is not a debugging leftover — **it is required.**

The controller stops scheduling radio events if the host never reads from it.
Sending the four advertising commands, collecting their Command Complete
events and then going quiet leaves the link layer idle and nothing is
transmitted. Every working reference polls continuously without drawing
attention to it: `bleprph` runs the NimBLE host loop, `controller_vhci_ble_adv`
calls `esp_vhci_host_check_send_available()` once a second, `bas_peripheral`
has trouble_host reading constantly.

This is invisible in any register comparison. With a reference build that was
advertising at the time, the RW-BLE core registers, clocks, power domain,
interrupt configuration and controller config were *byte-identical* to a
PebbleOS build that was transmitting nothing:

```
both: cntl=0010070f  intcntl=00640966  stat=00000000  raw=00000011
both: lpck=000000ff/01001001, base-time counter advancing
```

The difference is purely behavioural. Only the interrupt count reveals it.

The pump becomes redundant once the NimBLE host is wired up, since a host polls
as a matter of course.

## Do not leave diagnostic guards in place

A guard added while chasing a suspected interrupt storm masked the link-layer
line after 2000 ISR entries. Once the radio genuinely worked, that fired after
about two minutes at ~18 interrupts a second and permanently stopped
advertising -- a "works, then stops" bug entirely of our own making, for a
failure mode that never existed.

If you add a self-protective limit while debugging, remove it the moment the
diagnosis is done.

## Constraints worth knowing

- **PebbleOS runs a FreeRTOS v8-era kernel.** `xTaskCreate`, `xQueueReceive`
  and `xQueueSemaphoreTake` are macros; the real symbols are
  `xTaskGenericCreate` (8 arguments) and `xQueueGenericReceive` (4).
- **`configUSE_MUTEXES` is 0**, so mutexes are emulated with binary counting
  semaphores.
- **Both thread-local storage slots are taken** by the syscall mechanism, so
  the controller's per-thread semaphore lives in a small table in `rtos.rs`,
  pre-allocated at task creation — allocating one lazily would happen from
  interrupt context, which is illegal.
- **The controller's tasks run at the top priority.** esp-radio's HCI send path
  busy-waits without yielding, so a controller task below the caller's priority
  deadlocks on the first command.
- **Bring-up must not run on KernelMain.** That same busy-wait starves the task
  watchdog, which reboots the watch mid-sequence with no diagnostic beyond
  `Resetting!`.
- **`yield_task_from_isr` must not call `vPortYield()`.** This port's
  `portYIELD_FROM_ISR()` only raises `xPendingYield`; switching context inside
  an interrupt corrupts whichever task is resumed.
- **`esp32c3_intr_dispatch()` masks lines it finds unclaimed.** esp-radio
  enables its line while initialising, so an event can arrive before the
  handler is attached — `glue.c` re-enables the line afterwards. Any driver
  that registers a line externally needs the same care.

## Debugging notes

- `prv_raw_puts()` in `glue.c` writes straight to the USB Serial/JTAG FIFO and
  is safe from interrupt context. `PBL_LOG` output never escapes an ISR, which
  hid several failures completely.
- The Rust panic handler formats `info.message()` into a fixed buffer and hands
  it to `pebble_rust_panic_at()`. Log the message alone — PebbleOS's log
  truncates around 68 characters and a cargo path will fill it.
- ROM can be read without reflashing:
  `esptool --chip esp32c3 --port /dev/ttyACM0 --after no-reset read-mem <addr>`,
  then disassemble with
  `riscv32-esp-elf-objdump -D -b binary -m riscv:rv32 --adjust-vma=<addr>`.
  That is how the RW-BLE core register block was located at `0x60031000`.

## NimBLE host (done, branch `esp32c3-ble-pairing`)

The HCI pump is gone; the in-tree NimBLE host drives the controller through
`third_party/nimble/transport/hci_esp32c3.c`.

Two things about that transport are deliberate and easy to undo by accident:

- **There is no `hci_h4` state machine.** `pebble_ble_rs_hci_read()` already
  returns exactly one complete H4 packet per call, so the RX task dispatches on
  `buf[0]` straight to `ble_transport_to_hs_evt()` / `_acl()`.
- **`ble_transport_ll_init()` creates only the RX task.** Starting the controller
  there aborts inside the blob, because it runs before the PLL and the tick are
  up. `launcher_main_loop()` starts it instead.

`bt_ctl_init()` does not start Bluetooth on its own — without an explicit
`bt_ctl_set_enabled(true)`, `bt_driver_start()` is never called and the host
sits idle looking like a transport fault.

Bonds live in the bonding settings file on flash, as on the ARM boards. Before
the flash driver could write they were kept in RAM by an option that has since
been removed. Without *some* store, `bt_persistent_storage_store_ble_pairing()` fails,
`bt_driver_cb_handle_create_bonding()` bails, and there is no PPoGATT session at
all — a silent failure with nothing in the log but `No intent for connection`.

## Known bug: crash on connect

The watch advertises correctly as a Gabbro but **crashes as soon as a central
connects**, before any pairing traffic. The fault is always
`mcause=2` with `ra=0x403843f0` inside the controller blob's
`r_sch_arb_event_start_isr_hack`, reading offset 24 of a scheduler element whose
address is `1` — i.e. `co_list_pop_front()` walked a `next` pointer that had
already been corrupted on an earlier interrupt.

Heap exhaustion, allocation from ISR context, dispatch-table damage and
allocator/blob address overlap have all been measured and excluded. Hardware
watchpoints on the list head are useless: the scheduler writes it constantly and
each halt costs ~40 ms, which stops the radio outright.

## Next steps

1. **Find the corrupting write.** Sample `*(uint32_t *)0x3fcdfbac` on entry and
   exit of `esp32c3_intr_dispatch()`; whether it goes bad inside a handler or
   between handlers is the discriminating bit.
2. **Pair with the Pebble app** over PPoGATT.
3. **Persist bonds** — needs real flash write/erase.
