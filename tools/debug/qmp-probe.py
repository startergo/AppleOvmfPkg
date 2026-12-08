#!/usr/bin/env python3
"""Attach to the QMP socket of a running guest (tools/run-guest.sh) and dump, for
every virtual CPU, the register state, the code at RIP and the top of the stack.

Usage: tools/qmp-probe.py [SOCK] [--cpu N] [--str ADDR [LEN]] [--x ADDR FMT]
  --cpu N     only dump cpu N
  --str A L   print L bytes at guest virtual address A as text (kernel page
              tables of the currently selected CPU must map it)
  --x A F     raw HMP examine, e.g. --x 0x1000 32gx
Only uses HMP pass-through ("human-monitor-command"), so nothing in the guest
is modified.  Read-only diagnostic helper; it disconnects when done and leaves
the guest running.
"""
import json
import re
import socket
import sys

SOCK = "run/qmp.sock"

# xnu 10.8.0 (Mac OS X 10.6.8) x86_64 link-time symbols, slide 0 (no KASLR).
XNU_DEBUG_BUF = "0xffffff8000870a60"  # char *debug_buf
XNU_DEBUG_BUF_PTR = "0xffffff8000823260"  # char *debug_buf_ptr


class Qmp:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.connect(path)
        self.s.settimeout(30)
        self.f = self.s.makefile("rw")
        self.f.readline()  # greeting
        self.cmd({"execute": "qmp_capabilities"})

    def cmd(self, obj):
        self.f.write(json.dumps(obj) + "\n")
        self.f.flush()
        while True:
            line = self.f.readline()
            if not line:
                raise SystemExit("qmp: connection closed")
            r = json.loads(line)
            if "return" in line or "error" in line:
                if "error" in r:
                    return "ERROR: %s" % r["error"]
                return r["return"]

    def hmp(self, cmdline):
        return self.cmd({"execute": "human-monitor-command",
                         "arguments": {"command-line": cmdline}})

    def close(self):
        self.s.close()


def read_u64(q, addr):
    """Read one 64-bit word at a virtual address, None if unmapped."""
    out = q.hmp("x/1gx %s" % addr)
    m = re.search(r"0x([0-9a-f]{16})\s*$", out.strip())
    return int(m.group(1), 16) if m else None


def read_text(q, addr, length):
    """Read `length` bytes with the HMP 'c' format and return printable text."""
    out = q.hmp("x/%dcb 0x%x" % (length, addr))
    if out.startswith("ERROR") or "Cannot access memory" in out:
        return None
    data = bytearray()
    for line in out.splitlines()[1:]:
        for m in re.finditer(r"0x([0-9a-f]{2})\s", line):
            data.append(int(m.group(1), 16))
    return "".join(chr(b) if 32 <= b < 127 or b in (10, 13, 9) else "." for b in data)


def dump_cpu(q, idx):
    q.hmp("cpu %d" % idx)
    regs = q.hmp("info registers")
    print("\n== cpu %d info registers\n%s" % (idx, regs.strip()))
    m = re.search(r"RIP=([0-9a-f]+)", regs)
    if m:
        rip = m.group(1)
        print("-- x/8i 0x%s\n%s" % (rip, q.hmp("x/8i 0x%s" % rip).strip()))
    m = re.search(r"RSP=([0-9a-f]+)", regs)
    if m:
        rsp = m.group(1)
        print("-- x/64gx 0x%s\n%s" % (rsp, q.hmp("x/64gx 0x%s" % rsp).strip()))


def dump_debug_buf(q):
    """Print the xnu debug_buf (holds the panic text even if never printed)."""
    q.hmp("cpu 0")
    for name, sym in (("debug_buf", XNU_DEBUG_BUF), ("debug_buf_ptr", XNU_DEBUG_BUF_PTR)):
        v = read_u64(q, sym)
        print("\n== xnu %s = %s" % (name, ("0x%x" % v) if v is not None else "UNMAPPED"))
    base = read_u64(q, XNU_DEBUG_BUF)
    end = read_u64(q, XNU_DEBUG_BUF_PTR)
    if base is None:
        return
    length = 4096
    if end is not None and base <= end < base + (1 << 20):
        length = max(256, min(end - base + 64, 16384))
    text = read_text(q, base, length)
    if text is None:
        print("-- debug_buf: cannot read 0x%x" % base)
        return
    print("-- debug_buf[0:%d] as text:\n%s" % (length, text))


def main():
    global SOCK
    argv = sys.argv[1:]
    if argv and not argv[0].startswith("--"):
        SOCK = argv.pop(0)
    only = None
    todo = []
    i = 0
    while i < len(argv):
        if argv[i] == "--cpu" and i + 1 < len(argv):
            only = int(argv[i + 1])
            i += 2
        elif argv[i] == "--str" and i + 2 < len(argv):
            todo.append(("str", int(argv[i + 1], 0), int(argv[i + 2], 0)))
            i += 3
        elif argv[i] == "--x" and i + 2 < len(argv):
            todo.append(("raw", argv[i + 1], argv[i + 2]))
            i += 3
        else:
            raise SystemExit("bad argument: %s\n%s" % (argv[i], __doc__))
    q = Qmp(SOCK)
    cpus = q.hmp("info cpus")
    print("== info cpus\n" + cpus.strip())
    ncpu = len(re.findall(r"\*? ?cpu index=\d+", cpus)) or 1
    for idx in range(ncpu):
        if only is None or only == idx:
            dump_cpu(q, idx)
    if not todo:
        dump_debug_buf(q)
    for kind, a, b in todo:
        q.hmp("cpu 0")
        if kind == "str":
            print("\n== str 0x%x len %d\n%s" % (a, b, read_text(q, a, b)))
        else:
            print("\n== x/%s 0x%s\n%s" % (b, a, q.hmp("x/%s 0x%s" % (b, a)).strip()))
    q.close()


if __name__ == "__main__":
    main()
