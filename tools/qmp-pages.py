#!/usr/bin/env python3
"""QMP helper (debug only): read guest VIRTUAL memory of the running gate guest by walking the
x86-64 4-level page tables of a CPU, and decode a few XNU 10.8 kernel symbols.

Usage (while tools/run-guest.sh is running, run/qmp.sock exists):
  qmp-pages.py reg                  print CR0/CR3/CR4/EFER + RIP of cpu 0 and 1
  qmp-pages.py phys 0xPA N           dump N bytes of physical memory
  qmp-pages.py virt 0xVA N [CPU]     dump N bytes at virtual address (page walk using CPU's CR3)
  qmp-pages.py xnu [CPU]             decode XNU 10.8 symbols (serialmode, disable_serial_output,
                                     cons_ops_index, PE_state.bootArgs->CommandLine, ...)
  qmp-pages.py kaddr 0xVA [CPU]      translate and print the physical address of VA
"""
import re
import socket
import struct
import sys

CPU = 0


def qmp():
    s = socket.socket(socket.AF_UNIX)
    s.connect("run/qmp.sock")
    f = s.makefile("rw")
    f.readline()
    f.write('{"execute":"qmp_capabilities"}\n')
    f.flush()
    f.readline()

    def hmp(c):
        f.write('{"execute":"human-monitor-command","arguments":{"command-line":%s}}\n'
                % __import__("json").dumps(c))
        f.flush()
        while True:
            r = f.readline()
            if '"return"' in r or '"error"' in r:
                break
        d = __import__("json").loads(r)
        if "error" in d:
            raise RuntimeError(d["error"])
        return d["return"]

    return s, hmp


S, HMP = qmp()


def select(cpu):
    HMP("cpu %d" % cpu)


def regs(cpu=0):
    select(cpu)
    r = HMP("info registers")
    out = {}
    for k in ("RIP", "RSP", "RAX", "CR0", "CR2", "CR3", "CR4", "EFER"):
        m = re.search(r"%s=([0-9a-f]+)" % k, r)
        if m:
            out[k] = int(m.group(1), 16)
    m = re.search(r"EFER=([0-9a-f]+)", r)
    if m:
        out["EFER"] = int(m.group(1), 16)
    return out


def phys(addr, n):
    """Read physical memory; HMP 'x' prints 64-bit words. Use xp (physical)."""
    b = b""
    words = (n + 7) // 8
    out = HMP("xp/%dgx 0x%x" % (words, addr))
    for v in re.findall(r"0x([0-9a-f]{16})", out):
        b += int(v, 16).to_bytes(8, "little")
    return b[:n]


def pt_walk(va, cr3, level_size=9):
    """4-level walk; returns PA or None (assumes 4K pages, no 1G/2M special casing except large bit)."""
    def entry(base, idx):
        e = phys(base + idx * 8, 8)
        return struct.unpack("<Q", e)[0]

    pml4 = cr3 & ~0xFFF
    i4 = (va >> 39) & 0x1FF
    i3 = (va >> 30) & 0x1FF
    i2 = (va >> 21) & 0x1FF
    i1 = (va >> 12) & 0x1FF
    e4 = entry(pml4, i4)
    if not e4 & 1:
        return None
    e3 = entry(e4 & ~0xFFF, i3)
    if not e3 & 1:
        return None
    if e3 & 0x80:
        return (e3 & ((1 << 40) - 0x200000)) | (va & 0x1FFFFF)
    e2 = entry(e3 & ~0xFFF, i2)
    if not e2 & 1:
        return None
    if e2 & 0x80:
        return (e2 & ((1 << 40) - 0x200000)) | (va & 0x1FFFFF)
    e1 = entry(e2 & ~0xFFF, i1)
    if not e1 & 1:
        return None
    return (e1 & ~0xFFF) | (va & 0xFFF)


def virt(va, n, cpu=0):
    r = regs(cpu)
    cr3 = r["CR3"]
    out = b""
    while n > 0:
        pa = pt_walk(va, cr3)
        if pa is None:
            raise RuntimeError("VA 0x%x not mapped (cpu %d cr3 0x%x)" % (va, cpu, cr3))
        chunk = min(n, 0x1000 - (va & 0xFFF))
        out += phys(pa, chunk)
        va += chunk
        n -= chunk
    return out


def cstr(b):
    return b.split(b"\x00")[0].decode("latin1")


