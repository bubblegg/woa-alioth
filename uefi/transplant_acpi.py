"""Replace a whole ACPI table (e.g. the DSDT) inside a Mu-Silicium boot.img with another compiled table of any size.

usage: python -I transplant_acpi.py <in.img> <table.aml> <out.img> [SIG]      (SIG defaults to the .aml's own signature)

Layout handled (Mu-Silicium alioth v4.2): boot.img v1 -> gzip FD (+ appended DTB kept) -> outer FV whose last FFS
holds an LZMA GUIDed section -> stream [RAW empty][FV-image section] -> inner FV -> FFS (freeform) with the ACPI
tables as RAW sections. The table's RAW section is resized, the later sections and the files after that FFS are
shifted (none of them asks for alignment - checked), the inner FV grows by whole blocks, header checksums of the
touched FFS files and the inner FV are recomputed (and the originals are checked to verify the formula first),
the LZMA stream is recompressed and the outer FFS/section grow into the outer FV's free space (checked to be 0xFF).
"""
import gzip, io, lzma, struct, sys, zlib

src, aml_path, dst = sys.argv[1], sys.argv[2], sys.argv[3]
aml = open(aml_path, 'rb').read()
SIG = (sys.argv[4] if len(sys.argv) > 4 else aml[:4].decode()).encode()
assert sum(aml) & 0xFF == 0 and struct.unpack_from('<I', aml, 4)[0] == len(aml), 'table checksum/length bad'

img = open(src, 'rb').read(); assert img[:8] == b'ANDROID!'
ksize, = struct.unpack_from('<I', img, 8); rsize, = struct.unpack_from('<I', img, 16); page, = struct.unpack_from('<I', img, 36)
assert struct.unpack_from('<I', img, 40)[0] == 1 and struct.unpack_from('<I', img, 24)[0] == 0
pages = lambda n: (n + page - 1) // page
rd_off = page * (1 + pages(ksize)); ramdisk = img[rd_off:rd_off + rsize]
dz = zlib.decompressobj(16 + zlib.MAX_WBITS); fd = bytearray(dz.decompress(img[page:page + ksize])); trailer = dz.unused_data


def ffs_hdr_sum(h):
    h = bytearray(h[:24]); h[16] = 0; h[17] = 0; h[23] = 0
    return (-sum(h)) & 0xFF


def fv_files(buf, fv):
    hl, = struct.unpack_from('<H', buf, fv + 48); fvlen, = struct.unpack_from('<Q', buf, fv + 32)
    q = fv + hl; out = []
    while q < fv + fvlen - 24 and buf[q:q + 24] != b'\xff' * 24:
        fsz = int.from_bytes(buf[q + 20:q + 23], 'little'); assert fsz >= 24 and not buf[q + 19] & 0x01, 'large files not handled'
        assert buf[q + 16] == ffs_hdr_sum(buf[q:q + 24]), f'FFS header checksum formula mismatch at {q:#x}'
        out.append((q, fsz)); q = (q + fsz + 7) & ~7
    return hl, fvlen, out


def fv_hdr_ok(buf, fv, hl):
    return sum(struct.unpack_from(f'<{hl // 2}H', buf, fv)) & 0xFFFF == 0


# ---- outer FV / LZMA file
ofv = fd.find(b'_FVH') - 40; ohl, ofvlen, ofiles = fv_files(fd, ofv)
assert fv_hdr_ok(fd, ofv, ohl)
oq, ofsz = ofiles[-1]; sec = oq + 24
assert fd[oq + 18] == 0x0B and fd[oq + 19] == 0 and fd[oq + 17] == 0xAA, 'last outer file is not an unchecksummed FV-image file'
ssz = int.from_bytes(fd[sec:sec + 3], 'little'); assert fd[sec + 3] == 0x02 and ssz == ofsz - 24, 'not a single GUIDed section'
doff, = struct.unpack_from('<H', fd, sec + 20); lz = sec + doff
dict_size, = struct.unpack_from('<I', fd, lz + 1)
# an input written by this tool stores the real size plus an end marker, which Python's decoder rejects:
# read it as "size unknown" (the UEFI decoder accepts both forms)
_in = bytearray(fd[lz:sec + ssz]); struct.pack_into('<Q', _in, 5, 0xFFFFFFFFFFFFFFFF)
data = bytearray(lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(bytes(_in)))
print(f'outer FV @{ofv:#x} len {ofvlen:#x}; LZMA file @{oq:#x} size {ofsz:#x}; stream {len(data)} bytes')

# ---- stream: [RAW empty][FV image section]
assert data[:4] == b'\x04\x00\x00\x19' and data[7] == 0x17, 'unexpected stream layout'
fvs = 4; fv = 8
hl, fvlen, files = fv_files(data, fv); assert fv_hdr_ok(data, fv, hl)
assert int.from_bytes(data[fvs:fvs + 3], 'little') == fvlen + 4 and fv + fvlen == len(data)
nblk, blen = struct.unpack_from('<II', data, fv + 0x38); assert nblk * blen == fvlen and struct.unpack_from('<II', data, fv + 0x40) == (0, 0)
# the ACPI file: the FFS whose RAW sections include SIG
tp = data.find(b'\x19' + SIG)
ai = [k for k, (q, fsz) in enumerate(files) if q <= tp < q + fsz]; assert len(ai) == 1; ai = ai[0]
aq, afsz = files[ai]
assert data[aq + 19] == 0 and data[aq + 17] == 0xAA
for q, fsz in files[ai + 1:]: assert (data[q + 19] >> 3) & 7 == 0, f'file @{q:#x} has an alignment requirement'
secs = []; s = aq + 24
while s < aq + afsz:
    n = int.from_bytes(data[s:s + 3], 'little'); assert n >= 4; secs.append(bytes(data[s:s + n])); s = (s + n + 3) & ~3
