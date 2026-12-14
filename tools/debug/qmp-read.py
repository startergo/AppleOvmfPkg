#!/usr/bin/env python3
"""QMP helper (debug only): read a running guest's memory or vCPU state through monitor commands.

Usage (in the directory holding run/qmp.sock):
  qmp-read.py str 0xADDR N   print N bytes at virtual address ADDR as text
  qmp-read.py cpu            registers, the code at RIP and the stack of vCPUs 0 and 1
"""
import json,re,socket,sys
s=socket.socket(socket.AF_UNIX); s.connect("run/qmp.sock"); f=s.makefile("rw")
def hmp(c):
    f.write(json.dumps({"execute":"human-monitor-command","arguments":{"command-line":c}})+"\n"); f.flush()
    while True:
        r=json.loads(f.readline())
        if "return" in r or "error" in r: return r.get("return","ERROR %s"%r.get("error"))
f.readline()
f.write(json.dumps({"execute":"qmp_capabilities"})+"\n"); f.flush(); f.readline()
def mem(addr,n):
    b=b""
    for off in range(0,n,512):
        out=hmp("x/64gx 0x%x"%(addr+off))
        if off==0 and len(sys.argv)>4: print("RAW:",out[:300])
        vals=re.findall(r"0x([0-9a-f]{16})",out)
        for v in vals: b+=int(v,16).to_bytes(8,"little")
    return b[:n]
mode=sys.argv[1]
if mode=="str":
    addr=int(sys.argv[2],0); n=int(sys.argv[3],0)
    d=mem(addr,n); sys.stdout.write(d.decode("latin1").replace("\x00",".")+"\n")
elif mode=="cpu":
    for i in (0,1):
        hmp("cpu %d"%i); r=hmp("info registers")
        print("== cpu",i); print("\n".join(l for l in r.split("\n") if re.match(r"(R[A-Z0-9]{2} |RIP|RSP|RBP|CR\d|RFL|EFER|GS )",l)))
        rip=re.search(r"RIP=([0-9a-f]+)",r).group(1); rsp=re.search(r"RSP=([0-9a-f]+)",r).group(1)
        print(hmp("x/6i 0x%s"%rip)); print(hmp("x/40gx 0x%s"%rsp))
s.close()
