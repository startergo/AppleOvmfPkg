#!/usr/bin/env python3
"""Read C strings / disassemble a symbol from a thin x86_64 Mach-O kernel.

usage: macho-str.py <thin mach-o> <hex vmaddr> [n]
       macho-str.py <thin mach-o> sym <symbol>   -> vmaddr
Maps vmaddr -> file offset via LC_SEGMENT_64; falls back to a scan of cstrings.
"""
import sys, struct

def segments(data):
    magic, cputype, cpusub, filetype, ncmds, sizeofcmds, flags, _ = struct.unpack_from('<8I', data, 0)
    off = 32
    for _ in range(ncmds):
        cmd, size = struct.unpack_from('<II', data, off)
        if cmd == 0x19:  # LC_SEGMENT_64
            name = data[off+8:off+24].rstrip(b'\0').decode()
            vmaddr, vmsize, fileoff, filesize = struct.unpack_from('<4Q', data, off+24)
            yield name, vmaddr, vmsize, fileoff, filesize
        off += size

def main():
    path = sys.argv[1]
    data = open(path, 'rb').read()
    segs = list(segments(data))
    if sys.argv[2] == 'sym':
        # symbol table: LC_SYMTAB
        magic, _, _, _, ncmds, _, _, _ = struct.unpack_from('<8I', data, 0)
        off = 32
        symoff = nsyms = stroff = strsize = None
        for _ in range(ncmds):
            cmd, size = struct.unpack_from('<II', data, off)
            if cmd == 0x2:
                symoff, nsyms, stroff, strsize = struct.unpack_from('<4I', data, off+8)
            off += size
        want = sys.argv[3]
        for i in range(nsyms):
            strx, ntype, nsect, ndesc, value = struct.unpack_from('<IBBHQ', data, symoff + 16*i)
            end = data.index(b'\0', stroff + strx)
            name = data[stroff+strx:end].decode()
            if name == want:
                print(hex(value))
                return
        sys.exit('symbol not found')
    addr = int(sys.argv[2], 16)
    n = int(sys.argv[3]) if len(sys.argv) > 3 else 1
    for _ in range(n):
        for name, vmaddr, vmsize, fileoff, filesize in segs:
            if vmaddr <= addr < vmaddr + vmsize:
                fo = fileoff + (addr - vmaddr)
                end = data.index(b'\0', fo)
                s = data[fo:end]
                print('%#x: %r' % (addr, s))
                addr = vmaddr + (end + 1 - fileoff)
                break
        else:
            sys.exit('address not mapped')

main()