hit = [k for k, x in enumerate(secs) if x[3] == 0x19 and x[4:8] == SIG]; assert len(hit) == 1
old_tab = secs[hit[0]][4:]
secs[hit[0]] = (len(aml) + 4).to_bytes(3, 'little') + b'\x19' + aml
print(f'{SIG.decode()} in FFS @{aq:#x}: {len(old_tab)} -> {len(aml)} bytes')
body = b''
for x in secs: body += b'\x00' * ((-len(body)) % 4) + x
newf = bytearray(data[aq:aq + 24]); nfs = 24 + len(body); assert nfs < 1 << 24
newf[20:23] = nfs.to_bytes(3, 'little'); newf[16] = ffs_hdr_sum(newf); newf += body
# rebuild the inner FV: files before unchanged, then the ACPI file, then the rest, each at 8-byte alignment
fvb = bytearray(data[fv:aq])
fvb += newf
for q, fsz in files[ai + 1:]:
    fvb += b'\xff' * ((-len(fvb)) % 8); fvb += data[q:q + fsz]
used = len(fvb); newlen = max(fvlen, ((used + 24 + blen - 1) // blen) * blen)
fvb += b'\xff' * (newlen - used)
struct.pack_into('<Q', fvb, 32, newlen); struct.pack_into('<I', fvb, 0x38, newlen // blen)
struct.pack_into('<H', fvb, 0x32, 0); struct.pack_into('<H', fvb, 0x32, (-sum(struct.unpack_from(f'<{hl // 2}H', fvb, 0))) & 0xFFFF)
ndata = bytearray(data[:fvs]) + (newlen + 4).to_bytes(3, 'little') + b'\x17' + fvb
print(f'inner FV {fvlen:#x} -> {newlen:#x} (used {used:#x}); stream {len(data)} -> {len(ndata)}')

# ---- self-check of the new stream
h2, l2, f2 = fv_files(ndata, fv); assert fv_hdr_ok(ndata, fv, h2) and l2 == newlen and len(f2) == len(files)
for (q, fsz), (q2, fsz2) in zip(files, f2):
    if (q, fsz) == (aq, afsz): continue
    assert data[q:q + fsz] == ndata[q2:q2 + fsz2], 'a file changed'
assert ndata.find(b'\x19' + SIG) >= 0 and ndata[ndata.find(b'\x19' + SIG) + 1:][:len(aml)] == aml

# ---- recompress (edk2 LzmaCompress settings) and grow the outer file into free space
best = None
for nice, mf in ((273, 'bt4'), (128, 'bt4'), (64, 'bt4')):
    filt = [{'id': lzma.FILTER_LZMA1, 'dict_size': dict_size, 'lc': 3, 'lp': 0, 'pb': 2, 'mode': lzma.MODE_NORMAL,
             'nice_len': nice, 'mf': getattr(lzma, 'MF_' + mf.upper()), 'depth': 0}]
    c = bytearray(lzma.compress(bytes(ndata), format=lzma.FORMAT_ALONE, filters=filt))
    if best is None or len(c) < len(best): best = c
struct.pack_into('<Q', best, 5, len(ndata))  # real size + end marker: accepted by the UEFI's LZMA SDK decoder
chk = bytearray(best); struct.pack_into('<Q', chk, 5, 0xFFFFFFFFFFFFFFFF)
assert lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(bytes(chk)) == bytes(ndata)
nssz = doff + len(best); nofsz = 24 + nssz
old_end = oq + ofsz; new_end = oq + nofsz
assert new_end + 24 <= ofv + ofvlen, 'outer FV too small'
if new_end > old_end:
    a, b = (old_end + 7) & ~7, ((new_end + 7) & ~7) + 24
    assert b > a and fd[a:b] == b'\xff' * (b - a), 'outer free space not erased'
oh = bytearray(fd[oq:oq + 24]); oh[20:23] = nofsz.to_bytes(3, 'little'); oh[16] = ffs_hdr_sum(oh)
sh = bytearray(fd[sec:lz]); sh[0:3] = nssz.to_bytes(3, 'little')
region = bytes(oh) + bytes(sh) + bytes(best)
fd[oq:max(old_end, new_end)] = region + b'\xff' * (max(old_end, new_end) - new_end)
print(f'LZMA {ssz - doff} -> {len(best)} bytes; outer file {ofsz:#x} -> {nofsz:#x} (outer FV free after: {ofv + ofvlen - new_end:#x})')
_, _, of2 = fv_files(fd, ofv); assert of2[-1] == (oq, nofsz) and len(of2) == len(ofiles)

bio = io.BytesIO()
with gzip.GzipFile(fileobj=bio, mode='wb', compresslevel=9, mtime=0) as g: g.write(bytes(fd))
newk = bio.getvalue() + trailer
hdr = bytearray(img[:page]); struct.pack_into('<I', hdr, 8, len(newk))
outimg = bytes(hdr) + newk + b'\x00' * (pages(len(newk)) * page - len(newk)) + ramdisk + b'\x00' * (pages(rsize) * page - rsize)
open(dst, 'wb').write(outimg)
print(f'wrote {dst}: {len(outimg)} bytes (kernel {ksize} -> {len(newk)})')
