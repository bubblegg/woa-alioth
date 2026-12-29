r"""Add a FACS table to a Mu-Silicium boot.img (as one more RAW section of the AcpiTables FFS file).

Why: our FADT has FIRMWARE_CTRL = X_FIRMWARE_CTRL = 0. nt!PopGetHwConfigurationSignature (every hibernate and Fast
Startup shutdown) maps FADT.FIRMWARE_CTRL without checking for 0 and reads PA 0 = bus hang, 0x101. EDK2's AcpiTableDxe
installs a FACS in ACPI NVS memory and writes its address into the FADT by itself.
usage: python -I uefi\add_facs.py <in.img> <out.img>
"""
import gzip, io, lzma, struct, sys, zlib

src, dst = sys.argv[1:3]
img = open(src, 'rb').read(); assert img[:8] == b'ANDROID!'
ksize, = struct.unpack_from('<I', img, 8); rsize, = struct.unpack_from('<I', img, 16); ssize, = struct.unpack_from('<I', img, 24)
page, = struct.unpack_from('<I', img, 36); hver, = struct.unpack_from('<I', img, 40)
assert hver == 1 and ssize == 0 and struct.unpack_from('<I', img, 1632)[0] == 0
pages = lambda n: (n + page - 1) // page
kern = img[page:page + ksize]; rd = page * (1 + pages(ksize)); ramdisk = img[rd:rd + rsize]
dz = zlib.decompressobj(31); fd = bytearray(dz.decompress(kern)); trailer = dz.unused_data
UNK = b'\xff' * 8                                   # "size unknown": liblzma refuses known size + end marker
def unlzma(b): return lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(bytes(b[:5]) + UNK + bytes(b[13:]))
p = 0
while True:
    p = fd.find(b'\x5d\x00\x00', p); assert p >= 0, 'no LZMA section with a DSDT'
    try:
        out = unlzma(fd[p:p + (16 << 20)])
        if b'DSDT' in out and len(out) > 4096: break
    except lzma.LZMAError: pass
    p += 1
lz = p; sec = lz - 24; room = int.from_bytes(fd[sec:sec + 3], 'little') - struct.unpack_from('<H', fd, sec + 20)[0]
assert fd[sec - 24 + 17] == 0xAA and not fd[sec - 24 + 19] & 0x40
d = bytearray(out)

# walk the FV
fv = d.find(b'_FVH') - 40; fvlen, = struct.unpack_from('<Q', d, fv + 32); hl, _, eo = struct.unpack_from('<HHH', d, fv + 48)
o = fv + eo + struct.unpack_from('<I', d, fv + eo + 16)[0] if eo else fv + hl
al = lambda x: fv + ((x - fv + 7) & ~7)
o = al(o); files = []
while o < fv + fvlen and d[o:o + 24] != b'\xff' * 24:
    sz = int.from_bytes(d[o + 20:o + 23], 'little'); assert not d[o + 19] & 1 and sz >= 24
    files.append((o, sz)); o = al(o + sz)
free0 = o; assert set(d[free0:fv + fvlen]) == {0xFF}, 'free space is not erased'
acpi = [(a, s) for a, s in files if d[a:a + 16].hex() == '254e377e018eee4f87f2390c23c606cd']; assert len(acpi) == 1
fo, fsz = acpi[0]; assert d[fo + 17] == 0xAA and not d[fo + 19] & 0x40, 'AcpiTables file has a data checksum'
# sections of the file; the new one goes right after the last RAW section
q = fo + 24; ins = None; sigs = []
while q < fo + fsz:
    s = int.from_bytes(d[q:q + 3], 'little'); assert s >= 4
    if d[q + 3] == 0x19: sigs.append(bytes(d[q + 4:q + 8])); ins = fo + ((q + s - fo + 3) & ~3)
    q = fo + ((q + s - fo + 3) & ~3)
print('tables:', b' '.join(sigs).decode()); assert b'FACP' in sigs and b'FACS' not in sigs
fadt = d.find(b'FACP', fo); assert struct.unpack_from('<I', d, fadt + 36)[0] == 0 and struct.unpack_from('<Q', d, fadt + 132)[0] == 0
facs = b'FACS' + struct.pack('<IIIIIQB', 64, 0, 0, 0, 0, 0, 2); facs += b'\0' * (64 - len(facs))   # version 2, all else 0
new = (len(facs) + 4).to_bytes(3, 'little') + b'\x19' + facs; assert len(new) % 4 == 0
end = fo + fsz; body = d[fo:ins] + new + d[ins:end]
nsz = len(body); body[20:23] = nsz.to_bytes(3, 'little')
body[16] = 0; h = bytearray(body[:24]); h[16] = h[17] = h[23] = 0; body[16] = (-sum(h)) & 0xFF   # FFS header checksum
nxt, nend = al(end), al(fo + nsz); shift = nend - nxt
for a, s in files:
    if a >= nxt: assert not d[a + 19] & 0x38, 'a moved file wants more than 8-byte alignment'
assert free0 + shift + 24 <= fv + fvlen, 'no room in the FV'
tail = d[nxt:free0]
d2 = d[:fo] + body + b'\xff' * (nend - fo - nsz) + tail; d2 += b'\xff' * (fv + fvlen - len(d2)) + d[fv + fvlen:]
assert len(d2) == len(d); print(f'FACS section at {ins:#x}, {len(files)} files, later files moved by {shift:#x}, FV free {fv + fvlen - free0 - shift:#x}')
# re-walk the result
o = files[0][0]; got = []
while o < fv + fvlen and d2[o:o + 24] != b'\xff' * 24:
    sz = int.from_bytes(d2[o + 20:o + 23], 'little'); h = bytearray(d2[o:o + 24]); h[17] = h[23] = 0
    assert sum(h) & 0xFF == 0, f'bad FFS header checksum at {o:#x}'
    got.append((bytes(d2[o:o + 16]), sz)); o = al(o + sz)
assert [g[0] for g in got] == [bytes(d[a:a + 16]) for a, _ in files]
assert all(s2 == s + (len(new) if a == fo else 0) for (_, s2), (a, s) in zip(got, files))

dict_size, = struct.unpack_from('<I', fd, lz + 1); best = None
for nice, mf in ((273, lzma.MF_BT4), (128, lzma.MF_BT4), (64, lzma.MF_BT4)):
    c = bytearray(lzma.compress(bytes(d2), format=lzma.FORMAT_ALONE, filters=[{'id': lzma.FILTER_LZMA1, 'dict_size': dict_size, 'lc': 3, 'lp': 0, 'pb': 2,
                  'mode': lzma.MODE_NORMAL, 'nice_len': nice, 'mf': mf, 'depth': 0}]))
    if best is None or len(c) < len(best): best = c
print(f'lzma {len(best)} bytes, room {room}'); assert len(best) <= room
struct.pack_into('<Q', best, 5, len(d2)); assert unlzma(best) == bytes(d2) and best[:5] == fd[lz:lz + 5]
fd[lz:lz + room] = bytes(best) + b'\0' * (room - len(best))
bio = io.BytesIO()
with gzip.GzipFile(fileobj=bio, mode='wb', compresslevel=9, mtime=0) as g: g.write(bytes(fd))
newk = bio.getvalue() + trailer; hdr = bytearray(img[:page]); struct.pack_into('<I', hdr, 8, len(newk))
res = bytes(hdr) + newk + b'\0' * (pages(len(newk)) * page - len(newk)) + ramdisk + b'\0' * (pages(rsize) * page - rsize)
open(dst, 'wb').write(res); print(f'wrote {dst}: {len(res)} bytes')
