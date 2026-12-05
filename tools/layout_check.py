#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Prove that the firmware structures of the Port have the Linux layout.

  python tools/layout_check.py [path of clang]

The adapter firmware reads and writes the structures of hw_atl_utils.h and
hw_atl2_utils.h, so each member must be at the same bit in the Port as in
Upstream on Linux. This tool asks clang for the layout of each structure:

  - of the Upstream headers, for the targets aarch64-linux-gnu and
    x86_64-linux-gnu
  - of the headers of src/hw, for the targets aarch64-pc-windows-msvc and
    x86_64-pc-windows-msvc

and fails if a member has a different position or a structure has a
different size. It also fails if a number in an AQ_STATIC_ASSERT line of
src/hw is not the number of the Linux layout. The Microsoft compiler
checks those lines when it builds the driver.

Run "python tools/port.py fetch" first.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)
SRC_HW = os.path.join(ROOT, "src", "hw")

sys.path.insert(0, TOOLS)
import port_spec as spec  # noqa: E402

UP = os.path.join(ROOT, ".upstream", spec.PIN)
HEADERS = [("hw_atl", "hw_atl_utils.h"), ("hw_atl2", "hw_atl2_utils.h")]
PAIRS = [("aarch64-linux-gnu", "aarch64-pc-windows-msvc"),
         ("x86_64-linux-gnu", "x86_64-pc-windows-msvc")]

# Only the names that the two headers need to define their structures.
STUB = """
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef signed char s8;
typedef short s16;
typedef int s32;
typedef long long s64;
typedef u16 __le16;
typedef u32 __le32;
typedef u64 __le64;
typedef u32 __be32;
typedef _Bool bool;
#ifdef LAYOUT_LINUX
#define __packed __attribute__((packed))
#endif
#define BIT(nr) (1U << (nr))
#define ETH_ALEN 6
"""


def die(msg):
    sys.stderr.write("layout_check.py: " + msg + "\n")
    sys.exit(1)


def dump(clang, target, defines, includes, source):
    cmd = [clang, "--target=" + target, "-fsyntax-only", "-w", "-std=gnu11",
           "-Xclang", "-fdump-record-layouts"]
    cmd += ["-D" + d for d in defines]
    cmd += ["-I" + i for i in includes]
    cmd.append(source)
    run = subprocess.run(cmd, capture_output=True, text=True)
    if run.returncode != 0:
        sys.stderr.write(run.stderr[-4000:])
        die("clang failed for the target " + target)
    return run.stdout


def parse(text):
    """Record name -> its size and the list of (position, depth, member)."""
    records = {}
    name = None
    for line in text.splitlines():
        m = re.match(r"^\s*([\d:\-]+)\s*\|\s(\s*)(.*)$", line)
        if m:
            where, indent, what = m.group(1), m.group(2), m.group(3).strip()
            if name is None:
                name = what
                records[name] = {"fields": [], "size": None}
            else:
                # An unnamed member has the path of its file in its name.
                what = re.sub(r"\((unnamed|anonymous) [^)]*\)", "(unnamed)", what)
                records[name]["fields"].append((where, len(indent), what))
            continue
        m = re.match(r"^\s*\|\s*\[sizeof=(\d+)", line)
        if m and name is not None:
            records[name]["size"] = int(m.group(1))
            name = None
    return records


def names_of(path):
    with open(path, encoding="utf-8") as f:
        text = f.read()
    found = re.findall(r"^(struct|union)\s+(?:__packed\s+)?(\w+)\s*\{", text, re.M)
    return ["%s %s" % pair for pair in found]


def member_offset(record, member):
    for where, depth, what in record["fields"]:
        if depth == 2 and ":" not in where and what.split()[-1] == member:
            return int(where)
    return None


def check_asserts(linux):
    """Each number in an AQ_STATIC_ASSERT line must be the Linux number."""
    count = 0
    bad = 0
    pat = re.compile(r"AQ_STATIC_ASSERT\((sizeof|offsetof)\(struct (\w+)"
                     r"(?:, (\w+))?\) == (\d+)\);")
    for name in sorted(os.listdir(SRC_HW)):
        if not name.endswith(".c"):
            continue
        with open(os.path.join(SRC_HW, name), encoding="utf-8") as f:
            text = f.read()
        for kind, struct, member, number in pat.findall(text):
            count += 1
            record = linux.get("struct " + struct)
            if record is None:
                have = None
            elif kind == "sizeof":
                have = record["size"]
            else:
                have = member_offset(record, member)
            if have != int(number):
                bad += 1
                print("WRONG NUMBER in %s: %s(struct %s%s) is %s on Linux, "
                      "not %s" % (name, kind, struct,
                                  ", " + member if member else "", have, number))
    return count, bad


def main():
    clang = sys.argv[1] if len(sys.argv) > 1 else shutil.which("clang")
    if not clang:
        die("clang was not found; give its path as the argument")

    wanted = []
    for folder, header in HEADERS:
        path = os.path.join(UP, folder, header)
        if not os.path.exists(path):
            die("no local copy of %s; run: python tools/port.py fetch" % header)
        wanted += names_of(path)

    bad = 0
    with tempfile.TemporaryDirectory() as work:
        stub = os.path.join(work, "stub")
        port = os.path.join(work, "port")
        os.makedirs(stub)
        os.makedirs(port)
        # The two headers include only aq_hw.h; give them the small one.
        with open(os.path.join(stub, "aq_hw.h"), "w", encoding="utf-8") as f:
            f.write(STUB)
        # Copies, so that the aq_hw.h of src/hw is not in their folder.
        for _folder, header in HEADERS:
            shutil.copy(os.path.join(SRC_HW, header), os.path.join(port, header))
        source = os.path.join(work, "layout.c")
        with open(source, "w", encoding="utf-8") as f:
            f.write('#include "aq_hw.h"\n')
            for _folder, header in HEADERS:
                f.write('#include "%s"\n' % header)
            # clang gives the layout of a structure only when it is in use.
            for index, name in enumerate(wanted):
                f.write("unsigned long long aq_size_%d = sizeof(%s);\n"
                        % (index, name))

        for linux_target, windows_target in PAIRS:
            up_dirs = [stub] + [os.path.join(UP, folder) for folder, _h in HEADERS]
            linux = parse(dump(clang, linux_target, ["LAYOUT_LINUX"], up_dirs,
                               source))
            windows = parse(dump(clang, windows_target, [], [stub, port], source))
            different = 0
            bits = 0
            for name in wanted:
                a, b = linux.get(name), windows.get(name)
                if a is None or b is None:
                    different += 1
                    print("NO LAYOUT for %s (%s)" % (name, linux_target))
                    continue
                bits += sum(1 for field in a["fields"] if ":" in field[0])
                if a["size"] == b["size"] and a["fields"] == b["fields"]:
                    continue
                different += 1
                print("DIFFERENT: %s, size %s on Linux and %s in the Port"
                      % (name, a["size"], b["size"]))
                for fa, fb in zip(a["fields"], b["fields"]):
                    if fa != fb:
                        print("   Linux:", fa)
                        print("   Port: ", fb)
                        break
            count, wrong = check_asserts(linux)
            print("%s and %s: %d structures, %d bit-fields, %d different; "
                  "%d AQ_STATIC_ASSERT numbers, %d wrong"
                  % (linux_target, windows_target, len(wanted), bits,
                     different, count, wrong))
            bad += different + wrong

    if bad:
        die("the layout of the Port is not the Linux layout")


if __name__ == "__main__":
    main()
