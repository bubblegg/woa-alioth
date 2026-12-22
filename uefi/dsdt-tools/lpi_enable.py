"""Enable _LPI idle states in a compiled DSDT by flipping their Flags integer from Zero to One (same length).

usage: python -I lpi_enable.py <in.aml> <out.aml> <off,off,...>     (hex AML offsets of the flags integers,
                                                                    from lpi_compare.py's "@flags 0x.../1")
2026-12-08: C3 (DSDT_pci0dep_s0w0_c3.aml) then C4 (..._c3c4.aml) re-enabled; the pep2 DSDT had set them to 0.
"""
import sys
src, dst, offs = sys.argv[1], sys.argv[2], [int(x, 16) for x in sys.argv[3].split(',')]
t = bytearray(open(src, 'rb').read()); assert sum(t) & 0xFF == 0
for o in offs:
    assert t[o] == 0x00, hex(o)   # ZeroOp -> OneOp (same length)
    t[o] = 0x01
t[9] = 0; t[9] = (-sum(t)) & 0xFF; assert sum(t) & 0xFF == 0
open(dst, 'wb').write(t); print('enabled', len(offs), 'state flags ->', dst)
