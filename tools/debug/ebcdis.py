#!/usr/bin/env python3
"""EFI Byte Code (EBC) disassembler.  Usage: ebcdis.py FILE.efi"""
import struct,sys
NAMES={0:"BREAK",1:"JMP",2:"JMP8",3:"CALL",4:"RET",5:"CMPeq",6:"CMPlte",7:"CMPgte",8:"CMPulte",9:"CMPugte",
0xA:"NOT",0xB:"NEG",0xC:"ADD",0xD:"SUB",0xE:"MUL",0xF:"MULU",0x10:"DIV",0x11:"DIVU",0x12:"MOD",0x13:"MODU",
0x14:"AND",0x15:"OR",0x16:"XOR",0x17:"SHL",0x18:"SHR",0x19:"ASHR",0x1A:"EXTNDB",0x1B:"EXTNDW",0x1C:"EXTNDD",
0x1D:"MOVbw",0x1E:"MOVww",0x1F:"MOVdw",0x20:"MOVqw",0x21:"MOVbd",0x22:"MOVwd",0x23:"MOVdd",0x24:"MOVqd",
0x25:"MOVsnw",0x26:"MOVsnd",0x28:"MOVqq",0x29:"LOADSP",0x2A:"STORESP",0x2B:"PUSH",0x2C:"POP",
0x2D:"CMPIeq",0x2E:"CMPIlte",0x2F:"CMPIgte",0x30:"CMPIulte",0x31:"CMPIugte",0x32:"MOVnw",0x33:"MOVnd",
0x35:"PUSHn",0x36:"POPn",0x37:"MOVI",0x38:"MOVIn",0x39:"MOVREL"}
def idx(v,bits):
    if bits==16: s=v>>15&1; nb=(v>>12&7)*2; body=v&0xfff; mask=(1<<12)-1
    elif bits==32: s=v>>31&1; nb=(v>>28&7)*4; body=v&0x0fffffff; mask=(1<<28)-1
    else: s=v>>63&1; nb=(v>>60&7)*8; body=v&0x0fffffffffffffff; mask=(1<<60)-1
    n=body&((1<<nb)-1); c=body>>nb
    t="(%s%d,%s%d)"%("-" if s else "+",n,"-" if s else "+",c)
    return t
def opr(r,ind,ix=None):
    s="R%d"%r
    if ind: s="@"+s+(ix or "")
    elif ix: s=s+" "+ix
    return s
def dis(d,o,base):
    b0=d[o]; b1=d[o+1]; op=b0&0x3f; nm=NAMES.get(op,"?%02x"%op)
    o1=b1&7; i1=b1>>3&1; o2=b1>>4&7; i2=b1>>7&1
    L=2; txt=nm
    if op in (0,4,0x29,0x2A,2):
        if op==2: txt+=" %s%+d"%("cc" if b0&0x80 else "", struct.unpack_from("<b",d,o+1)[0]*2)
        if op==0x29: txt+=" FLAGS, R%d"%o2
        if op==0x2A: txt+=" R%d, FLAGS"%o1
    elif op in (1,3):
        imm=b0&0x80; w64=b0&0x40
        if imm:
            if w64: v=struct.unpack_from("<q",d,o+2)[0]; L=10
            else: v=struct.unpack_from("<i",d,o+2)[0]; L=6
        ex=" EX" if (op==3 and b1&0x40) else ""
        rel=" rel" if b1&0x10 else " abs"
        cond=""
        if op==1 and b1&0x80: cond=" cs" if b1&0x40 else " cc"
        txt+=("64" if w64 else "32")+ex+rel+cond+" "+(opr(o1,i1) if o1 or i1 else "")+(" %#x"%v if imm else "")
        if imm and b1&0x10: txt+=" -> %#x"%(base+o+L+v)
    elif 5<=op<=0x1C:
        ix=""
        if b0&0x80:
            v=struct.unpack_from("<H",d,o+2)[0]; L=4
            ix=idx(v,16) if i2 else " %#x"%struct.unpack_from("<h",d,o+2)[0]
        txt+=("64" if b0&0x40 else "32")+" "+opr(o1,i1)+", "+opr(o2,i2,ix)
    elif op in range(0x1D,0x29) or op in (0x32,0x33):
        sz={0x1D:2,0x1E:2,0x1F:2,0x20:2,0x25:2,0x32:2,0x21:4,0x22:4,0x23:4,0x24:4,0x26:4,0x33:4,0x28:8}[op]
        p=o+2; x1=x2=None
        if b0&0x80: v=int.from_bytes(d[p:p+sz],"little"); x1=idx(v,sz*8) if i1 else " %#x"%v; p+=sz
        if b0&0x40: v=int.from_bytes(d[p:p+sz],"little"); x2=idx(v,sz*8) if i2 else " %#x"%v; p+=sz
        L=p-o; txt+=" "+opr(o1,i1,x1)+", "+opr(o2,i2,x2)
    elif op in (0x2B,0x2C,0x35,0x36):
        ix=""
        if b0&0x80:
            v=struct.unpack_from("<H",d,o+2)[0]; L=4; ix=idx(v,16) if i1 else " %#x"%v
        txt+=("64" if b0&0x40 else "32")+" "+opr(o1,i1,ix)
    elif 0x2D<=op<=0x31:
        p=o+2; ix=""
        if b1&0x10: v=struct.unpack_from("<H",d,p)[0]; ix=idx(v,16); p+=2
        if b0&0x80: v=struct.unpack_from("<i",d,p)[0]; p+=4
        else: v=struct.unpack_from("<h",d,p)[0]; p+=2
        L=p-o; txt+=("64" if b0&0x40 else "32")+" "+opr(o1,i1,ix)+", %#x"%v
    elif op in (0x37,0x38,0x39):
        isz={1:2,2:4,3:8}.get(b0>>6,0); p=o+2; ix=""
        if b1&0x40: v=struct.unpack_from("<H",d,p)[0]; ix=idx(v,16); p+=2
        v=int.from_bytes(d[p:p+isz],"little",signed=True); p+=isz; L=p-o
        w={0:"b",1:"w",2:"d",3:"q"}[b1>>4&3]
        if op==0x38: imm=idx(v&((1<<(isz*8))-1),isz*8)
        else: imm="%#x"%v
        txt+=w+" "+opr(o1,i1,ix)+", "+imm
        if op==0x39: txt+=" -> %#x"%(base+o+L+v)
    else:
        txt="??"; L=2
    return L,txt
if __name__=="__main__":
    d=open(sys.argv[1],"rb").read(); start=int(sys.argv[2],16); end=int(sys.argv[3],16); show=int(sys.argv[4],16)
    o=start; out=[]
    while o<end:
        L,t=dis(d,o,0x10000000); out.append((o,d[o:o+L].hex(),t)); o+=L
    for o,h,t in out:
        if o>=show: print("%05x  %-24s %s"%(o,h,t))
