#!/usr/bin/env python3
"""Report where the ARM guest ABI and the firmware's own RISC-V ABI disagree.

An interpreted app was compiled for ARM AAPCS; the firmware it calls into was compiled for
RISC-V ILP32. Most of the two agree, and the places they do not are silent -- the call is made,
arguments land in the wrong registers, and the app misbehaves rather than faulting. Three
things are checked, all against the built firmware's own DWARF and jump table rather than
against a header, so what is reported is what the watch will actually do:

  * jump-table slots that are NULL. An app calling one branches to address zero.
  * struct arguments passed by value and larger than two words. ARM passes them in registers
    and on the stack; RISC-V ILP32 passes anything over eight bytes by reference, so the
    generic bridge hands the first word over as the struct's address.
  * struct returns of five to eight bytes. ARM returns anything over four bytes through a
    hidden pointer, RISC-V returns up to eight in registers, so the bridge has to know which
    entry points need the hidden pointer synthesised.

    tools/arm_abi_report.py --elf build/pebbleos.elf --names build/src/fw/sdk_call_names.auto.c

Requires pyelftools and a riscv objdump.
"""

import argparse
import re
import subprocess
import sys

from elftools.elf.elffile import ELFFile

INTERP = "src/fw/process_management/arm_thumb_interp.c"
AGGREGATE = ("DW_TAG_structure_type", "DW_TAG_union_type", "DW_TAG_class_type")
TRANSPARENT = ("DW_TAG_typedef", "DW_TAG_const_type", "DW_TAG_volatile_type",
               "DW_TAG_restrict_type")

# Entry points whose by-value struct argument is ignored by the implementation, so the ABI
# disagreement cannot be observed. Listed rather than silently dropped.
INERT = {
    "app_smartstrap_subscribe": "stub returns SmartstrapResultNotPresent and keeps no handlers",
}


def jump_table(elf_path, names_path, objdump):
    body = open(names_path).read().split("g_pbl_system_tbl_names[] = {", 1)[1]
    names = re.findall(r'"([^"]*)"', body.split("};", 1)[0])

    syms = {}
    for line in subprocess.run(["nm", elf_path], capture_output=True, text=True).stdout.splitlines():
        parts = line.split()
        if len(parts) == 3:
            syms.setdefault(parts[2], int(parts[0], 16))
    base = syms["g_pbl_system_tbl"]

    dump = subprocess.run([objdump, "-s", "-j", ".text", "--start-address", hex(base),
                           "--stop-address", hex(base + 4 * len(names)), elf_path],
                          capture_output=True, text=True).stdout
    words = []
    for line in dump.splitlines():
        m = re.match(r"\s*[0-9a-f]+\s+((?:[0-9a-f]{8} ){1,4})", line)
        if m:
            words += [int.from_bytes(bytes.fromhex(w), "little") for w in m.group(1).split()]
    if len(words) < len(names):
        sys.exit(f"read {len(words)} table words for {len(names)} names")
    return names, words[:len(names)]


def resolve(die):
    """Strip typedefs and cv-qualifiers. Returns (tag, byte_size, name)."""
    for _ in range(16):
        if die is None:
            break
        if die.tag in TRANSPARENT:
            die = type_of(die)
            continue
        size = die.attributes.get("DW_AT_byte_size")
        name = die.attributes.get("DW_AT_name")
        return (die.tag, size.value if size else None,
                name.value.decode() if name else None)
    return (None, None, None)


def type_of(die):
    at = die.attributes.get("DW_AT_type")
    if at is None:
        return None
    return die.cu.get_DIE_from_refaddr(at.value + die.cu.cu_offset)


def signatures(elf_path, wanted):
    """For each wanted symbol: its oversized by-value struct arguments, and its struct return."""
    out = {}
    with open(elf_path, "rb") as f:
        dwarf = ELFFile(f).get_dwarf_info()
        for cu in dwarf.iter_CUs():
            for die in cu.iter_DIEs():
                if die.tag != "DW_TAG_subprogram":
                    continue
                name = die.attributes.get("DW_AT_name")
                if not name:
                    continue
                name = name.value.decode()
                if name not in wanted or name in out:
                    continue
                big = []
                for i, child in enumerate(d for d in die.iter_children()
                                          if d.tag == "DW_TAG_formal_parameter"):
                    tag, size, tname = resolve(type_of(child))
                    if tag in AGGREGATE and size and size > 8:
                        pname = child.attributes.get("DW_AT_name")
                        big.append((i, pname.value.decode() if pname else "?", tname, size))
                tag, size, tname = resolve(type_of(die))
                ret = (tname, size) if tag in AGGREGATE and size else None
                out[name] = (big, ret)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--elf", default="build/pebbleos.elf")
    ap.add_argument("--names", default="build/src/fw/sdk_call_names.auto.c")
    ap.add_argument("--interp", default=INTERP)
    ap.add_argument("--objdump", default="riscv64-elf-objdump")
    args = ap.parse_args()

    names, words = jump_table(args.elf, args.names, args.objdump)
    interp = open(args.interp).read()
    ret8_table = interp.split("prv_is_ret8", 1)[-1].split("}", 1)[0]

    nulls = [n for n, w in zip(names, words) if w == 0]
    live = {n for n, w in zip(names, words) if w and not n.startswith("!")}

    print(f"jump table: {len(names)} slots, {len(live)} exported, {len(nulls)} NULL")
    print("\nNULL SLOTS -- an app calling one branches to address 0:")
    for n in nulls:
        removed = n.startswith("!removed:")
        print(f"  {n.removeprefix('!removed:'):<48} "
              f"{'export removed upstream' if removed else 'MISSING SYMBOL'}")

    sigs = signatures(args.elf, live)
    missing = live - set(sigs)
    if missing:
        print(f"\nWARNING: no DWARF for {len(missing)} exported entry points: "
              f"{', '.join(sorted(missing)[:8])}")

    print("\nBY-VALUE STRUCT ARGUMENTS OVER 8 BYTES "
          "-- ARM passes them by value, RISC-V by reference:")
    unhandled = 0
    for name in sorted(sigs):
        big, _ = sigs[name]
        for i, pname, tname, size in big:
            if name in INERT:
                state = f"inert ({INERT[name]})"
            elif re.search(rf"\(uintptr_t\)\s*{re.escape(name)}\b", interp):
                state = "bridged"
            else:
                state = "UNBRIDGED"
                unhandled += 1
            print(f"  {name:<46} arg#{i} {pname}: {tname or '?'} "
                  f"({size} bytes)  [{state}]")
    print(f"  -- {unhandled} unbridged")

    print("\nSTRUCT RETURNS OF 5 TO 8 BYTES "
          "-- ARM returns through a hidden pointer, RISC-V in registers:")
    unhandled = 0
    for name in sorted(sigs):
        _, ret = sigs[name]
        if not ret or not 4 < ret[1] <= 8:
            continue
        listed = re.search(rf"\b{re.escape(name)}\b", ret8_table) is not None
        unhandled += 0 if listed else 1
        print(f"  {name:<46} returns {ret[0] or '?'} ({ret[1]} bytes)  "
              f"[{'in prv_is_ret8' if listed else 'MISSING from prv_is_ret8'}]")
    print(f"  -- {unhandled} missing")


if __name__ == "__main__":
    main()
