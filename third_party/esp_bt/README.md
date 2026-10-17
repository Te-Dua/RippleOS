# Espressif BLE controllers

Espressif's BLE controllers for the ESP32-C3 and ESP32-C6, vendored as binaries. PebbleOS
supplies the NimBLE host (`third_party/nimble`); these binaries are the link
layer underneath it.

Everything here is Apache-2.0, the same licence as PebbleOS, so it lives in the
main tree rather than `third_party/nonfree`. See `LICENSE`.
Copyright (C) 2021 Espressif Systems.

## Provenance

Pinned to **ESP-IDF v6.0** (Arch package `esp-idf 6.0-1`, installed at `/opt/esp-idf`).

Chosen because a stock `bleprph` built from this exact tree advertises on this board, so
it is the version we can diff behaviour against. (v5.4.4 was tried first and behaves
identically, so the version is not load-bearing -- but matching the reference removes a
variable.)

```
5e950a8cf21e6eacebea617b4e36361892d93685c6dec12b9260fac4b4d59dcb  lib/esp32c3/libbtbb.a
1a39d0c2fd81c3963e19a6ad42a1c368912d0aae2865f51f97b8025d9042c5cf  lib/esp32c3/libbtdm_app.a
94c0e05bb4d5a79917a382496c108fff4ed96f784575550a6d931caaca104aa9  lib/esp32c3/libphy.a
7fe395d96e06119574587e81c5bd20cbb6be964b831b261e096f201f2f182bb0  ld/esp32c3/esp32c3.rom.api.ld
593d643c82a3c3d1a88de3502af08bdf94245e035894f8e02aebc4e92a2bf57a  ld/esp32c3/esp32c3.rom.bt_funcs.ld
1d26ca31692135d414dd72d6ac836fe993e9976b05ab10e0109a98904b788983  ld/esp32c3/esp32c3.rom.eco3_bt_funcs.ld
da03bcb48016c2c7c4cc776adcf66fb87356787e4c8d4e0ad64d72a2a454696a  ld/esp32c3/esp32c3.rom.eco3.ld
6f835571f5faf3a9a69c9c18c019d9a3efff4622de417593ab6d57be3bb8417d  ld/esp32c3/esp32c3.rom.ld
```

## ABI pinning — read before upgrading IDF

`osi_funcs_t` and `esp_bt_controller_config_t` are passed straight into the
binary. Their layouts are **not** stable across IDF releases, and a mismatch
corrupts memory inside code that cannot be debugged. For v5.4.4:

| Constant | Value | Source |
|---|---|---|
| `OSI_VERSION` | `0x0001000A` | `bt/controller/esp32c3/bt.c:130` |
| `OSI_MAGIC_VALUE` | `0xFADEBEAD` | `bt/controller/esp32c3/bt.c:133` |
| `ESP_BT_CTRL_CONFIG_MAGIC_VAL` | `0x5A5AA5A5` | `bt/include/esp32c3/include/esp_bt.h:26` |
| `ESP_BT_CTRL_CONFIG_VERSION` | `0x02509280` | `bt/include/esp32c3/include/esp_bt.h:33` |

(v5.4.4 uses `0x0001000B` and has an extra `_malloc_retention` entry in
`osi_funcs_t` — 61 function pointers against v6.0's 60. The constants and the layout
really do move.) `btdm_osi_funcs_register()` validates magic and version and returns
non-zero on mismatch; **never ignore its return value**, it is the only cheap
signal that the ABI has drifted.

## Why these linker scripts, and not the others

Most of the C3 link layer lives in chip ROM; the archive is comparatively thin
glue over it. The ROM `.ld` files are plain symbol assignments
(`sym = 0x4000xxxx;`), not `PROVIDE`, so a ROM definition wins and the linker
never extracts the archive member that would otherwise supply it.

Measured against these exact artifacts: the three archives reference 1515
symbols and define 1959; 198 remain external; the five scripts here resolve all
but these five —

