#!/usr/bin/env python3
"""hfsread.py - minimal read-only HFS+ reader (analysis tool).

Extracts a file by path from a raw HFS+ volume inside a disk image, using the
catalog B-tree for name lookup and the extents overflow B-tree for files whose
extents do not fit in the catalog record. Used to read kexts out of the guest
disk image without booting it (the base image is only ever opened read-only).

Layout follows xnu-1504.15.3 bsd/hfs/hfs_format.h (HFSPlusVolumeHeader,
HFSPlusForkData, BTNodeDescriptor, BTHeaderRec, HFSPlusCatalogKey,
HFSPlusCatalogFile, HFSPlusExtentKey).

usage: hfsread.py IMAGE OFFSET PATH OUT
       IMAGE    raw disk image, or a qcow2 with no compressed clusters (read via
                'qemu-img map --output=json', no conversion needed)
       OFFSET   byte offset of the HFS+ volume header (partition start + 1024)
       PATH     absolute HFS+ path, e.g. /System/Library/Extensions/X.kext/Contents/MacOS/X
       OUT      output file ('-' = stdout)
"""
import json
import struct
import subprocess
import sys

K_HEADER, K_INDEX, K_LEAF = 0, 0, 255
NODE_HEADER, NODE_MAP, NODE_INDEX, NODE_LEAF = 1, 2, 0, -1


class Fork:
    def __init__(self, b, bs):
        self.size = struct.unpack('>Q', b[0:8])[0]
        self.total = struct.unpack('>I', b[12:16])[0]
        self.extents = [struct.unpack('>II', b[16 + i * 8:24 + i * 8]) for i in range(8)]
        self.bs = bs

    def blocks(self):
        for sb, nb in self.extents:
            if nb:
                yield sb, nb

    def __len__(self):
        return self.size


class Image:
    """Guest-offset byte reader for a raw file or (via 'qemu-img map --output=json')
    an uncompressed qcow2: each mapped data extent is read at its host offset.
    Compressed clusters are refused (they have no host offset)."""

    def __init__(self, path):
        self.f = open(path, 'rb')
        self.extents = None
        fmt = subprocess.run(['qemu-img', 'info', '--output=json', path], capture_output=True, text=True)
        if fmt.returncode == 0 and json.loads(fmt.stdout).get('format') == 'qcow2':
            m = subprocess.run(['qemu-img', 'map', '--output=json', path], capture_output=True, text=True, check=True)
            ext = [e for e in json.loads(m.stdout) if e['data']]
            bad = [e for e in ext if e.get('compressed')]
            if bad:
                raise SystemExit('%s: %d compressed extents, not supported' % (path, len(bad)))
            self.extents = ext

    def pread(self, off, n):
        if self.extents is None:
            self.f.seek(off)
            return self.f.read(n)
        out = bytearray(n)
        for e in self.extents:
            lo, hi = e['start'], e['start'] + e['length']
            if hi <= off or lo >= off + n:
                continue
            a, b = max(off, lo), min(off + n, hi)
            self.f.seek(e['offset'] + (a - lo))
            out[a - off:b - off] = self.f.read(b - a)
        return bytes(out)


