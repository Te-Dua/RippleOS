# PebbleOS

PebbleOS is the operating system running on Pebble smartwatches.

## Organization

- `docs`: project documentation
- `drivers`: hardware drivers
- `pebble`: the Pebble application, the watch firmware built on PebbleOS
- `resources`: firmware resources (icons, fonts, etc.)
- `samples`: other applications built on PebbleOS, e.g. `hello_world`
- `sdk`: application SDK generation files
- `subsys`: OS subsystems, e.g. logging
- `tests`: tests
- `third_party`: third-party code in git submodules, also includes glue code
- `tools`: a variety of tools or scripts used in multiple areas, from build
  system, tests, etc.
- `tools/libs`: Python packages used in multiple areas, e.g. log dehashing,
  console, etc.
- `tools/libs/pbl-cli`: the `pbl` developer CLI
- `tools/cmake`: generators the CMake builds shell out to
- `sdk/waftools`: waf plugins bundled into the SDK app developers build with

## Documentation

Contributor documentation lives in `docs/` (published at
https://pebbleos.readthedocs.io). Prefer pointing to or extending those
pages over duplicating knowledge here: `docs/community/contributing.md`
(DCO, commit and AI-usage rules), `docs/pbl/` (the `pbl`
CLI, one page per command, and `extending.md` for how to extend it),
`docs/sdk/exporting.md` (SDK export machinery),
`docs/development/emulation/emulator.md` (emulator workflow),
`docs/development/tests/integration.md` (pytest suite on QEMU and devices),
`docs/development/riscv/esp32c3_flashing.md` (building, flashing and the
console on ESP32-C3 hardware), `docs/development/riscv/esp32c3_app_memory.md`
(how much heap a third-party app gets there, and how to read a failure).

## Code style

- clang-format for C code, the version pinned in `requirements.txt`; other
  versions format some lines differently and fail CI
- ruff for Python code
- Keep code comments short and concise. Extended descriptions can be kept in
  the Git commit message.
- Do not put references to issues in the code, only add those to the Git commit message.

## Logging

- `PBL_LOG_WRN` / `PBL_LOG_ERR` are for warnings and errors — use them as
  the names suggest.
- Default to `PBL_LOG_DBG` for routine lifecycle / state-transition logs.
  Reserve `PBL_LOG_INFO` for events that genuinely warrant attention in a
  default-level log capture; if a code path can fire repeatedly under
  normal use (e.g. play/pause spam, frequent state changes), it must not
  log at INFO.

## ESP32-C3 hardware

This board runs third-party ARM apps under an interpreter, so it has
constraints the other platforms do not. Read
`docs/development/riscv/esp32c3_app_memory.md` before concluding that an app
which misbehaves has found a firmware bug — most of them are out of heap, and
the console says so in one line once the hashed logs are decoded.

Three things about it cost an afternoon each if rediscovered:

- **Only one reader on `/dev/ttyACM*` at a time.** Two processes split the byte
  stream between them, so captures come back short with lines missing and it
  reads as a firmware that has stopped talking.
- **The console dies on its own** after the board idles, and reattaching does
  not revive it. The USB device stays enumerated, so it looks exactly like a
  wedged watch. `esptool --chip esp32c3 --port <port> --after watchdog-reset
  chip-id` brings it back without touching flash. Silence is not evidence of a
  hang.
- **The device re-enumerates between `ttyACM0` and `ttyACM1`** on every flash.
  Check the path each time.

A failing assert hangs this board rather than rebooting it, so anything that
walks memory from a task that is being torn down — `heap_calc_totals()`,
`pbl_thread_stack_info()` — takes the watch down with no console output. Read
lock-free fields instead, and sample stacks from a task that is running.

## Firmware development

- Configure: `pbl configure --board BOARD_NAME`

  - Board names can be obtained from `pbl configure --help`
  - `-DCONFIG_RELEASE=y` enables release mode
  - `-DCONFIG_MFG=y` enables manufacturing mode
  - `--variant=normal|prf` selects build variant (default: normal)

- Build firmware: `pbl build`
- Run tests: `pbl test`

## Hardware on this host

- `pbl lab --json` lists the watches, power supplies and dongles wired to
  this host (from its lab file), whether their ports are there, which one
  runs the build, and which session holds each port. Check it instead of
  guessing serial ports; device commands take their ports from it.
- `pbl power on` powers the build's watch from its lab supply and keeps it
  powered in the background until `pbl power off`; meanwhile
  `pbl power measure --json`, or `start`/`stop` around other work, measure
  its current. Power it off when done: it blocks itest on that watch. See
  `docs/pbl/power.md`.
- A port held by another session is in use: wait, with `--wait [SECONDS]` on
  the command, or ask, never kill the holder. See `docs/pbl/lab.md`.

## Submodules in agent workspaces

The submodules are large. In disposable or isolated agent workspaces, do not
initialize every submodule recursively. Initialize only the submodule needed
for the current build or task, using a shallow clone:

```
git submodule update --init --depth 1 -- path/to/submodule
```

Add `--recursive` only when that specific submodule requires its own nested
submodules. If a task needs submodule history, deepen only that submodule.
Workspace providers should reuse local Git object stores and copy-on-write
checkouts when available; agents must not symlink a writable submodule checkout
from another workspace because that breaks workspace isolation.

## Adding a new SDK function

Exposing a function to third-party apps requires three coordinated changes
(applib wrapper + syscall, `exported_symbols.json` registration, SDK
revision bump) — the firmware build alone won't surface it to apps. Follow
`docs/sdk/exporting.md` whenever an `applib/` function should
become callable from user apps.

## Git rules

Main rules:

- Commit using `-s` git option, so commits have `Signed-Off-By`
- Always add an `Assisted-by: LLM` trailer; never name the model, tool or vendor
  (no `Co-Authored-By` lines)
- Commit in small chunks, trying to preserve bisectability
- Commit format is `area: short description`, with longer description in the
  body if necessary
- Run `gitlint` on every commit to verify rules are followed
- Follow the pull request and AI rules in `docs/community/contributing.md`

Others:

- If fixing Linear or GitHub issues, include in the commit body a line with
  `Fixes XXX`, where XXX is the issue number.
