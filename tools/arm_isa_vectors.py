#!/usr/bin/env python3
"""Generate machine-state vectors for the Thumb interpreter from a real ARM core.

Reasoning about Thumb semantics by hand does not survive contact with a compiler's output: every
interpreter bug found so far was found by disagreeing with hardware, not by reading the
architecture manual. Unicorn is a real ARM core, so this runs a code fragment there from a known
machine state, records what came out, and emits a C table that
tests/fw/test_arm_thumb_isa.c replays through our decoder.

Every fragment ends in `bx lr` with lr pointing at a landing pad, and both sides run until the
program counter reaches it. That keeps the comparison exact where a fixed instruction count
would not: QEMU folds an IT block into one translation unit, so its program counter skips the
conditional instructions, and a jump table that branches to the wrong case arrives at the pad
with the wrong registers rather than at a different address.

    tools/arm_isa_vectors.py --pbw apps/pbw/pebgobrrrr/pebble-app.bin \
        --out tests/fixtures/arm_isa/arm_isa_vectors.auto.h

Needs the unicorn package, and an arm-none-eabi assembler for the named fragments.
"""

import argparse
import binascii
import os
import random
import re
import struct
import subprocess
import sys
import tempfile

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_PROT_ALL, UcError
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_CPSR, UC_ARM_REG_PC, UC_ARM_REG_SP, \
    UC_ARM_REG_LR

BASE = 0x20000000
CODE_BYTES = 0x800
IMAGE_BYTES = 0x1000
DATA = BASE + CODE_BYTES
SENTINEL = 0x400        # where a fragment lands when it is done
STACK = 0xF00
REGS = [UC_ARM_REG_R0 + i for i in range(13)]
BX_LR = b"\x70\x47"

# Fragments that pin down semantics a real app got wrong. Each of these ran incorrectly on
# hardware, and none of them is visible to a sweep of single instructions.
NAMED = [
    ("ite_both_arms",
     "cmp r2, #0\n ite eq\n moveq r0, #1\n movne r1, #15",
     "both arms of an ite ran: the 16-bit forms set flags inside the block"),
    ("it_block_no_flags",
     "cmp r3, r4\n itte hi\n movhi r0, #11\n addhi r1, r1, #1\n movls r2, #7",
     "16-bit data processing must not write flags inside an IT block"),
    ("shift_carry_chain",
     "lsls r0, r0, #1\n adcs r1, r1, r1\n rrxs r2, r2\n adcs r3, r3, r3",
     "soft float moves 64-bit intermediates through shifts and carries"),
    ("shift_amount_byte",
     "lsls r0, r0, r5\n lsrs r1, r1, r6\n asrs r2, r2, r7",
     "a shift by a register uses bits [7:0], not the whole register"),
    ("revsh_masks",
     "revsh r0, r1\n rev r2, r3\n rev16 r4, r5",
     "revsh sign-extends the low halfword and must not drag in byte 2"),
    ("stm_base_in_list",
     "mov r3, r7\n stm r3!, {r0, r1, r2, r3}",
     "stm writes back even when the base is in the list; that exception is ldm's"),
    ("tbb_jump_table",
     "and r0, r0, #3\n tbb [pc, r0]\n"
     ".byte (1f-0f)/2, (2f-0f)/2, (3f-0f)/2, (4f-0f)/2\n"
     "0:\n1: movs r1, #10\n bx lr\n2: movs r1, #20\n bx lr\n"
     "3: movs r1, #30\n bx lr\n4: movs r1, #40",
     "a tbb at an odd halfword must not word-align its table base"),
    ("ldr_negative_pc",
     "b 1f\n .align 2\n .word 0x1234abcd\n1: ldr.w r0, [pc, #-8]",
     "a literal pool placed behind the code is reached with a negative offset"),
    ("umlal_smlal",
     "umull r0, r1, r2, r3\n umlal r4, r5, r2, r3\n smlal r6, r7, r2, r3",
     "the accumulating long multiplies were not decoded at all"),
]


def assemble(source, tools):
    """Assemble a Thumb fragment and return its bytes."""
    with tempfile.TemporaryDirectory() as tmp:
        src, obj, binf = (os.path.join(tmp, n) for n in ("f.s", "f.o", "f.bin"))
        with open(src, "w") as f:
            f.write(".syntax unified\n.thumb\n.thumb_func\n.global _f\n_f:\n" + source + "\n")
        subprocess.run([tools + "as", "-mthumb", "-mcpu=cortex-m3", "-o", obj, src], check=True)
        subprocess.run([tools + "objcopy", "-O", "binary", obj, binf], check=True)
        return open(binf, "rb").read()


def disassemble(code, tools):
    """One line of disassembly per instruction, for a failing test to print."""
    with tempfile.TemporaryDirectory() as tmp:
        binf = os.path.join(tmp, "f.bin")
        open(binf, "wb").write(code)
        out = subprocess.run([tools + "objdump", "-D", "-b", "binary", "-m", "arm",
                              "-M", "force-thumb", binf], capture_output=True, text=True).stdout
    parts = []
    for line in out.splitlines():
        m = re.match(r"\s+[0-9a-f]+:\s+[0-9a-f ]+\t(.*)", line)
        if m:
            parts.append(re.sub(r"\s+", " ", m.group(1).split(";")[0]).strip())
    return " / ".join(parts) or code.hex()