class HFS:
    def __init__(self, path, off):
        self.img = Image(path)
        self.off = off
        vh = self.read_at(0, 512)
        sig, ver = struct.unpack('>HH', vh[0:4])
        if sig != 0x482b or ver != 4:
            raise SystemExit('not an HFS+ volume header at offset %d (sig %04x ver %d)' % (off, sig, ver))
        self.bs = struct.unpack('>I', vh[40:44])[0]
        self.total_blocks = struct.unpack('>I', vh[44:48])[0]
        self.alloc = Fork(vh[112:192], self.bs)
        self.ext = Fork(vh[192:272], self.bs)
        self.cat = Fork(vh[272:352], self.bs)
        self.attr = Fork(vh[352:432], self.bs)
        self._node_size = {}

    def read_at(self, boff, n):
        return self.img.pread(self.off + boff, n)

    def read_blocks(self, sb, nb):
        # Allocation blocks are numbered from the start of the volume (2 sector-sized
        # reserved sectors before the volume header), not from the header itself.
        return self.read_at(sb * self.bs - 1024, nb * self.bs)

    # ---- fork -> block list
    def fork_extents(self, fork, file_id):
        """All extents of a data fork: inline 8, then the extents overflow B-tree."""
        exts = [(sb, nb) for sb, nb in fork.blocks()]
        if sum(nb for _, nb in exts) >= fork.total or fork.total == 0:
            return exts
        nxt = sum(nb for _, nb in exts)
        while nxt < fork.total:
            rec = self.bt_search(self.ext, struct.pack('>B3xII', 0, file_id, nxt), 'extents')
            if rec is None:
                raise SystemExit('extents overflow: no record for file %d at block %d' % (file_id, nxt))
            klen = struct.unpack('>H', rec[0:2])[0]
            base = 2 + klen
            ex = rec[base:base + 64]
            got = 0
            for i in range(8):
                s, n = struct.unpack('>II', ex[i * 8:i * 8 + 8])
                if n == 0:
                    break
                exts.append((s, n))
                got += n
            if got == 0:
                raise SystemExit('extents overflow: empty record for file %d at block %d' % (file_id, nxt))
            nxt += got
        return exts

    def read_fork(self, fork, file_id):
        out = b''
        for sb, nb in self.fork_extents(fork, file_id):
            out += self.read_blocks(sb, nb)
            if len(out) >= fork.size:
                break
        return out[:fork.size]

    # ---- B-tree
    def node_size(self, fork):
        key = id(fork)
        if key not in self._node_size:
            hdr = self.node(fork, 0, 512)
            self._node_size[key] = struct.unpack('>H', hdr[32:34])[0] or 512
        return self._node_size[key]

    def node(self, fork, node_num, node_size):
        boff = node_num * node_size
        return self._fork_read(fork, boff, node_size)

    def _fork_read(self, fork, boff, length):
        """Read a byte range of a B-tree file (inline extents only: catalog/extents trees are small)."""
        bs = self.bs
        first, last = boff // bs, (boff + length - 1) // bs
        out = b''
        cur = 0
        for sb, nb in fork.blocks():
            lo, hi = cur, cur + nb - 1
            if hi >= first and lo <= last:
                a, b = max(first, lo), min(last, hi)
                out += self.read_blocks(sb + (a - lo), b - a + 1)
            cur += nb
        if cur <= last:
            raise SystemExit('B-tree fork too small (need block %d, have %d)' % (last, cur - 1))
        return out[:length]

    def bt_search(self, fork, key, keykind):
        node_size = self.node_size(fork)
        hdr = self.node(fork, 0, node_size)
        cur = struct.unpack('>I', hdr[16:20])[0]  # rootNode (BTHeaderRec at node offset 14: depth u16, rootNode u32)
        for _ in range(64):
            nd = self.node(fork, cur, node_size)
            kind = struct.unpack('>b', nd[8:9])[0]
            nrec = struct.unpack('>H', nd[10:12])[0]
            offs = [struct.unpack('>H', nd[node_size - 2 * (i + 1):node_size - 2 * i])[0] for i in range(nrec + 1)]
            if kind == NODE_INDEX:
                found = None
                for i in range(nrec):
                    r = nd[offs[i]:offs[i + 1]]
                    if self.key_cmp(self.record_key(r), key, keykind) <= 0:
                        found = r
                    else:
                        break
                if found is None:
                    return None
                cur = struct.unpack('>I', found[-4:])[0]
                continue
            if kind == NODE_LEAF:
                for i in range(nrec):
                    r = nd[offs[i]:offs[i + 1]]
                    c = self.key_cmp(self.record_key(r), key, keykind)
                    if c == 0:
                        return r
                    if c > 0:
                        return None
                return None
            raise SystemExit('unexpected B-tree node kind %d' % kind)
        return None

    @staticmethod
    def record_key(rec):
        klen = struct.unpack('>H', rec[0:2])[0]
        return rec[2:2 + klen]

    @staticmethod
    def key_cmp(rkey, key, keykind):
        if keykind == 'catalog':
            rp, qp = struct.unpack('>I', rkey[0:4])[0], struct.unpack('>I', key[0:4])[0]
            if rp != qp:
                return -1 if rp < qp else 1
            rn, qn = struct.unpack('>H', rkey[4:6])[0], struct.unpack('>H', key[4:6])[0]
            rname = rkey[6:6 + rn * 2].decode('utf-16-be').lower()
            qname = key[6:6 + qn * 2].decode('utf-16-be').lower()
            # HFS+ case-insensitive comparison; ties resolved by the name as stored
            if rname == qname:
                return 0
            return -1 if rname < qname else 1
        rft, rfid, rsb = struct.unpack('>B3xII', rkey[0:12])
        qft, qfid, qsb = struct.unpack('>B3xII', key[0:12])
        for a, b in ((rfid, qfid), (rft, qft), (rsb, qsb)):
            if a != b:
                return -1 if a < b else 1
        return 0

    # ---- catalog
    def lookup(self, parent_id, name):
        key = struct.pack('>IH', parent_id, len(name)) + name.encode('utf-16-be')
        rec = self.bt_search(self.cat, key, 'catalog')
        if rec is None:
            return None
        klen = struct.unpack('>H', rec[0:2])[0]
        base = 2 + klen
        if base % 2:
            base += 1
        data = rec[base:]
        rec_type = struct.unpack('>h', data[0:2])[0]
        fid = struct.unpack('>I', data[8:12])[0]
        if rec_type == 1:
            return ('folder', fid, None)
        if rec_type == 2:
            # HFSPlusCatalogFile: 8 header fields (32 B), HFSPlusBSDInfo (16), FndrFileInfo (16),
            # FndrOpaqueInfo (16), textEncoding + reserved2 (8) = 88 B, then two 80-B HFSPlusForkData (248 B total).
            return ('file', fid, (Fork(data[88:168], self.bs), Fork(data[168:248], self.bs)))
        return ('thread', fid, None)


def main():
    if len(sys.argv) != 5:
        print(__doc__)
        return 2
    img, off, path, outp = sys.argv[1:5]
    h = HFS(img, int(off))
    pid = 2
    ent = None
    for p in [p for p in path.split('/') if p]:
        ent = h.lookup(pid, p)
        if ent is None:
            raise SystemExit('not found: %s (parent id %d)' % (p, pid))
        if ent[0] == 'thread':
            raise SystemExit('%s: catalog thread record matched, not a file/folder record' % p)
        pid = ent[1]
    if ent is None or ent[0] != 'file':
        raise SystemExit('not a file: %s' % path)
    data = h.read_fork(ent[2][0], ent[1])
    if outp == '-':
        sys.stdout.buffer.write(data)
    else:
        open(outp, 'wb').write(data)
        print('%s: %d bytes -> %s' % (path, len(data), outp))
    return 0


if __name__ == '__main__':
    sys.exit(main())
