r"""Small binary patches: how this repository carries its changes to files it may not redistribute.

A patch (.f3d) is useless without the original file: it lists "copy N bytes of the original from here" and only the bytes
that are new. If only the changed file is plain text, a UTF-16 original is converted to UTF-8 first, so that its text never ends up in
the patch. Both the original and the result are checked by SHA-256.

  python -I build\f3delta.py make  <original> <changed> <patch>
  python -I build\f3delta.py apply <original> <patch> <result>
"""
import hashlib, struct, sys, zlib

MAGIC = b'F3D2'
BLK = 16


def sha(b):
    return hashlib.sha256(b).digest()


def strip_signature(b):
    """PE file without its Authenticode signature and with a correct checksum; anything else unchanged."""
    if b[:2] != b'MZ' or len(b) < 64:
        return b
    pe, = struct.unpack_from('<I', b, 60)
    if b[pe:pe + 4] != b'PE\0\0':
        return b
    magic, = struct.unpack_from('<H', b, pe + 24); d = pe + 24 + (112 if magic == 0x20B else 96) + 4 * 8
    off, size = struct.unpack_from('<II', b, d)
    b = bytearray(b[:off] if off else b); struct.pack_into('<II', b, d, 0, 0); struct.pack_into('<I', b, pe + 24 + 64, 0)
    pad = bytes(b) + b'\0' * (-len(b) % 2); s = sum(struct.unpack(f'<{len(pad) // 2}H', pad))
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    struct.pack_into('<I', b, pe + 24 + 64, s + len(b))
    return bytes(b)


def _run(a, i, b, j):
    """length of the common run of a[i:] and b[j:]"""
    n = 0; m = min(len(a) - i, len(b) - j); step = 1 << 16
    while n < m:
        k = min(step, m - n)
        if a[i + n:i + n + k] == b[j + n:j + n + k]:
            n += k; step = min(step * 2, 1 << 22); continue
        if k == 1:
            break
        step = max(1, k // 2) if k > 1 else 1
        if step == 1 and a[i + n] != b[j + n]:
            break
    return n


def _base(a, conv):
    return a.decode('utf-16').encode('utf-8') if conv else a


def make(a, b):
    orig = a; conv = a[:2] == b'\xff\xfe' and b[:2] != b'\xff\xfe'; a = _base(a, conv)
    ops = []; lit = bytearray(); idx = None; j = 0; shift = 0

    def flush():
        if lit:
            ops.append((None, bytes(lit))); lit.clear()
    while j < len(b):
        n = 0; i = j + shift
        if 0 <= i < len(a):
            n = _run(a, i, b, j)
        if n < BLK and not (n and i + n == len(a) and j + n == len(b)):
            if idx is None:
                idx = {}
                for p in range(0, len(a) - BLK + 1, 4):
                    idx.setdefault(a[p:p + BLK], p)
            p = idx.get(b[j:j + BLK])
            if p is not None:
                m = _run(a, p, b, j)
                if m > n:
                    i, n = p, m
        if n >= BLK or (n and j + n == len(b)):
            flush(); ops.append((i, n)); shift = i - j; j += n
        else:
            lit.append(b[j]); j += 1
    flush()
    o = bytearray(struct.pack('<I', len(ops))); data = bytearray()
    for i, x in ops:
        if i is None:
            o += struct.pack('<BII', 1, len(x), 0); data += x
        else:
            o += struct.pack('<BII', 0, i, x)
    p = MAGIC + sha(orig) + sha(b) + zlib.compress(bytes([conv]) + bytes(o + data), 9)
    assert apply(orig, p) == b
    return p


def apply(a, p):
    if p[:4] != MAGIC:
        raise ValueError('not an F3D2 patch')
    if sha(a) != p[4:36]:
        raise ValueError('wrong original file (SHA-256 differs)')
    o = zlib.decompress(p[68:]); a = _base(a, o[0]); o = o[1:]; n, = struct.unpack_from('<I', o); q = 4; d = 4 + 9 * n; r = bytearray()
    for _ in range(n):
        k, x, y = struct.unpack_from('<BII', o, q); q += 9
        if k:
            r += o[d:d + x]; d += x
        else:
            r += a[x:x + y]
    if sha(bytes(r)) != p[36:68]:
        raise ValueError('patch result is wrong (SHA-256 differs)')
    return bytes(r)


if __name__ == '__main__':
    if len(sys.argv) != 5 or sys.argv[1] not in ('make', 'apply'):
        sys.exit(__doc__)
    A, X = open(sys.argv[2], 'rb').read(), open(sys.argv[3], 'rb').read()
    open(sys.argv[4], 'wb').write(make(A, X) if sys.argv[1] == 'make' else apply(A, X))