def fill(n):
    """The data region both sides start from."""
    return bytes((i * 31 + 7) & 0xFF for i in range(n))


def harvest(path, limit):
    """Every distinct instruction encoding in an app binary, in the order it appears."""
    blob = open(path, "rb").read()
    seen, out, i = set(), [], 0
    while i + 2 <= len(blob):
        hw = struct.unpack_from("<H", blob, i)[0]
        wide = (hw & 0xF800) in (0xF000, 0xF800, 0xE800)
        n = 4 if wide and i + 4 <= len(blob) else 2
        enc = blob[i:i + n]
        if enc not in seen:
            seen.add(enc)
            out.append(enc)
        i += n
    return out[:limit]


def machine_state(rng, all_pointers=False):
    """A machine state. Half the registers point into the data region so loads and stores land;
    all of them do when an encoding could not be run any other way, which is what a load with a
    base register the sweep happened to fill with a random value needs."""
    regs = [DATA + (rng.randrange(0, 0x600) & ~3) if all_pointers or i % 2 else rng.getrandbits(32)
            for i in range(13)]
    return regs, rng.getrandbits(4) << 28


def run(code, regs, nzcv, steps=0):
    """Run on a real ARM core.

    steps=0 runs to the landing pad and raises if the fragment does not get there. steps=N
    executes exactly N instructions instead and reports where the program counter ended up --
    the only way to cover a branch, which leaves the fragment and never returns.
    """
    uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
    uc.mem_map(BASE, IMAGE_BYTES, UC_PROT_ALL)
    uc.mem_write(BASE, code)
    uc.mem_write(BASE + SENTINEL, b"\x00\xbf" * 8)
    uc.mem_write(DATA, fill(IMAGE_BYTES - CODE_BYTES))
    uc.reg_write(UC_ARM_REG_CPSR, nzcv | 0x30)   # mode first: writing it banks sp and lr
    for reg, val in zip(REGS, regs):
        uc.reg_write(reg, val)
    uc.reg_write(UC_ARM_REG_SP, BASE + STACK)
    uc.reg_write(UC_ARM_REG_LR, BASE + SENTINEL + 1)
    if steps:
        uc.mem_write(BASE + len(code), b"\x00\xbf" * 8)
        uc.emu_start(BASE | 1, BASE + CODE_BYTES, 1000000, steps)
    else:
        uc.emu_start(BASE | 1, BASE + SENTINEL, 1000000, 64)
        if uc.reg_read(UC_ARM_REG_PC) != BASE + SENTINEL:
            raise UcError(0)
    out = [uc.reg_read(r) for r in REGS]
    out += [uc.reg_read(UC_ARM_REG_SP), uc.reg_read(UC_ARM_REG_LR)]
    mem = bytes(uc.mem_read(DATA, IMAGE_BYTES - CODE_BYTES))
    return (out, uc.reg_read(UC_ARM_REG_CPSR) & 0xF0000000, binascii.crc32(mem),
            uc.reg_read(UC_ARM_REG_PC))


