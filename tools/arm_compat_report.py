#!/usr/bin/env python3
"""Report which callback-taking SDK functions the ARM->RISC-V bridge handles.

An interpreted app hands the firmware ARM function pointers. Unless something wraps them, the
firmware later calls an ARM address as native RISC-V code: on this part that is either a fault
or, more often, a feature that silently never happens. This finds every SDK entry point that
carries a function pointer and reports whether anything wraps it -- the interpreter's own list,
one of its special cases, or a wrap at the API's implementation site.

    tools/arm_compat_report.py --header build/sdk/<platform>/include/pebble.h
"""

import argparse
import os
import re
import subprocess


def callback_carrying_types(header):
    """Typedefs that are function pointers, plus structs that contain them."""
    fnptr = set(re.findall(r"typedef[^;{]*\(\s*\*\s*(\w+)\s*\)\s*\([^;]*\);", header))
    structs = set()
    for m in re.finditer(r"typedef\s+struct\s*\w*\s*\{(.*?)\}\s*(\w+)\s*;", header, re.S):
        body, name = m.group(1), m.group(2)
        if "(*" in body or any(t in body for t in fnptr):
            structs.add(name)
    return fnptr | structs


def split_params(params):
    parts, depth, cur = [], 0, ""
    for ch in params:
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        if ch == "," and depth == 0:
            parts.append(cur)
            cur = ""
        else:
            cur += ch
    if cur.strip():
        parts.append(cur)
    return parts


def functions_taking_callbacks(header, carriers):
    out = {}
    decls = re.findall(r"\n([A-Za-z_][\w \t\*]*?\b(\w+)\s*\(([^;{)]*(?:\([^)]*\)[^;{)]*)*)\)\s*;)",
                       header)
    for _, name, params in decls:
        parts = split_params(params)
        hits = [i for i, p in enumerate(parts)
                if (set(re.findall(r"\w+", p)) & carriers) or "(*" in p]
        if hits:
            out[name] = (hits, len(parts))
    return out


def wrapped_at_call_site(fw_root):
    """APIs that wrap guest pointers themselves, rather than through the interpreter."""
    pattern = "ARM_INTERP_WRAP_FP|ARM_INTERP_CALL_OR|arm_interp_wrap_fn|arm_interp_wrap_menu_callbacks"
    found = subprocess.run(["grep", "-rn", "-E", pattern, "--include=*.c", fw_root],
                           capture_output=True, text=True).stdout
    names = set()
    for line in found.splitlines():
        path, lineno, _ = line.split(":", 2)
        if path.endswith("arm_thumb_interp.c"):
            continue
        src = open(path).read().split("\n")
        for i in range(int(lineno) - 1, -1, -1):
            m = re.match(r"^[A-Za-z_][\w \t\*]*\b(\w+)\s*\([^;]*$", src[i])
            if m and not src[i].strip().startswith(("if", "for", "while", "switch", "return")):
                names.add(m.group(1))
                break
    return names


# Entry points whose implementation ignores the handlers it is given, so an unwrapped guest
# pointer is never called. tools/arm_abi_report.py keeps the same list.
INERT = {
    "smartstrap_subscribe": "the implementation is a stub returning SmartstrapResultNotPresent",
}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--header", required=True, help="generated SDK pebble.h")
    ap.add_argument("--fw", default=os.path.join(os.path.dirname(__file__), "..", "src", "fw"))
    args = ap.parse_args()

    header = open(args.header).read()
    interp = open(os.path.join(args.fw, "process_management", "arm_thumb_interp.c")).read()

    funcs = functions_taking_callbacks(header, callback_carrying_types(header))
    handled = (set(re.findall(r"ARM_CB_ARGS\((\w+)", interp))
               | set(re.findall(r"os_target == \(uint32_t\)\(uintptr_t\)(\w+)", interp))
               | wrapped_at_call_site(args.fw))
    # app_foo_subscribe is the applib name for foo_subscribe
    aliased = {n[4:] for n in handled if n.startswith("app_")}

    missing = sorted(n for n in funcs
                     if n not in handled and n not in aliased and n not in INERT)
    inert = sorted(n for n in funcs if n in INERT)
    print("SDK entry points carrying a callback: %d" % len(funcs))
    print("bridged: %d" % (len(funcs) - len(missing) - len(inert)))
    print("\nUNBRIDGED -- the firmware would call an ARM pointer as native code (%d):"
          % len(missing))
    for name in missing:
        hits, total = funcs[name]
        print("  %-46s callback arg#%s of %d" % (name, ",".join(map(str, hits)), total))
    if inert:
        print("\nNot bridged, and does not need to be (%d):" % len(inert))
        for name in inert:
            print("  %-46s %s" % (name, INERT[name]))


main()
