#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Make the Hardware layer files from Upstream at the pinned commit.

  python tools/port.py fetch            download the Upstream files into .upstream/
  python tools/port.py gen              write the files of src/hw that this tool owns
  python tools/port.py check            fail if a file of src/hw is not what "gen" writes
  python tools/port.py show FILE NAME   print one Upstream function, for example
                                        show hw_atl/hw_atl_b0.c hw_atl_b0_hw_init

The list of files, the parts of Upstream that each file takes, and each change
from Upstream are in tools/port_spec.py. A change is a rule. A rule that does
not match the number of times that it states stops the tool.
"""
import os
import re
import sys
import time
import urllib.error
import urllib.request

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)
OUT = os.path.join(ROOT, "src", "hw")

sys.path.insert(0, TOOLS)
import port_spec as spec  # noqa: E402

CACHE = os.path.join(ROOT, ".upstream", spec.PIN)
RAW = "https://raw.githubusercontent.com/torvalds/linux/%s/%s/%s"


def die(msg):
    sys.stderr.write("port.py: " + msg + "\n")
    sys.exit(1)


class Upstream:
    def __init__(self):
        self._lines = {}
        self._funcs = {}

    def lines(self, path):
        if path not in self._lines:
            local = os.path.join(CACHE, path.replace("/", os.sep))
            if not os.path.exists(local):
                die("no local copy of %s; run: python tools/port.py fetch" % path)
            with open(local, encoding="utf-8", newline="") as f:
                self._lines[path] = f.read().replace("\r\n", "\n").split("\n")
        return self._lines[path]

    def header(self, path):
        """The SPDX line and the first comment block (the copyright lines)."""
        lines = self.lines(path)
        for i in range(1, len(lines)):
            if "*/" in lines[i]:
                return "\n".join(lines[: i + 1])
        die("no header comment in " + path)

    def body_start(self, path):
        return self.header(path).count("\n") + 1

    def funcs(self, path):
        """All function definitions of a file: name -> (first, last), 0-based."""
        if path in self._funcs:
            return self._funcs[path]
        lines = self.lines(path)
        pat = re.compile(r"^[A-Za-z_][\w \t\*]*?\b(\w+)\s*\(")
        found = {}
        i = 0
        while i < len(lines):
            m = pat.match(lines[i])
            if not m or lines[i].startswith(("typedef", "return", "else")):
                i += 1
                continue
            depth = 0
            kind = None
            j = i
            while j < len(lines) and kind is None:
                for ch in lines[j]:
                    if ch == "(":
                        depth += 1
                    elif ch == ")":
                        depth -= 1
                    elif depth == 0 and ch in ";=":
                        kind = "other"
                        break
                    elif depth == 0 and ch == "{":
                        kind = "def"
                        break
                if kind is None:
                    j += 1
            if kind != "def":
                i += 1
                continue
            k = j
            # One Upstream function ends with "};" (hw_atl_llh.c:1032).
            while lines[k] not in ("}", "};"):
                k += 1
            found.setdefault(m.group(1), (i, k))
            i = k + 1
        self._funcs[path] = found
        return found

    def func(self, path, name):
        found = self.funcs(path)
        if name not in found:
            die("no function %s in %s" % (name, path))
        first, last = found[name]
        return first + 1, "\n".join(self.lines(path)[first : last + 1])


def loose(old):
    """A literal that matches with any white space between its words."""
    return r"\s+".join(re.escape(w) for w in old.split())


def apply_rules(name, text, rules):
    for rule in rules:
        kind, old, new, count = rule[0], rule[1], rule[2], rule[3]
        pattern = loose(old) if kind == "lit" else old
        if kind == "lit":
            text, n = re.subn(pattern, lambda _m, new=new: new, text)
        elif kind == "res":
            text, n = re.subn(pattern, new, text, flags=re.M | re.S)
        else:
            text, n = re.subn(pattern, new, text, flags=re.M)
        if n != count:
            die("%s: rule matched %d times, not %d: %r" % (name, n, count, old))
    return text


def prototype(text):
    sig = text[: text.index("{")].rstrip()
    return sig + ";"


def make_parts(up, parts):
    out = []
    for part in parts:
        kind = part[0]
        if kind == "text":
            out.append(part[1].strip("\n"))
        elif kind == "lines":
            _, src, first, last = part
            body = "\n".join(up.lines(src)[first - 1 : last])
            out.append("/* Upstream: %s:%d-%d */\n%s" % (src, first, last, body))
        elif kind == "whole":
            src = part[1]
            first = up.body_start(src)
            lines = up.lines(src)
            last = len(lines)
            while last > first and lines[last - 1] == "":
                last -= 1
            body = "\n".join(lines[first:last]).strip("\n")
            out.append("/* Upstream: %s:%d-%d */\n%s" % (src, first + 1, last, body))
        elif kind == "funcs":
            _, src, names = part
            for name in names.split():
                line, body = up.func(src, name)
                out.append("/* Upstream: %s:%d */\n%s" % (src, line, body))
        elif kind == "protos":
            _, src, names = part
            protos = []
            for name in names.split():
                _line, body = up.func(src, name)
                protos.append(prototype(body))
            out.append("\n".join(protos))
        else:
            die("unknown part kind " + kind)
    return out


def closure(up, src, texts, extra):
    """The functions of src that the texts use, and the ones that those use."""
    found = up.funcs(src)
    lines = up.lines(src)
    words = set(extra.split())
    for text in texts:
        words |= set(re.findall(r"\b[A-Za-z_]\w*\b", text))
    need = set(n for n in found if n in words)
    todo = list(need)
    while todo:
        first, last = found[todo.pop()]
        body = "\n".join(lines[first : last + 1])
        for word in set(re.findall(r"\b[A-Za-z_]\w*\b", body)):
            if word in found and word not in need:
                need.add(word)
                todo.append(word)
    return sorted(need, key=lambda n: found[n][0])


def banner(sources):
    return (
        "/*\n"
        " * Hardware layer of the Port. Made by tools/port.py from Upstream\n"
        " * (torvalds/linux, %s)\n"
        " * at commit %s.\n"
        " * Source: %s\n"
        " *\n"
        " * Do not edit this file. Change tools/port_spec.py, then run\n"
        " * \"python tools/port.py gen\". Each change from Upstream is a rule there.\n"
        " */" % (spec.BASE, spec.PIN, ", ".join(sources))
    )


def generate():
    up = Upstream()
    result = {}
    auto = []
    for entry in spec.FILES:
        if entry.get("auto"):
            auto.append(entry)
            continue
        chunks = make_parts(up, entry["parts"])
        text = "\n\n".join(chunks)
        text = apply_rules(entry["out"], text, entry.get("rules", []))
        result[entry["out"]] = (entry, text)
    for entry in auto:
        src = entry["auto"]
        users = [t for (e, t) in result.values() if e["out"].endswith(".c")]
        names = closure(up, src, users, entry.get("extra", ""))
        kind = "protos" if entry["out"].endswith(".h") else "funcs"
        parts = list(entry.get("before", [])) + [(kind, src, " ".join(names))]
        parts += list(entry.get("after", []))
        text = "\n\n".join(make_parts(up, parts))
        text = apply_rules(entry["out"], text, entry.get("rules", []))
        result[entry["out"]] = (entry, text)
    files = {}
    for out, (entry, text) in result.items():
        sources = entry["sources"].split()
        head = up.header(sources[0])
        if out.endswith(".h") and head.startswith("//"):
            first, rest = head.split("\n", 1)
            head = "/* " + first[3:] + " */\n" + rest
        if out.endswith(".c") and head.startswith("/* SPDX"):
            first, rest = head.split("\n", 1)
            head = "// " + first[3:-3] + "\n" + rest
        files[out] = head + "\n\n" + banner(sources) + "\n\n" + text.rstrip("\n") + "\n"
    return files


def fetch_url(url):
    # The server answers 429 when it gets too many requests: wait, and
    # try again. A file is written only when all of it came.
    wait = 5
    for attempt in range(6):
        try:
            with urllib.request.urlopen(url) as r:
                return r.read()
        except urllib.error.HTTPError as e:
            if e.code not in (429, 500, 502, 503, 504) or attempt == 5:
                raise
        except urllib.error.URLError:
            if attempt == 5:
                raise
        print("wait %d s, then try again: %s" % (wait, url))
        time.sleep(wait)
        wait *= 2


def cmd_fetch():
    for path in spec.UPSTREAM_FILES.split():
        local = os.path.join(CACHE, path.replace("/", os.sep))
        if os.path.exists(local):
            continue
        os.makedirs(os.path.dirname(local), exist_ok=True)
        url = RAW % (spec.PIN, spec.BASE, path)
        data = fetch_url(url)
        with open(local, "wb") as f:
            f.write(data)
        print("fetched", path)


def cmd_gen():
    os.makedirs(OUT, exist_ok=True)
    for out, text in generate().items():
        with open(os.path.join(OUT, out), "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        print("wrote src/hw/%s (%d lines)" % (out, text.count("\n")))


def cmd_check():
    bad = 0
    for out, text in generate().items():
        path = os.path.join(OUT, out)
        have = None
        if os.path.exists(path):
            with open(path, encoding="utf-8", newline="") as f:
                have = f.read().replace("\r\n", "\n")
        if have != text:
            print("DIFFERENT: src/hw/" + out)
            bad += 1
    if bad:
        die("%d file(s) are not what the rules make" % bad)
    print("check: all %d files are what the rules make" % len(spec.FILES))


def cmd_show(path, name):
    line, body = Upstream().func(path, name)
    print("/* Upstream: %s:%d */" % (path, line))
    print(body)


def main(argv):
    if len(argv) == 2 and argv[1] == "fetch":
        cmd_fetch()
    elif len(argv) == 2 and argv[1] == "gen":
        cmd_gen()
    elif len(argv) == 2 and argv[1] == "check":
        cmd_check()
    elif len(argv) >= 4 and argv[1] == "show":
        for name in argv[3:]:
            cmd_show(argv[2], name)
    else:
        sys.stdout.write(__doc__)
        sys.exit(2)


if __name__ == "__main__":
    main(sys.argv)
