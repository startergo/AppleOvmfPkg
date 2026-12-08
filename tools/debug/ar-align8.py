#!/usr/bin/env python3
"""ar-align8: check/fix 8-byte alignment of Mach-O members inside BSD-format static archives.

Apple's ld-prime (Xcode 26.x) refuses to link an archive whose 64-bit Mach-O members do not
start on an 8-byte boundary: "ld: 64-bit mach-o member 'x.o' not 8-byte aligned in 'lib.a'".
cctools/GNU `ar` on macOS only pads members to 2 bytes, so the archive layout produced for a
big build depends on the member sizes and can hit this error (it did for the QEMU build in
../qemu-smp2s/build; the December build of the same tree linked fine).

The fix keeps the archive format-conformant: every object member is rewritten with a BSD
extended name header "#1/N" whose name field length N is chosen so that the member's data
offset is a multiple of 8 (N must only be >= strlen(name)+1 and is conventionally a multiple
of 4). Nothing is inserted between members, the symbol table (__.SYMDEF) is kept first and
unchanged (it refers to members by index), so `ar -t`, `nm` and ld all keep working.

Usage:
  ar-align8.py [--fix] <archive>...     (default: check only, exit 1 if misaligned)
"""
import os
import sys

MAGIC = b"!<arch>\n"
HDR = 60


def parse(d):
    if d[:8] != MAGIC:
        raise ValueError("not a BSD/GNU ar archive (bad magic)")
    off = 8
    members = []
    while off + HDR <= len(d):
        hdr = d[off:off + HDR]
        name = hdr[0:16]
        size = int(hdr[48:58].decode('ascii').strip())
        fmag = hdr[58:60]
        if fmag != b"`\n":
            raise ValueError("bad member header magic at offset %d" % off)
        if name.startswith(b"#1/"):
            n = int(name[3:].decode('ascii').strip('\x00 '))
            raw = d[off + HDR:off + HDR + n]
            mname = raw.split(b"\x00", 1)[0].decode('ascii')
            data = d[off + HDR + n:off + HDR + size]
            dataoff = off + HDR + n
        else:
            mname = name.rstrip(b" ").decode('ascii')
            data = d[off + HDR:off + HDR + size]
            dataoff = off + HDR
        members.append(dict(hdr=hdr, name=mname, data=data, dataoff=dataoff,
                            long=name.startswith(b"#1/")))
        off += HDR + size + (size & 1)
    return members


def is_macho(data):
    return len(data) >= 4 and data[:4] in (b"\xcf\xfa\xed\xfe", b"\xce\xfa\xed\xfe",
                                           b"\xca\xfe\xba\xbe", b"\xfe\xed\xfa\xcf")


def check(path):
    with open(path, 'rb') as f:
        d = f.read()
    members = parse(d)
    bad = [m for m in members if is_macho(m['data']) and m['dataoff'] % 8]
    return members, bad


def fix(path):
    with open(path, 'rb') as f:
        d = f.read()
    members = parse(d)
    out = bytearray(MAGIC)
    fixed = 0
    for m in members:
        pos = len(out)
        hdr = bytearray(m['hdr'])
        if m['long'] or is_macho(m['data']):
            name = m['name'].encode('ascii')
            nmin = (len(name) + 1 + 3) & ~3
            want = (-(pos + HDR)) % 8
            n = nmin + ((want - nmin) % 8)
            size = n + len(m['data'])
            hdr[0:16] = ("#1/%d" % n).encode('ascii').ljust(16, b' ')
            hdr[48:58] = ("%d" % size).encode('ascii').ljust(10, b' ')
            out += hdr
            out += name.ljust(n, b"\x00")
            out += m['data']
            if size & 1:
                out += b"\n"
            if m['dataoff'] % 8:
                fixed += 1
        else:
            # symbol table / non-object member: copied verbatim
            out += hdr
            out += m['data']
            if len(m['data']) & 1:
                out += b"\n"
    tmp = path + ".align8.tmp"
    with open(tmp, 'wb') as f:
        f.write(out)
    os.replace(tmp, path)
    return fixed


def main(argv):
    do_fix = False
    if argv and argv[0] == '--fix':
        do_fix = True
        argv = argv[1:]
    rc = 0
    for p in argv:
        try:
            if do_fix:
                n = fix(p)
                members, bad = check(p)
                print("%s: realigned %d member(s), still misaligned %d" % (p, n, len(bad)))
                rc |= 1 if bad else 0
            else:
                members, bad = check(p)
                print("%s: %d members, %d misaligned Mach-O member(s)%s" % (
                    p, len(members), len(bad), " -> " + ", ".join(m['name'] for m in bad[:4]) if bad else ""))
                rc |= 1 if bad else 0
        except (ValueError, OSError) as e:
            print("%s: %s" % (p, e))
            rc = 2
    return rc


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
