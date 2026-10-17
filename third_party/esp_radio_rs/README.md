# esp-radio BLE controller for PebbleOS

Links Espressif's BLE controller for the ESP32-C3 through **esp-radio**, the
bare-metal Rust driver from `esp-rs/esp-hal`, instead of the hand-written OSI
shim in `third_party/esp_bt`.

## Why

`third_party/esp_bt` reimplements, in C, the OS interface the prebuilt
controller expects. Every divergence from what the blob actually wants is
invisible in any static comparison and costs a debugging session to find; six
were found and fixed without the radio ever transmitting. esp-radio drives the
same blobs bare metal -- no ESP-IDF, no IDF FreeRTOS, no IDF startup -- and
advertises on this board, so it is a proven implementation of exactly the
contract we kept getting subtly wrong.

## How it fits together

`esp-radio-rtos-driver` is a supported extension point: it "abstracts the
capabilities of FreeRTOS" so the scheduler can be supplied by the host
platform. PebbleOS is FreeRTOS, so `crate/src/rtos.rs` implements the
scheduler, semaphore and queue traits directly on PebbleOS's FreeRTOS, and
Rust's global allocator is wired to `kernel_malloc`. esp-radio therefore runs
on our scheduler and our heap.

Interrupts stay ours. esp-hal would normally supply the vector table via
`esp-riscv-rt`; PebbleOS owns `mtvec`, so `glue.c` defines the per-peripheral
handler names only to satisfy the linker. The one that matters, `RWBLE()`, is
exported by esp-radio and is called from `esp32c3_intr_dispatch()`.

## Building

Needs a Rust toolchain with the bare-metal RISC-V target:

    rustup default stable
    rustup target add riscv32imc-unknown-none-elf

`ESP_RADIO_RS_CRATE` must point at a checkout of `esp-rs/esp-hal` alongside
this crate, since the crate depends on it by path.
