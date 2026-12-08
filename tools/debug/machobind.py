#!/usr/bin/env python3
"""Minimal LC_DYLD_INFO(_ONLY) bind/weak-bind parser: prints "segname vmaddr symbol" for every bind.

usage: machobind.py <mach-o 64>   (host tool for the static kext analysis; read-only)
"""
import struct
import sys


def uleb(buf, i):
    r = 0
    s = 0
    while True:
        b = buf[i]
        i += 1
        r |= (b & 0x7F) << s
        if not b & 0x80:
            return r, i
        s += 7


def sleb(buf, i):
    r = 0
    s = 0
    while True:
        b = buf[i]
        i += 1
        r |= (b & 0x7F) << s
        s += 7
        if not b & 0x80:
            if b & 0x40:
                r -= 1 << s
            return r, i


def cstr(buf, i):
    e = buf.index(b"\0", i)
    return buf[i:e].decode(), e + 1


def main(path):
    b = open(path, "rb").read()
    magic, cputype, cpusub, filetype, ncmds, sizeofcmds, flags, _ = struct.unpack_from("<IiiIIIII", b, 0)
    assert magic == 0xFEEDFACF, hex(magic)
    off = 32
    segs = []           # (name, vmaddr, vmsize, fileoff, initprot)
    sects = []          # (segname, sectname, addr, size, reserved1, type)
    symtab = None
    dyld = None
    dysym = None
    for _ in range(ncmds):
        cmd, size = struct.unpack_from("<II", b, off)
        if cmd == 0x19:  # LC_SEGMENT_64
            name = b[off + 8:off + 24].rstrip(b"\0").decode()
            vmaddr, vmsize, fileoff, filesize, maxprot, initprot = struct.unpack_from("<QQQQii", b, off + 24)
            segs.append((name, vmaddr, vmsize, fileoff, initprot))
            nsects = struct.unpack_from("<I", b, off + 64)[0]
            so = off + 72
            for _ in range(nsects):
                sname = b[so:so + 16].rstrip(b"\0").decode()
                saddr, ssize = struct.unpack_from("<QQ", b, so + 32)
                soff, salign, sres1, sres2 = struct.unpack_from("<IIII", b, so + 48)
                flags_type = sres2 & 0xFF  # not used; type is in flags low byte
                sflags = struct.unpack_from("<I", b, so + 64)[0]
                sects.append((name, sname, saddr, ssize, sres1, sflags & 0xFF, sres2))
                so += 80
        elif cmd == 0x2:  # LC_SYMTAB
            symoff, nsyms, stroff, strsize = struct.unpack_from("<IIII", b, off + 8)
            symtab = (symoff, nsyms, stroff)
        elif cmd in (0x22, 0x80000022):  # LC_DYLD_INFO / LC_DYLD_INFO_ONLY
            rebase_off, rebase_size, bind_off, bind_size, weak_off, weak_size, lazy_off, lazy_size = struct.unpack_from("<8I", b, off + 8)
            dyld = (rebase_off, rebase_size, bind_off, bind_size, weak_off, weak_size, lazy_off, lazy_size)
        elif cmd == 0xB:  # LC_DYSYMTAB (classic binding)
            f = struct.unpack_from("<18I", b, off + 8)
            dysym = dict(indirectsymoff=f[12], nindirect=f[13], extreloff=f[14], nextrel=f[15], locreloff=f[16], nlocrel=f[17])
        off += size
    symoff, nsyms, stroff = symtab
    names = []
    for i in range(nsyms):
        strx, typ, sect, desc, val = struct.unpack_from("<IBBHQ", b, symoff + 16 * i)
        names.append(cstr(b, stroff + strx)[0])
    seg_of = lambda a: next((s[0] for s in segs if s[1] <= a < s[1] + s[2]), "?")

    def run(label, off, size):
        i = off
        end = off + size
        dylib = "self"
        sym = "?"
        typ = 1
        addend = 0
        addr = 0
        seg = 0
        while i < end:
            op = b[i]
            i += 1
            imm = op & 0x0F
            o = op & 0xF0
            if o == 0x00:
                break
            elif o == 0x10:
                dylib = "#%d" % imm
            elif o == 0x20:
                v, i = uleb(b, i)
                dylib = "#%d" % v
            elif o == 0x30:
                sym, i = cstr(b, i)
                if imm & 8:
                    _, i = uleb(b, i)  # ordinal
                if imm & 4:
                    _, i = uleb(b, i)
                if imm & 2:
                    _, i = sleb(b, i)
            elif o == 0x40:
                typ = imm
            elif o == 0x50:
                addend, i = sleb(b, i)
            elif o == 0x60:
                seg = imm
                v, i = uleb(b, i)
                addr = segs[seg][1] + v
            elif o == 0x70:
                v, i = uleb(b, i)
                addr += v
            elif o == 0x80:
                print("%-10s %-12s 0x%06x  %s%s" % (label, seg_of(addr), addr, sym, (" + %d" % addend) if addend else ""))
            elif o == 0x90:
                v, i = uleb(b, i)
                print("%-10s %-12s 0x%06x  %s%s" % (label, seg_of(addr), addr, sym, (" + %d" % addend) if addend else ""))
                addr += v + 8
            elif o == 0xA0:
                print("%-10s %-12s 0x%06x  %s%s" % (label, seg_of(addr), addr, sym, (" + %d" % addend) if addend else ""))
                addr += imm * 8 + 8
            elif o == 0xC0:
                count, i = uleb(b, i)
                skip, i = uleb(b, i)
                for _ in range(count):
                    print("%-10s %-12s 0x%06x  %s%s" % (label, seg_of(addr), addr, sym, (" + %d" % addend) if addend else ""))
                    addr += skip + 8
            else:
                print("unhandled opcode 0x%02x at %d" % (op, i - 1), file=sys.stderr)
                return
    if dyld:
        rebase_off, rebase_size, bind_off, bind_size, weak_off, weak_size, lazy_off, lazy_size = dyld
        run("bind", bind_off, bind_size)
        run("weak", weak_off, weak_size)
        run("lazy", lazy_off, lazy_size)
    if dysym:
        # classic: pointer sections (S_SYMBOL_STUBS=0x8, S_LAZY_SYMBOL_PTRS=0x7, S_NONLAZY_SYMBOL_PTRS=0x6,
        # S_LAZY_DYLIB_SYMBOL_PTRS=0x10) list their symbols via the indirect symbol table at reserved1.
        itab = dysym["indirectsymoff"]
        for segname, sname, saddr, ssize, res1, styp, sres2 in sects:
            stride = 8 if styp != 0x8 else sres2
            if styp not in (0x6, 0x7, 0x10, 0x8) or stride == 0:
                continue
            n = ssize // stride
            label = {0x6: "nonlazy", 0x7: "lazy", 0x10: "lazy_dylib", 0x8: "stub"}[styp]
            for k in range(n):
                isym = struct.unpack_from("<I", b, itab + 4 * (res1 + k))[0]
                if isym == 0x80000000:
                    continue
                strx = struct.unpack_from("<I", b, symoff + 16 * isym)[0]
                nm = cstr(b, stroff + strx)[0]
                print("%-10s %-12s 0x%06x  %s" % (label, segname, saddr + k * stride, nm))
        # external relocation entries of pointer type (X86_64_RELOC_GOT) also mark bound slots in __DATA
        for k in range(dysym["nextrel"]):
            raddr, rinfo = struct.unpack_from("<II", b, dysym["extreloff"] + 8 * k)
            if rinfo & 0x80000000:  # external
                isym = rinfo & 0xFFFFFF
                rtyp = (rinfo >> 24) & 0xF
                strx = struct.unpack_from("<I", b, symoff + 16 * isym)[0]
                nm = cstr(b, stroff + strx)[0]
                print("%-10s %-12s 0x%06x  %s (reloc type %d)" % ("extreloc", seg_of(raddr), raddr, nm, rtyp))

if __name__ == "__main__":
    main(sys.argv[1])
