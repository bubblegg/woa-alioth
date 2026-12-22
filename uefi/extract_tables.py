r"""Read the ACPI tables out of a Mu-Silicium boot image.

usage: python -I uefi\extract_tables.py <image> [folder to write <SIG>.aml files to]
"""
import hashlib, lzma, os, struct, sys, zlib


def _lzma(b):
    for head in (b[:13], b[:5] + b'\xff' * 8):     # second form: images written by transplant_acpi.py
        try:
            return lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(head + b[13:13 + (16 << 20)])
        except lzma.LZMAError:
            pass


def tables(img):
    """{signature: table bytes}; SSDTs and other repeated signatures get a number appended"""
    k, = struct.unpack_from('<I', img, 8); page, = struct.unpack_from('<I', img, 36)
    fd = zlib.decompressobj(31).decompress(img[page:page + k]); q = -1
    while True:
        q = fd.find(b'\x5d\x00\x00', q + 1)
        if q < 0:
            raise ValueError('no ACPI tables found')
        d = _lzma(fd[q:])
        if d and b'DSDT' in d:
            break
    out = {}
    for i in range(4, len(d) - 36, 4):     # each table is a RAW section: 3-byte size, 0x19, table
        s = d[i:i + 4]
        if d[i - 1] == 0x19 and s.isalnum() and s.upper() == s:
            n, = struct.unpack_from('<I', d, i + 4)     # checksums may still be 0 here, the firmware fills them in
            if int.from_bytes(d[i - 4:i - 1], 'little') == n + 4 and i + n <= len(d):
                sig = s.decode(); out[sig if sig not in out else f'{sig}{sum(x[:4] == sig for x in out)}'] = d[i:i + n]
    return out


if __name__ == '__main__':
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    for sig, b in tables(open(sys.argv[1], 'rb').read()).items():
        print(f'{sig:6} {len(b):7} {hashlib.sha256(b).hexdigest()[:16]}')
        if len(sys.argv) > 2:
            os.makedirs(sys.argv[2], exist_ok=True); open(os.path.join(sys.argv[2], sig + '.aml'), 'wb').write(b)
