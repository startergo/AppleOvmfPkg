#!/usr/bin/env python3
# tools/qmp-smp.py - sample every vCPU of a detached run-guest.sh guest through QMP.
# Usage: tools/qmp-smp.py <out.txt> [out.png]
# HMP "cpu N" does not switch the CPU when the command goes through QMP human-monitor-command (it stayed on
# CPU 0 in the 21:33 sample of run 01), so every per-CPU HMP command is sent with the QMP "cpu-index" argument.
# Per vCPU: info registers (RIP, RFL with IF, HLT=), info lapic (ISR/IRR/ICR/timer). Once: query-cpus-fast,
# query-status, info ioapic, info hpet, info irq, info mtree is left out (too long).
import json, socket, sys

SOCK = "run/qmp.sock"
out_path = sys.argv[1]
png = sys.argv[2] if len(sys.argv) > 2 else None

s = socket.socket(socket.AF_UNIX)
s.settimeout(30)
s.connect(SOCK)
f = s.makefile("rw")
out = open(out_path, "w")


def cmd(execute, args=None):
    f.write(json.dumps({"execute": execute, "arguments": args or {}}) + "\n")
    f.flush()
    while True:
        line = f.readline()
        if not line:
            return {"error": "eof"}
        r = json.loads(line)
        if "return" in r or "error" in r:
            return r


def hmp(c, cpu=None):
    a = {"command-line": c}
    if cpu is not None:
        a["cpu-index"] = cpu
    r = cmd("human-monitor-command", a)
    return r.get("return", str(r))


f.readline()
cmd("qmp_capabilities")
if png:
    cmd("screendump", {"filename": png})
print("query-status:", cmd("query-status"), file=out)
cpus = cmd("query-cpus-fast").get("return", [])
print("cpus:", [(c.get("cpu-index"), c.get("thread-id"), c.get("halted")) for c in cpus], file=out)
for c in cpus:
    i = c.get("cpu-index")
    print("\n===== CPU %d info registers" % i, file=out)
    print(hmp("info registers", i), file=out)
    print("===== CPU %d info lapic" % i, file=out)
    print(hmp("info lapic", i), file=out)
for c in ["info ioapic", "info hpet", "info irq", "info cpus"]:
    print("\n===== %s" % c, file=out)
    print(hmp(c), file=out)
out.close()
s.close()
