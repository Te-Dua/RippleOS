# How much memory an ESP32-C3 app gets

Most store apps that fail on this board fail for the same reason, and it shows
up in four different disguises: a background that never loads, one that renders
as garbage, a watchface that crash-loops, a clock that does not draw. All of
them are an app built for a platform with more RAM than this board hands it.

This is how the budget is arrived at, how to tell which of those you are
looking at, and what is left to give.

## The formula

An app's heap is what remains of the app segment after the app itself:

```
heap = CONFIG_APP_RAM_ESP32C3_SEGMENT_SIZE
     - 32                    stack guard
     - 8,160                 app stack (8 KiB less the guard)
     - virtual_size          the app's own .text + .data + .bss
     - 4,096                 ARM guest stack, interpreted apps only
```

**It varies per app**, which is why the same firmware looks fine with one
watchface and hopeless with another. `virtual_size` is in the app's header and
also printed at launch:

```
[rv] arm_app: interpret 'TamaTime' virt=6560 base=0x3fcb9900
```

Three real examples against a 95,784 byte segment:

| app | image | heap |
| --- | ---: | ---: |
| Digital Blue Layers | 2,592 | 80,904 |
| TamaTime | 6,560 | 76,936 |
| TimeStyle | 25,344 | 58,152 |

The 12,288 bytes of stack are the price of interpretation: a native app on
Gabbro pays 4,096 and no guest stack. That is 8 KiB off every app's heap here,
and it is the port's doing rather than the chip's.

## What an app is asking for

A full-screen bitmap is one byte per pixel, and the size depends on the
platform the slice was built for, not on this panel:

| slice | full screen | 8-bit bitmap |
| --- | --- | ---: |
| chalk | 180x180 | 32,400 |
| basalt | 144x168 | 24,192 |
| emery | 200x228 | 45,600 |
| gabbro | 260x260 | 67,600 |
| this panel | 240x240 | 57,600 |

uPNG allocates `(row_bytes * height) + height` in one block -- the extra byte
per row is the filter byte -- so a Gabbro background is a single **67,860 byte**
allocation. An app that also wants AppMessage, or a second bitmap, needs that
much again in smaller pieces.

Two numbers worth keeping in mind: a **Chalk** app is built for a 66 KiB
segment, which is *less* than this board gives, so chalk slices fit with room
to spare. A **Gabbro** app is built for 132 KiB.

## Reading a failure

Every shape below has a distinct line. Capture the console over a launch and
look for these before theorising.

**Out of memory, and by how much.** The decoder reports what it asked for
against the heap:

```
E gbitmap_png.c:128> PNG OOM want 67860 used 392 peak 68256 of 69216
```

`want` versus `of` says whether the allocation is bigger than the whole heap --
in which case no amount of tuning helps and the slice is simply too big for the
board. `used` versus `peak` says whether something large was allocated and
freed earlier in the same run.

**Croaked rather than refused.** An app heap exhaustion is fatal; the app is
killed and the watchface relaunched, which looks like a crash loop:

```
CROAK OOM: Failed to alloc 2108 bytes (used 70872, free 2184, max_free 1840)
App fault! {31b51f52-...} PC: 0 LR: ???
Watchface crashed (id=216); relaunching
```

That `PC: 0` is the croak's synthetic crash info, not a jump to address zero.
The CROAK line is hashed -- see the dehashing recipe in
[esp32c3_flashing.md](esp32c3_flashing.md) -- and without decoding it this is
indistinguishable from a hang.

**Heap usage when the app exits.** Printed for every third-party app:

```
Heap Usage for App <TamaTime>: Total Size <76936B> Used <22632B> Still allocated <0B>
timers peak 28 of 64, kheap peak M of 59360
[stack] main X bg Y timers Z
```

`Total Size` is the formula above, so it doubles as a check that the app's
image is what you think. `Used` is the high-water mark, not the current figure.

**Not a memory problem at all.** A guest memory refusal reports the instruction
that was stopped and the registers behind it:

```
[rv] arm_app: callback fault line 1754 addr=0x4c pc=0x3fcbe4e0 sp=0x3fcc1068
[rv] arm_app: cb fn=0x3fcbadc4 in=3fcc1f4c,3fcdc39c,2,23ecb44
[rv] arm_app: cb r0-7 3fcc1098,4c,67,4c,0,3fcc10ec,4c,9d
```

A 16-bit load can only base off r0-r7, so the bad pointer is among them. Those
values are often recognisable: `0x4c` and `0x67` are 76 and 103, which is row 0
of `g_gbitmap_legacy_3x_data_row_infos`.

**The watch reboots while switching apps, and the app was never at fault.**
This one has nothing to do with the app's memory, and it reads as "some apps
install, some do not":

```
deinit timeout expired, killing app forcefully
task is privileged, setting the syscall exit trap
*** CROAK: task stuck inside privileged code!
```

The app fetch itself succeeded -- look for `App fetch cleanup with result 0`
and a matching PutBytes CRC just above. What failed is tearing down the
*previous* app to make room for it.