- `memcpy`, `memcmp`, `memmove`, `memset`, `sprintf`, `atan` and the libgcc
  soft-float builtins come from our own newlib/libgcc.
- `phy_enter_critical`, `phy_exit_critical`, `phy_printf` are ours to implement.

IDF also ships `esp32c3.rom.ble_*.ld`. Those are **not** included here, and the
condition is inverted from what the names suggest: IDF includes
`esp32c3.rom.ble_50.ld` when BLE 5.0 is *disabled*, substituting a ROM
implementation for the archive's. Excluding them means the archive's own
implementations are used — self-consistent, at the cost of some flash. Do not
"fix" this by adding them without re-deriving the feature conditions from
`components/esp_rom/CMakeLists.txt`.

`eco3.ld` and `eco3_bt_funcs.ld` apply because the target is chip revision
v0.4 (`REV_MIN_FULL >= 3`). The `eco7` scripts need >= v1.1 and are not used.

## Refreshing

Copy from an ESP-IDF install of the pinned version:

```
I=/opt/esp-idf
cp $I/components/bt/controller/lib_esp32c3_family/esp32c3/libbtdm_app.a lib/esp32c3/
cp $I/components/esp_phy/lib/esp32c3/{libphy.a,libbtbb.a}                lib/esp32c3/
cp $I/components/esp_rom/esp32c3/ld/esp32c3.rom{,.api,.bt_funcs,.eco3,.eco3_bt_funcs}.ld ld/esp32c3/
cp $I/components/bt/include/esp32c3/include/esp_bt.h                     include/
cp $I/components/esp_phy/esp32c3/phy_init_data.c                         src/
cp $I/components/esp_phy/esp32c3/include/phy_init_data.h                 include/
cp $I/components/esp_phy/include/esp_phy_init.h                          include/
```

Then re-derive `osi_funcs_t` and `OSI_VERSION` from that tree's
`components/bt/controller/esp32c3/bt.c`, regenerate `esp32c3.rom.bt.ld` with the snippet
above, and refresh the checksums.

## Provenance — ESP32-C6

Not from ESP-IDF. These come from **esp-wifi-sys** at the revision esp-radio
already pins (`esp-rs/esp-wifi-sys` rev `2ea8e3e`, crate
`esp-wifi-sys-esp32c6`), so the controller binaries and the Rust port layer in
`third_party/esp_radio_rs` are from one tree rather than two that have to agree.

Note `libble_app.a` where the C3 has `libbtdm_app.a`: this part's controller is
a different generation, BLE-only, and the whole link layer is in the archive.
There is no `esp32c6.rom.bt.ld` or `bt_funcs.ld` in ESP-IDF or esp-rom-sys
because none exists -- so unlike the C3 there is no ROM/archive split to
arbitrate, and no chip-revision gate. The two ROM scripts vendored here are for
the PHY and coexistence, which `libphy.a` does call into ROM for.

```
3c5964b206aa9ae9843118d41812a477a7612414b7f03a3fce9f9aeb39774b32  lib/esp32c6/libble_app.a
f7b5843c87b0560e38ccc80fd5772024b26e5b085c45250802feecb735f29aba  lib/esp32c6/libbtbb.a
ba08d01bb0c7b1dacd4392546a026d616f7f5de695f0c83309aaf8711e4c5a9f  lib/esp32c6/libcoexist.a
6305d8aff0667d04d8bfeef3afe4ffe33005ec794a1898701aaa9b170e5c0f30  lib/esp32c6/libphy.a
7332fd77b2aeb34d5d9881e86e26a7521f2b315b3ad4116082f92eb1b6a19f35  ld/esp32c6/esp32c6.rom.phy.ld
44f3eb1af05908c117dd5fb5ede1a58e6a6e55aa7fc1bac6ae7495632996a2b6  ld/esp32c6/esp32c6.rom.coexist.ld
```
