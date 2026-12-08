#!/usr/bin/env python3
"""Minimal read-only HFS+ reader over a raw GPT disk image (debug helper; needs no mounting).

Usage:
  hfsdump.py IMG PART ls [PATH]     list folder (default /)
  hfsdump.py IMG PART cat PATH      write file to stdout
  hfsdump.py IMG PART info          volume info
PART = 1-based GPT partition number. Handles the catalog B-tree (leaf chain), extents overflow
B-tree, hard links (thread records). Does not handle compressed (decmpfs) file data.
"""
import struct
import sys

SECTOR = 512
FOLDER, FILE, FOLDER_THREAD, FILE_THREAD = 1, 2, 3, 4


def u16(b, o):
    return struct.unpack_from('>H', b, o)[0]


def u32(b, o):
    return struct.unpack_from('>I', b, o)[0]


def u64(b, o):
    return struct.unpack_from('>Q', b, o)[0]


def s8(b, o):
    return struct.unpack_from('>b', b, o)[0]


def s16(b, o):
    return struct.unpack_from('>h', b, o)[0]


def unistr(b, o):
    """HFSUniStr255: length u16 + UTF-16BE chars. Returns (text, end_offset)."""
    n = u16(b, o)
    return b[o + 2:o + 2 + 2 * n].decode('utf-16-be', 'replace'), o + 2 + 2 * n


def read_gpt(f):
    f.seek(SECTOR)
    hdr = f.read(SECTOR)
    if hdr[:8] != b'EFI PART':
        raise SystemExit('not GPT')
    part_lba = struct.unpack_from('<Q', hdr, 72)[0]  # little-endian
    n, sz = struct.unpack_from('<II', hdr, 80)
    parts = []
    for i in range(n):
        f.seek(part_lba * SECTOR + i * sz)
        e = f.read(sz)
        if e[:16] == b'\0' * 16:
            continue
        first, last = struct.unpack_from('<QQ', e, 32)
        parts.append((i + 1, first, last, e[:16]))
    return parts


def fork(b, o):
    """ForkData: logicalSize u64, clumpSize u32, totalBlocks u32, extents[8] (startBlock, blockCount)."""
    logical = u64(b, o)
    ext = [(u32(b, o + 16 + 8 * i), u32(b, o + 20 + 8 * i)) for i in range(8) if u32(b, o + 20 + 8 * i)]
    return logical, ext


class BTree:
    """HFS+ B-tree over the volume file. Reads the leaf chain (firstLeafNode -> fLink)."""

    def __init__(self, fs, first_block, total_blocks):
        self.fs = fs
        self.base = first_block * fs.blocksize
        self.nodes = total_blocks * fs.blocksize
        self.nodesize = max(fs.blocksize, 512)  # provisional, only to read node 0
        hdr = self.read_node(0)
        # BTHeaderRec starts right after the 14-byte node descriptor (this disk's node 0 has kind=1,
        # so the kind byte is not a reliable header marker)
        self.nodesize = u16(hdr, 32)
        if self.nodesize < 512 or self.nodesize > 32768:
            raise SystemExit('bad nodeSize %d' % self.nodesize)
        self.depth = u16(hdr, 14)
        self.root = u32(hdr, 16)
        self.firstleaf = u32(hdr, 24)

    def read_node(self, n):
        return self.fs.read_at(self.base + n * self.nodesize, self.nodesize)

    def records(self, n):
        d = self.read_node(n)
        kind = s8(d, 8)
        nrec = u16(d, 10)
        offs = [u16(d, self.nodesize - 2 * (i + 1)) for i in range(nrec + 1)]
        for i in range(nrec):
            yield kind, d[offs[i]:offs[i + 1]]

    def leaves(self):
        n = self.firstleaf
        seen = set()
        while n and n not in seen:
            seen.add(n)
            d = self.read_node(n)
            for kind, rec in self.records(n):
                yield rec
            n = u32(d, 0)  # fLink