`prv_force_stop_task_if_unprivileged()` decides whether a task can be killed
outright. On ARM it reads `CONTROL.nPRIV`; on RISC-V there is no privilege
split, so `arch_thread_saved_regs()` reports `control = 0` and that check reads
as "privileged" every time. The designed way out is the syscall exit trap, and
that cannot fire here either: `DEFINE_SYSCALL` on RISC-V is a plain direct call
with no entry or exit hook, so `process_manager_handle_syscall_exit()` is never
reached. Any app whose deinit overran the 3 s budget was therefore a guaranteed
reboot.

The port asks the interpreter instead, via `arm_interp_guest_stepping()`: a
guest app is safe to kill exactly while its own instructions are what is
executing. Note what the obvious alternative gets wrong -- "inside an OS call"
is **not** the same question, because `app_event_loop` is itself dispatched as
an OS call and stays on the stack for the app's whole life, so an OS-call depth
counter never returns to zero.

Two things this deliberately does not fix. A **native** firmware app that hangs
still croaks, because nothing here can prove it is safe to kill. And the 3 s
graceful deinit budget is tuned for native ARM execution, so interpreted
teardown is far slower -- which is why the failure was size-dependent rather
than universal.

## Where the RAM is

Measured from the linked image. The whole SoC has 361,472 bytes.

| bytes | what | reachable? |
| ---: | --- | --- |
| 95,784 | app segment | the thing being grown |
| 59,360 | kernel heap | peak logged at app exit; historically ~87% |
| 57,614 | `s_framebuffer`, the display | no |
| 57,614 | `FrameBuffer` inside `AppState`, per app | only by dropping compositing |
| 16,644 | seven kernel stacks | untouched bytes logged at app exit |
| 9,600 | `pool_acl_buf`, 32 BLE ACL buffers | raised from 10 after Android's install burst emptied it 106 times |
| 7,008 | `os_msys_1_data`, NimBLE mbufs | same risk class |
| 5,000 | BLE host task stack | same |
| 2,560 | TaskTimer pool, 64 slots | peak 28 |
| 3,360 | runtime-half remainder | a legacy 2.x framebuffer needs ~3,054 of it |

The two framebuffers together are 115,228 bytes, 32% of all SRAM. One is the
display; the other is where each app draws before the compositor blends it,
which is what makes app-to-app transitions possible.

**Anything taken from `.kernel_bss` has to be handed to `APP_RAM` explicitly.**
Kernel RAM is `SRAM - WORKER_RAM - APP_RAM`, so shrinking a kernel array grows
the kernel heap rather than the app segment. Raise
`CONFIG_APP_RAM_ESP32C3_SEGMENT_SIZE` by the same amount and the kernel heap
ends up where it started -- confirm with `_heap_start`/`_heap_end` in the ELF.
Moving bytes between the segment and the runtime half does not touch APP_RAM at
all.

## The slice question

The platform this watch advertises decides which slice the phone sends, and so
how much heap the app expects to have. It is a Kconfig choice in
`boards/esp32c3/Kconfig`:

- **Gabbro** (default) -- the app is handed the panel's own 240x240 and renders
  1:1. Its bundled art is authored for 260x260, so an app that assumes the
  platform's geometry rather than reading its layer bounds sits ten pixels off,
  and large backgrounds are the tightest fit on the board.
- **Chalk** -- `-DCONFIG_ESP32C3_PRESENT_AS_CHALK=y`. Everything fits
  comfortably, and the firmware already knows how: `app_manager` sizes an app's
  window from its SDK platform and the board declares `LEGACY_3X_DISP_COLS 180`.
  The cost is that 240/180 is 4:3, so every third row and column is duplicated
  and text reads as low resolution.

Four things have to agree or the phone gets contradictory answers: the metadata
byte in `firmware_metadata.h`, the hardware-version string in `mfg_serials.c`,
the model string in `mfg_info.c`, and the watch colour -- which *is* the model,
because `watch_info_get_model()` is a plain switch over it.

`Settings > Display > Legacy Apps` picks how a differently-sized app is scaled:
Centered, Scaled (Nearest, the default) or Scaled (Bilinear). Scaling only runs
when the app's framebuffer differs from the display; a same-size app is a
straight blit.

## Tools

- `tools/arm_abi_report.py` -- reads the built firmware's DWARF and jump table
  and reports NULL slots, by-value struct arguments over two words, and struct
  returns of five to eight bytes, each against what the bridge handles.
- `tools/arm_compat_report.py` -- SDK entry points carrying a callback, and
  whether anything wraps them.
- `tools/arm_isa_vectors.py` -- records machine states from a real ARM core for
  `tests/fw/test_arm_thumb_isa.c`.

To see what a slice actually costs before touching the watch, unzip the `.pbw`,
read `virtual_size` out of `pebble-app.bin`'s header, and walk the resource
pack with `tools/pbpack.py` for each PNG's IHDR. That is how a failure gets
attributed to a slice rather than to the firmware.