# XNU 10.8.0 x86_64 mach_kernel (10.6.8), from `nm -arch x86_64 /tmp/mach_kernel`
SYM = {
    "serialmode": 0xffffff800087de08,
    "disableConsoleOutput": 0xffffff8000898380,
    "PE_state": 0xffffff8000899fe0,
    "version": 0xffffff80005ccb08,
    "version_variant": 0xffffff80005ccb08 + 0x60,
    "kern_bootargs": 0xffffff800085cf00,
    "cons_ops_index": 0xffffff8000844aa4,
    "disable_serial_output": 0xffffff800086d474,
    "debug_mode": 0xffffff8000823230,
    "disable_debug_output": 0xffffff8000823234,
}


def u32(name, cpu):
    return struct.unpack("<I", virt(SYM[name], 4, cpu))[0]


def xnu(cpu=0):
    r = regs(cpu)
    print("cpu%d RIP=0x%x CR3=0x%x EFER=0x%x" % (cpu, r["RIP"], r["CR3"], r.get("EFER", 0)))
    sm = struct.unpack("<I", virt(SYM["serialmode"], 4, cpu))[0]
    dco = struct.unpack("<I", virt(SYM["disableConsoleOutput"], 4, cpu))[0]
    print("serialmode = 0x%x   disableConsoleOutput = 0x%x" % (sm, dco))
    print("disable_serial_output = %d   debug_mode = %d   disable_debug_output = %d"
          % (u32("disable_serial_output", cpu), u32("debug_mode", cpu), u32("disable_debug_output", cpu)))
    print("cons_ops_index = %d  (0=serial 1=video)" % u32("cons_ops_index", cpu))
    v = virt(SYM["version"], 64, cpu)
    print("version_variant = %r" % cstr(v))
    pe = virt(SYM["PE_state"], 64, cpu)
    print("PE_state raw:", pe.hex())
    # PE_state_t: boolean_t initialized; PE_Video video; void *deviceTreeHead; void *bootArgs; void *fakePPCBootArgs
    # Find bootArgs pointer: the qwords after the video struct; print all qwords and try each as a boot_args ptr.
    qs = struct.unpack("<16Q", virt(SYM["PE_state"], 128, cpu))
    print("PE_state qwords:", ["0x%x" % q for q in qs])
    for q in qs:
        if 0xffffff8000200000 <= q < 0xffffff8001000000 or 0x1000 <= q < 0x100000000:
            try:
                ba = virt(q, 0x420, cpu)
            except RuntimeError:
                continue
            rev, ver = struct.unpack("<HH", ba[:4])
            cmd = cstr(ba[4:4 + 1024])
            if rev in (1, 2) and ver in (1, 2, 3, 4, 5, 6) and cmd.isprintable() and len(cmd) < 1023:
                print("boot_args @0x%x rev=%d ver=%d" % (q, rev, ver))
                print("CommandLine = %r" % cmd)
                break
    try:
        kba = virt(SYM["kern_bootargs"], 64, cpu)
        print("sysctl kern.bootargs slot = %r" % cstr(kba))
    except RuntimeError as e:
        print("kern_bootargs:", e)


def main():
    global CPU
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    mode = sys.argv[1]
    if mode == "reg":
        for c in (0, 1):
            r = regs(c)
            print("cpu%d " % c + " ".join("%s=0x%x" % kv for kv in r.items()))
    elif mode == "phys":
        d = phys(int(sys.argv[2], 0), int(sys.argv[3], 0))
        print(hexdump(d, int(sys.argv[2], 0)))
    elif mode == "kaddr":
        r = regs(CPU)
        pa = pt_walk(int(sys.argv[2], 0), r["CR3"])
        print("PA = 0x%x" % pa if pa is not None else "unmapped")
    elif mode == "virt":
        d = virt(int(sys.argv[2], 0), int(sys.argv[3], 0), int(sys.argv[4]) if len(sys.argv) > 4 else 0)
        print(hexdump(d, int(sys.argv[2], 0)))
        print("string: %r" % cstr(d))
    elif mode == "xnu":
        xnu(int(sys.argv[2]) if len(sys.argv) > 2 else 0)
    else:
        print(__doc__)
        return 2
    return 0


def hexdump(b, base):
    out = []
    for i in range(0, len(b), 16):
        chunk = b[i:i + 16]
        out.append("%016x  %s  |%s|" % (base + i, " ".join("%02x" % c for c in chunk),
                                     "".join(chr(c) if 32 <= c < 127 else "." for c in chunk)))
    return "\n".join(out)


if __name__ == "__main__":
    sys.exit(main())
