#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0
"""Embed an ARM Pebble app as a C array for the Thumb interpreter to run.

The firmware sideloads one app at startup as a fixture. Its binary is an ARM
build, so it cannot be linked -- it is carried as data and interpreted.
"""

import argparse
import os
import sys


def emit_array(out, name, data):
    out.write(f"const uint8_t {name}[] = {{\n")
    for i, byte in enumerate(data):
        if i % 12 == 0:
            out.write("  ")
        out.write("0x%02x," % byte)
        out.write("\n" if i % 12 == 11 else " ")
    if len(data) % 12 != 0:
        out.write("\n")
    if not data:
        out.write("  0x00,\n")
    out.write("};\n")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--input", required=True, help="pebble-app.bin to embed")
    p.add_argument("--output", required=True, help="generated .c file")
    args = p.parse_args()

    if not os.path.exists(args.input):
        sys.exit(f"arm_sideload: {args.input} not found")
    with open(args.input, "rb") as f:
        app = f.read()

    # An app_resources.pbpack beside the binary is optional.
    res_path = os.path.join(os.path.dirname(args.input), "app_resources.pbpack")
    res = b""
    if os.path.exists(res_path):
        with open(res_path, "rb") as f:
            res = f.read()

    with open(args.output, "w") as out:
        out.write("/* Generated from an ARM sideload pebble-app.bin */\n")
        out.write("#include <stddef.h>\n#include <stdint.h>\n\n")
        emit_array(out, "g_arm_hello_bin", app)
        out.write("const size_t g_arm_hello_bin_len = sizeof(g_arm_hello_bin);\n")
        emit_array(out, "g_arm_hello_res", res)
        out.write(f"const size_t g_arm_hello_res_len = {len(res)};\n")


if __name__ == "__main__":
    main()
