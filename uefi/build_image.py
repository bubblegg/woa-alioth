r"""Build the alioth boot image: the public Mu-Silicium v4.2 image + our DSDT and CSRT + a FACS table (hibernation).

usage: python -I uefi\build_image.py <Mu-alioth-0.img of the Mu-Silicium v4.2 release> <out.img>

The ACPI tables are carried as patches against the ones inside that image, so nothing of it is redistributed here.
"""
import hashlib, os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__)); sys.path[:0] = [HERE, os.path.join(os.path.dirname(HERE), 'build')]
import f3delta as D
import extract_tables

BASE = 'da5abc2b5a311723'      # Mu-alioth-0.img, Mu-Silicium v4.2 release (SHA-256, first 16 digits)
RESULT = 'e1121d5c075659dc'    # the image this project is tested with
h = lambda b: hashlib.sha256(b).hexdigest()


def build(src, out):
    img = open(src, 'rb').read()
    if h(img)[:16] != BASE:
        sys.exit(f'{src} is not the Mu-Silicium v4.2 image Mu-alioth-0.img (SHA-256 {h(img)[:16]}..., expected {BASE}...)')
    t = extract_tables.tables(img)
    with tempfile.TemporaryDirectory() as tmp:
        cur = src
        for sig in ('DSDT', 'CSRT'):
            aml = os.path.join(tmp, sig + '.aml'); nxt = os.path.join(tmp, sig + '.img')
            open(aml, 'wb').write(D.apply(t[sig], open(os.path.join(HERE, sig + '.f3d'), 'rb').read()))
            subprocess.run([sys.executable, '-I', os.path.join(HERE, 'transplant_acpi.py'), cur, aml, nxt], check=True, stdout=subprocess.DEVNULL)
            cur = nxt
        nxt = os.path.join(tmp, 'FACS.img'); subprocess.run([sys.executable, '-I', os.path.join(HERE, 'add_facs.py'), cur, nxt], check=True, stdout=subprocess.DEVNULL); cur = nxt
        r = open(cur, 'rb').read()
    if h(r)[:16] != RESULT:
        sys.exit(f'image differs from the tested one ({h(r)[:16]}, expected {RESULT}); not written')
    open(out, 'wb').write(r); print(f'{out}: {len(r)} bytes, identical to the tested image')


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    build(sys.argv[1], sys.argv[2])