def emit(vectors, out):
    w = out.write
    w("/* SPDX-FileCopyrightText: 2026 Core Devices LLC */\n")
    w("/* SPDX-License-Identifier: Apache-2.0 */\n\n")
    w("/* AUTOGENERATED by tools/arm_isa_vectors.py against unicorn -- do not edit. */\n\n")
    w("#pragma once\n\n#include <stdbool.h>\n#include <stdint.h>\n\n")
    for name, value in (("BASE", BASE), ("CODE_BYTES", CODE_BYTES), ("IMAGE_BYTES", IMAGE_BYTES),
                        ("SENTINEL", SENTINEL), ("STACK", STACK)):
        w(f"#define ARM_ISA_VEC_{name} 0x{value:x}u\n")
    w("\n#define ARM_ISA_VEC_MAX_CODE 64\n\n")
    w("typedef struct {\n"
      "  const char *name;\n"
      "  const char *disasm;\n"
      "  bool named;  //!< written by hand to pin a semantic, rather than harvested\n"
      "  uint8_t steps;  //!< 0: run to the landing pad; N: run N instructions and check pc\n"
      "  uint8_t code[ARM_ISA_VEC_MAX_CODE];\n"
      "  uint8_t code_len;\n"
      "  uint32_t in_r[13];\n"
      "  uint32_t in_nzcv;\n"
      "  uint32_t out_r[15];  //!< r0-r12, then sp and lr\n"
      "  uint32_t out_nzcv;\n"
      "  uint32_t out_mem_crc;\n"
      "  uint32_t out_pc;\n"
      "} ArmIsaVector;\n\n")
    w("static const ArmIsaVector s_arm_isa_vectors[] = {\n")
    for name, disasm, named, steps, code, regs, nzcv, out_r, out_nzcv, crc, pc in vectors:
        w("  {\n")
        w(f'    .name = "{name}",\n    .disasm = "{disasm}",\n')
        w(f"    .named = {'true' if named else 'false'},\n    .steps = {steps},\n")
        w("    .code = {" + ", ".join(f"0x{b:02x}" for b in code) + "},\n")
        w(f"    .code_len = {len(code)},\n")
        w("    .in_r = {" + ", ".join(f"0x{v:08x}u" for v in regs) + "},\n")
        w(f"    .in_nzcv = 0x{nzcv:08x}u,\n")
        w("    .out_r = {" + ", ".join(f"0x{v:08x}u" for v in out_r) + "},\n")
        w(f"    .out_nzcv = 0x{out_nzcv:08x}u,\n    .out_mem_crc = 0x{crc:08x}u,\n")
        w(f"    .out_pc = 0x{pc:08x}u,\n")
        w("  },\n")
    w("};\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--pbw", action="append", default=[],
                    help="an app binary to harvest encodings from; repeatable")
    ap.add_argument("--out", required=True)
    ap.add_argument("--limit", type=int, default=600, help="encodings per binary")
    ap.add_argument("--states", type=int, default=3, help="machine states tried per encoding")
    ap.add_argument("--seed", type=int, default=20260918)
    ap.add_argument("--gaps", help="write the encodings no machine state exercised here")
    ap.add_argument("--tools", default=os.path.expanduser(
        "~/pebbleos-sdk-0.1.6/arm-none-eabi/bin/arm-none-eabi-"),
        help="prefix of the arm-none-eabi toolchain")
    args = ap.parse_args()

    rng = random.Random(args.seed)
    vectors, refused, gaps = [], 0, []

    for name, source, why in NAMED:
        code = assemble(source, args.tools)
        if not code.endswith(BX_LR):
            code += BX_LR
        if len(code) > 64:
            sys.exit(f"named fragment {name} is {len(code)} bytes; raise ARM_ISA_VEC_MAX_CODE")
        regs, nzcv = machine_state(rng)
        try:
            out_r, out_nzcv, crc, pc = run(code, regs, nzcv)
        except UcError as e:
            sys.exit(f"named fragment {name} did not reach the landing pad: {e}")
        vectors.append((name, why, True, 0, code, regs, nzcv, out_r, out_nzcv, crc, pc))

    for path in args.pbw:
        tag = re.sub(r"\W", "_", path.split("/")[-2] if "/" in path else path)
        for idx, enc in enumerate(harvest(path, args.limit)):
            code = enc + BX_LR
            done = 0
            for _ in range(args.states):
                regs, nzcv = machine_state(rng)
                try:
                    out_r, out_nzcv, crc, pc = run(code, regs, nzcv)
                except UcError:
                    refused += 1
                    continue
                vectors.append((f"{tag}_{idx}_{done}", disassemble(enc, args.tools), False, 0,
                                code, regs, nzcv, out_r, out_nzcv, crc, pc))
                done += 1
            if done:
                continue
            # QEMU folds an IT block into one translation unit, so unicorn's program counter
            # skips the conditional instructions and single-stepping an IT compares nothing
            # meaningful. The named fragments cover IT semantics instead.
            if len(enc) == 2 and (enc[1] & 0xFF) == 0xBF and (enc[0] & 0x0F) != 0:
                gaps.append((tag, enc, "it (folded by qemu; covered by the named fragments)"))
                continue
            # A branch leaves the fragment and never returns to the pad. Execute the single
            # instruction instead and compare where the program counter went: control flow is
            # where the costliest bug so far lived, so it cannot be the part left uncovered.
            for attempt in range(2 * args.states):
                # Later attempts point every register at the data region: an encoding that got
                # this far is usually a load or store whose base register the sweep happened to
                # fill with a random value.
                regs, nzcv = machine_state(rng, all_pointers=attempt >= args.states)
                try:
                    out_r, out_nzcv, crc, pc = run(enc, regs, nzcv, steps=1)
                except UcError:
                    refused += 1
                    continue
                vectors.append((f"{tag}_{idx}_step{done}", disassemble(enc, args.tools), False, 1,
                                enc, regs, nzcv, out_r, out_nzcv, crc, pc))
                done += 1
                if done >= args.states:
                    break
            if done == 0:
                gaps.append((tag, enc, disassemble(enc, args.tools)))

    with open(args.out, "w") as out:
        emit(vectors, out)
    print(f"{len(vectors)} vectors written to {args.out}; "
          f"{refused} machine states did not reach the landing pad", file=sys.stderr)

    # An encoding no state reached the pad from is unverified, not proven wrong: it branches
    # somewhere, or unicorn refused every address the random state pointed it at. These are what
    # the sweep does not cover, and the list is where a hand-written fragment is worth adding.
    if gaps:
        print(f"{len(gaps)} encodings were never exercised", file=sys.stderr)
    if args.gaps:
        with open(args.gaps, "w") as out:
            for tag, enc, disasm in gaps:
                out.write(f"{tag}\t{enc.hex()}\t{disasm}\n")


if __name__ == "__main__":
    main()
