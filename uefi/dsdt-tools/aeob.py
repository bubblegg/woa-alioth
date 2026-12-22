"""AEOB (ACPI_EVAL_OUTPUT_BUFFER, signature 'AeoB') decode / encode for Qualcomm PEP resource descriptors such as
qcsmmu's SMMC.bin.

usage: python -I aeob.py dump <file>
Format: u32 'AeoB', u32 total length, u32 top-level argument count, then ACPI_METHOD_ARGUMENTs:
u16 type (0 integer, 1 string, 2 buffer, 3 package), u16 data length, data (padded to 4 bytes? see pad()).
"""
import struct, sys

T_INT, T_STR, T_BUF, T_PKG = 0, 1, 2, 3


def arg_size(dl):
    # ACPI_METHOD_ARGUMENT_LENGTH(DataLength) = 4 + max(DataLength, sizeof(ULONG))
    return 4 + max(dl, 4)


def parse_args(b, off, end, depth=0):
    out = []
    while off < end:
        t, dl = struct.unpack_from('<HH', b, off)
        data = b[off + 4: off + 4 + dl]
        if t == T_PKG:
            val = parse_args(b, off + 4, off + 4 + dl, depth + 1)
        elif t == T_INT:
            val = int.from_bytes(data, 'little')
        elif t == T_STR:
            val = data.rstrip(b'\0').decode('latin1')
        else:
            val = bytes(data)
        out.append((t, val))
        off += arg_size(dl)
    return out


def decode(b):
    sig, length, count = struct.unpack_from('<4sII', b, 0)
    assert sig == b'AeoB', sig
    return parse_args(b, 12, length), count


def enc_arg(t, v):
    if t == T_PKG:
        data = b''.join(enc_arg(*a) for a in v)
    elif t == T_INT:
        data = struct.pack('<Q', v)          # qcsmmu's SMMC.bin always uses 8-byte integers
    elif t == T_STR:
        data = v.encode('latin1') + b'\0'
    else:
        data = bytes(v)
    dl = len(data)
    return struct.pack('<HH', t, dl) + data + b'\0' * (max(dl, 4) - dl)


def encode(args):
    body = b''.join(enc_arg(*a) for a in args)
    return struct.pack('<4sII', b'AeoB', 12 + len(body), len(args)) + body


def show(args, ind=0):
    for t, v in args:
        if t == T_PKG:
            print(' ' * ind + '{'); show(v, ind + 2); print(' ' * ind + '}')
        elif t == T_INT:
            print(' ' * ind + hex(v))
        elif t == T_STR:
            print(' ' * ind + repr(v))
        else:
            print(' ' * ind + 'buf ' + v.hex())


if __name__ == '__main__' and sys.argv[1] == 'dump':
    raw = open(sys.argv[2], 'rb').read()
    args, cnt = decode(raw)
    show(args)
    again = encode(args)
    print('top count', cnt, 'length', len(raw), 're-encode identical' if again == raw else f're-encode DIFFERS ({len(again)})')