class HFS:
    def __init__(self, f, off):
        self.f = f
        self.off = off
        vh = self.read_at(1024, 512)
        if vh[:2] != b'H+':
            raise SystemExit('not HFS+ (sig %r)' % vh[:2])
        self.blocksize = u32(vh, 40)
        self.totalblocks = u32(vh, 44)
        self.name, _ = unistr(vh, 168)
        # special forks: allocation 112, extents 192, catalog 272, attributes 352, startup 432
        self.extents_fork = fork(vh, 192)
        cat = fork(vh, 272)
        self.catalog = BTree(self, cat[1][0][0], cat[1][0][1]) if cat[1] else None
        self.extents = BTree(self, self.extents_fork[1][0][0], self.extents_fork[1][0][1]) if self.extents_fork[1] else None
        self._leaves = None

    def read_at(self, pos, n):
        self.f.seek(self.off + pos)
        d = self.f.read(n)
        if len(d) != n:
            raise EOFError('short read at %d' % pos)
        return d

    def all_leaves(self):
        if self._leaves is None:
            self._leaves = list(self.catalog.leaves())
        return self._leaves

    @staticmethod
    def key(rec):
        klen = u16(rec, 0)
        parent = u32(rec, 2)
        name, _ = unistr(rec, 6)
        return parent, name, rec[klen + 2:]

    def children(self, cnid):
        out = []
        for rec in self.all_leaves():
            parent, name, data = self.key(rec)
            rtype = s16(data, 0)
            if parent == cnid and rtype in (FOLDER, FILE):
                out.append((name, rtype, data))
        return out

    def thread(self, cnid):
        for rec in self.all_leaves():
            parent, name, data = self.key(rec)
            if parent == cnid and not name and s16(data, 0) in (FOLDER_THREAD, FILE_THREAD):
                return u32(data, 4)
        return None

    def resolve(self, path):
        cur, rtype, data = 2, FOLDER, None
        for comp in [c for c in path.split('/') if c]:
            found = None
            for name, t, d in self.children(cur):
                if name.lower() == comp.lower():
                    found = (t, d)
                    break
            if not found:
                raise SystemExit('not found: %s' % comp)
            rtype, data = found
            if rtype == FOLDER:
                cur = u32(data, 8)
            else:
                cnid, logical, ext = self.fork_of(data)
                if logical == 0 and u16(data, 2) & 0x40:  # hard link: target cnid in first data extent
                    cur = self.thread(ext[0][0] if ext else 0) or 0
                    if cur == 0:
                        raise SystemExit('hard link %s: no thread record' % comp)
                    _, rtype, data = [(t, d) for n, t, d in self.children(cur) if n.lower() == comp.lower()][0] if False else (rtype, data)
                    # a hard-linked directory: treat as folder, continue with its cnid
                    rtype = FOLDER
                else:
                    return cur, rtype, data
        return cur, rtype, data

    def fork_of(self, data):
        # HFSPlusCatalogFile: recordType 2, flags 2, reserved 4, fileID 4, dates 4*6, permissions 16,
        # userInfo 16, finderInfo 16, textEncoding 4, reserved2 4 -> dataFork at +88, rsrcFork at +168
        cnid = u32(data, 8)
        logical, ext = fork(data, 88)
        return cnid, logical, ext

    def read_fork(self, cnid, logical, ext, forktype=0):
        """forktype 0 = data, 0xFF = resource. Uses extents overflow records beyond the inline 8."""
        out = bytearray(logical)
        chunks = []
        pos = 0
        for s, c in ext:
            n = min(c * self.blocksize, logical - pos)
            chunks.append((pos, s * self.blocksize, n))
            pos += n
        if pos < logical and self.extents is not None:
            found = []
            for rec in self.extents.leaves():
                if rec[2] != forktype or u32(rec, 4) != cnid:
                    continue
                found.append((u32(rec, 8), [(u32(rec, 12 + 8 * i), u32(rec, 16 + 8 * i)) for i in range(8)]))
            found.sort()
            for start, exts in found:
                pos = start * self.blocksize
                for s, c in exts:
                    if c == 0:
                        break
                    n = min(c * self.blocksize, logical - pos)
                    chunks.append((pos, s * self.blocksize, n))
                    pos += n
        got = 0
        for pos, disk, n in chunks:
            out[pos:pos + n] = self.read_at(disk, n)
            got += n
        if got < logical:
            sys.stderr.write('warning: short read %d of %d\n' % (got, logical))
        return bytes(out)


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        return 1
    img, part, cmd = sys.argv[1], int(sys.argv[2]), sys.argv[3]
    f = open(img, 'rb')
    p = [x for x in read_gpt(f) if x[0] == part][0]
    fs = HFS(f, p[1] * SECTOR)
    if cmd == 'info':
        print('partition', p, 'offset', p[1] * SECTOR)
        print('volume', repr(fs.name), 'blocksize', fs.blocksize, 'blocks', fs.totalblocks)
        print('catalog nodeSize', fs.catalog.nodesize, 'extents nodeSize', fs.extents.nodesize if fs.extents else None)
        return 0
    if cmd == 'ls':
        path = sys.argv[4] if len(sys.argv) > 4 else '/'
        cur, rtype, data = fs.resolve(path)
        if rtype == FILE:
            cnid, logical, ext = fs.fork_of(data)
            print('file', logical, 'bytes', 'cnid', cnid)
            return 0
        for name, t, d in sorted(fs.children(cur), key=lambda x: x[0].lower()):
            if t == FOLDER:
                print('%-9s %s/' % ('dir', name))
            else:
                cnid, logical, ext = fs.fork_of(d)
                print('%9d %s' % (logical, name))
        return 0
    if cmd == 'cat':
        cur, rtype, data = fs.resolve(sys.argv[4])
        if rtype != FILE:
            raise SystemExit('not a file')
        cnid, logical, ext = fs.fork_of(data)
        sys.stdout.buffer.write(fs.read_fork(cnid, logical, ext))
        return 0
    print(__doc__)
    return 1


if __name__ == '__main__':
    sys.exit(main())
