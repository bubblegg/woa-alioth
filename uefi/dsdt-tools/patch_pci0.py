"""Same-length AML patch for Wi-Fi: PCI0._STA ignores PRP0 (always 0x0F) and PCI0._CCA returns 0 (non-coherent DMA, as on pipa).
usage: python -I patch_pci0.py <in.aml> <out.aml>
"""
import sys
src, dst = sys.argv[1], sys.argv[2]
d = bytearray(open(src, 'rb').read())
print('PRP0 refs at', [hex(i) for i in range(len(d)) if d[i:i + 4] == b'PRP0'])
dev = d.find(b'\x5b\x82')
pci = -1
i = d.find(b'PCI0')
while i >= 0:
    if d[i - 4:i - 2] == b'\x5b\x82' or d[i - 3:i - 1] == b'\x5b\x82' or d[i - 5:i - 3] == b'\x5b\x82':
        pci = i; break
    i = d.find(b'PCI0', i + 1)
assert pci > 0, 'Device(PCI0) not found'
print('Device(PCI0) name at', hex(pci))
old = b'\x93PRP0\x01'
j = d.find(old, pci)
assert 0 < j < pci + 0x400, hex(j)
d[j:j + 6] = b'\x93\x0b\x01\x00\x0a\x01'          # LEqual(0x0001, 0x01)
print('_STA test patched at', hex(j))
k = d.find(b'_CCA\x00\xa4\x01', pci)
assert 0 < k < pci + 0x400, hex(k)
d[k + 6] = 0x00                                   # Return(Zero)
print('_CCA patched at', hex(k))
for name in (b'PRP1', b'PRP2'):                      # PCI1/PCI2: unpowered controllers, never present
    o = b'\x93' + name + b'\x01'
    m = d.find(o)
    assert m > 0, name
    while m > 0:
        d[m:m + 6] = b'\x93\x0b\x01\x00\x0a\x00'  # LEqual(0x0001, 0x00) = false
        print(name.decode(), 'test patched at', hex(m))
        m = d.find(o, m + 1)
d[9] = 0; d[9] = (-sum(d)) & 0xFF
assert sum(d) & 0xFF == 0
open(dst, 'wb').write(d)
print('ok', len(d))
