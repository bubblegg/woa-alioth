r"""Collect the Xiaomi firmware files the drivers need from the phone's own (or the official ROM's) partition images.

usage: python -I vendor\get_firmware.py <input folder> <output folder>

The input folder holds, for example from an official alioth fastboot ROM or from your own phone (docs\BUILD.md):
  modem.img       modem partition      (also called NON-HLOS.bin)     audio DSP, sensor DSP and video firmware
  bluetooth.img   bluetooth partition  (also called BTFM.bin)         Bluetooth firmware
  vendor\         files from the vendor partition:  firmware\a650_zap.*, firmware\cs35l41-dsp1-spk-prot*revb2*  and  etc\sensors\{config\*.json}

The firmware is signed by Xiaomi for this phone and must not be redistributed, so it is not in this repository.
"""
import hashlib, json, os, shutil, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
SPLIT = {'adsp': 'qcadsp8250.mbn', 'slpi': 'qcslpi8250.mbn', 'venus': 'venus.mbn'}
TESTED = 'V14.0.8.0.TKHCNXM'   # MIUI 14, Android 13: the firmware the hashes in firmware.json belong to
AMP = {'cs35l41_spk_prot.wmfw': 'cs35l41-dsp1-spk-prot-revb2.wmfw', 'cs35l41_top.bin': 'cs35l41-dsp1-spk-prot-RCV-revb2.bin', 'cs35l41_bottom.bin': 'cs35l41-dsp1-spk-prot-revb2.bin'}
PLAIN = ('htbtfw10.tlv', 'htbtfw20.tlv', 'htnv10.bin', 'htnv20.bin')


