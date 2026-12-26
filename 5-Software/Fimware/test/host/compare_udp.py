#!/usr/bin/env python3
"""Compare the UDP replies of the 1.0.1 and 1.1.0 protocol code (udp_main.c).

Each case prints "@NNN" and then zero or more "#NNN bcast=B len=L <payload>"
lines. Replies must be byte-identical except for the changes that 1.1.0 makes
on purpose; those are normalised first and listed:
  - "fw" (and "build") strings: the version number;
  - status: the new "usb" block (one flat object at the end);
  - selftest: the new "usb" test (bit 8);
  - "stream": unknown_cmd in 1.0.1, not_supported in 1.1.0 (USB-only command).
Exit status 1 on any other difference.
"""
import re
import sys


def load(path):
    cases = {}
    cur = None
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\n")
            if line.startswith("@"):
                cur = int(line[1:])
                cases[cur] = []
            elif line.startswith("#"):
                m = re.match(r"#(\d+) bcast=(\d) len=(\d+) (.*)$", line)
                if not m:
                    raise SystemExit(f"{path}: bad line {line!r}")
                payload = m.group(4)
                if len(payload.encode()) != int(m.group(3)):
                    raise SystemExit(f"{path}: case {cur}: len field {m.group(3)} != {len(payload)}")
                cases[cur].append((int(m.group(2)), payload))
            elif line.startswith("UDP-EVENT"):
                cases.setdefault(cur, []).append((9, line))
    return cases


def norm(p, notes):
    q = re.sub(r'"fw":"[^"]*"', '"fw":"*"', p)
    q = re.sub(r'"build":"[^"]*"', '"build":"*"', q)
    if q != p:
        notes.add("fw/build version string")
    r = re.sub(r',"usb":\{[^{}]*\}', "", q)
    if r != q:
        notes.add('status "usb" block (new)')
    s = re.sub(r',\{"name":"usb","bit":8,[^{}]*\}', "", r)
    if s != r:
        notes.add('selftest "usb" item, bit 8 (new)')
    return s


def main():
    old = load(sys.argv[1])
    new = load(sys.argv[2])
    bad = 0
    expected = 0
    for k in sorted(set(old) | set(new)):
        a = old.get(k, [])
        b = new.get(k, [])
        notes = set()
        na = [(bc, norm(p, set())) for bc, p in a]
        nb = [(bc, norm(p, notes)) for bc, p in b]
        if a == b:
            status = "identical"
        elif na == nb:
            status = "same after: " + "; ".join(sorted(notes))
            expected += 1
        elif (len(a) == 1 and len(b) == 1 and '"cmd":"stream","ok":false,"err":"unknown_cmd"' in a[0][1]
              and '"cmd":"stream","ok":false,"err":"not_supported"' in b[0][1]):
            status = 'expected: "stream" unknown_cmd -> not_supported (USB only)'
            expected += 1
        else:
            status = "DIFFERENT"
            bad += 1
        print(f"case {k:3d}: {len(a)} reply(ies) | {status}")
        if status == "DIFFERENT":
            print("   old:", a)
            print("   new:", b)
    total = len(set(old) | set(new))
    print(f"{total} cases: {total - expected - bad} identical, {expected} expected differences, {bad} unexpected")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
