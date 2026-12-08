#!/usr/bin/env python3
# Minimal QMP client for a detached run-guest.sh guest: screendump -> PNG, and optional HMP commands.
# Usage: tools/qmp-shot.py [out.png] [hmp command]...
# Reads run/qmp.sock relative to the cwd (the worktree root), like the firmware worktree's qmp-read.py.
import json, socket, sys, os

SOCK = "run/qmp.sock"
out = None
cmds = []
for a in sys.argv[1:]:
    if a.endswith(".png") and out is None:
        out = a
    else:
        cmds.append(a)

s = socket.socket(socket.AF_UNIX)
s.settimeout(20)
s.connect(SOCK)
f = s.makefile("rw")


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


f.readline()  # greeting
cmd("qmp_capabilities")
if out is None:
    out = "run/screen.png"
cmd("screendump", {"filename": out})
for c in cmds:
    if c == "status":
        r = cmd("query-status")
        print(r)
    elif c == "cpus":
        r = cmd("query-cpus-fast")
        for cpu in r.get("return", []):
            print(cpu.get("cpu-index"), cpu.get("target"), "thread", cpu.get("thread-id"))
    else:
        r = cmd("human-monitor-command", {"command-line": c})
        print(r.get("return", r))
s.close()
sys.exit(0)