class Fat16:
    """minimal read-only FAT12/16 reader (long names, subfolders)"""
    def __init__(self, path):
        self.f = open(path, 'rb'); b = self.f.read(4096)
        if b[510:512] != b'\x55\xaa':
            raise ValueError(path + ' is not a FAT image')
        self.bps, self.spc, rsv, nf, rent, tot, _, fsz = struct.unpack_from('<HBHBHHBH', b, 11)
        tot = tot or struct.unpack_from('<I', b, 32)[0]
        self.root = (rsv + nf * fsz) * self.bps; self.rootlen = rent * 32
        self.data = self.root + -(-self.rootlen // self.bps) * self.bps
        self.fat = self._at(rsv * self.bps, fsz * self.bps)
        self.wide = (tot - self.data // self.bps) // self.spc >= 4085

    def _at(self, off, n):
        self.f.seek(off); return self.f.read(n)

    def _next(self, c):
        if self.wide:
            v, = struct.unpack_from('<H', self.fat, c * 2); return v if v < 0xFFF8 else None
        v, = struct.unpack_from('<H', self.fat, c * 3 // 2); v = v >> 4 if c & 1 else v & 0xFFF
        return v if v < 0xFF8 else None

    def read(self, c, size=None):
        out = bytearray(); cb = self.bps * self.spc
        while c and c >= 2 and (size is None or len(out) < size):
            out += self._at(self.data + (c - 2) * cb, cb); c = self._next(c)
        return bytes(out if size is None else out[:size])

    def _dir(self, d):
        lfn = {}
        for i in range(0, len(d) - 31, 32):
            e = d[i:i + 32]
            if e[0] == 0: break
            if e[0] == 0xE5: lfn = {}; continue
            if e[11] == 0x0F:
                lfn[e[0] & 0x3F] = (e[1:11] + e[14:26] + e[28:32]).decode('utf-16le', 'replace').split('\0')[0]; continue
            n, x = e[:8].decode('latin1').rstrip(), e[8:11].decode('latin1').rstrip()
            name = ''.join(lfn[k] for k in sorted(lfn)) or (n + '.' + x if x else n); lfn = {}
            yield name.lower(), e[11], struct.unpack_from('<H', e, 26)[0], struct.unpack_from('<I', e, 28)[0]

    def walk(self, d=None, pre=''):
        for name, attr, c, size in self._dir(self._at(self.root, self.rootlen) if d is None else d):
            if attr & 8 or name in ('.', '..'): continue
            if attr & 16: yield from self.walk(self.read(c), pre + name + '/')
            else: yield pre + name, c, size


def squash(mdt, part, whole=True):
    """<name>.mdt (ELF + program headers + hashes) + <name>.bNN -> one ELF file"""
    if mdt[:5] == b'\x7fELF\x01':
        off, = struct.unpack_from('<I', mdt, 28); es, n = struct.unpack_from('<HH', mdt, 42); f = lambda p: struct.unpack_from('<I', mdt, p + 4) + struct.unpack_from('<I', mdt, p + 16)
    elif mdt[:5] == b'\x7fELF\x02':
        off, = struct.unpack_from('<Q', mdt, 32); es, n = struct.unpack_from('<HH', mdt, 54); f = lambda p: struct.unpack_from('<Q', mdt, p + 8) + struct.unpack_from('<Q', mdt, p + 32)
    else:
        raise ValueError('not a split ELF image')
    out = bytearray(mdt if whole else mdt[:off + es * n])   # whole: keep the .mdt's tail in the gap, as in the tested files
    for i in range(n):
        o, size = f(off + es * i)
        if not size: continue
        b = part(i)
        if b is None: raise ValueError(f'segment {i} is missing')
        if len(b) < size: raise ValueError(f'segment {i} is too short')
        if len(out) < o + size: out += b'\0' * (o + size - len(out))
        out[o:o + size] = b[:size]
    return bytes(out)


def main(src, dst):
    os.makedirs(dst, exist_ok=True); tested = json.load(open(os.path.join(HERE, 'firmware.json'))); got = {}
    up = lambda *n: next((p for p in (os.path.join(src, x) for x in n) if os.path.exists(p)), None)
    img = {}
    for p in (up('modem.img', 'modem_a.img', 'NON-HLOS.bin'), up('bluetooth.img', 'bluetooth_a.img', 'BTFM.bin')):
        if p:
            fs = Fat16(p); img.update({os.path.basename(n): (fs, c, s) for n, c, s in fs.walk()})
    get = lambda n: img[n][0].read(*img[n][1:]) if n in img else None
    for n, out in SPLIT.items():
        if get(n + '.mdt'): got[out] = squash(get(n + '.mdt'), lambda i, n=n: get(f'{n}.b{i:02d}'))
    for n in PLAIN:
        if get(n): got[n] = get(n)
    v = up('vendor') or src; zap = lambda e: os.path.join(v, 'firmware', 'a650_zap.' + e); rd = lambda p: open(p, 'rb').read() if os.path.exists(p) else None
    if rd(zap('mdt')): got['a650_zap.mbn'] = squash(rd(zap('mdt')), lambda i: rd(zap(f'b{i:02d}')), False)
    elif rd(zap('elf')): got['a650_zap.mbn'] = rd(zap('elf'))
    for n, f in AMP.items():
        if rd(os.path.join(v, 'firmware', f)): got[n] = rd(os.path.join(v, 'firmware', f))
    for n, b in got.items(): open(os.path.join(dst, n), 'wb').write(b)
    cfg = os.path.join(v, 'etc', 'sensors', 'config'); js = sorted(f for f in os.listdir(cfg) if f.endswith('.json')) if os.path.isdir(cfg) else []
    if js:
        shutil.rmtree(os.path.join(dst, 'sensors'), True); os.makedirs(os.path.join(dst, 'sensors'))
        for f in js: shutil.copyfile(os.path.join(cfg, f), os.path.join(dst, 'sensors', f))
    ok = True
    for n, h in tested.items():
        s = 'MISSING' if n not in got else 'same as tested' if hashlib.sha256(got[n]).hexdigest() == h else f'not tested with this version (tested: {TESTED}), continuing anyway; please report whether it works'
        ok &= n in got; print(f'{n:22} {s}')
    print(f'{"sensors":16} {len(js)} configuration files' if js else f'{"sensors":16} MISSING'); return ok and bool(js)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    sys.exit(0 if main(sys.argv[1], sys.argv[2]) else 'Some firmware is missing, see above.')
