"""Cross-reference check for moving one Device between DSDTs.

usage: python -I aml_refs.py <donor.aml> <target.aml> DEV
- root paths (\\_SB.XXXX...) used inside the donor's DEV and whether the target defines their first segments
- paths into DEV (\\_SB.DEV.YYYY / DEV.YYYY) used in the target outside DEV and whether the donor's DEV defines YYYY
"""
import importlib.util, os, re, sys

spec = importlib.util.spec_from_file_location('cc', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'compare_crs.py'))
cc = importlib.util.module_from_spec(spec); spec.loader.exec_module(cc)
donor, target, dev = open(sys.argv[1], 'rb').read(), open(sys.argv[2], 'rb').read(), sys.argv[3]
dd = cc.devices(donor)[dev][0]; td = cc.devices(target)[dev][0]
dbody = donor[dd['start']:dd['end']]
SEG = rb'[A-Z_][A-Z0-9_]{3}'


def defined(b):
    """4-char names defined by Device/Name/Method/OperationRegion/Field-unit-ish ops (approximation)."""
    s = set()
    for m in re.finditer(rb'(?:\x5b\x82[\x00-\xff]{1,4}?|\x08|\x14[\x00-\xff]{1,4}?|\x5b\x80|\x5b\x01|\x5b\x84[\x00-\xff]{1,4}?)\\?\^*(' + SEG + rb')', b):
        s.add(m.group(1))
    return s


tdef = defined(target); ddef = defined(dbody)
# root paths: '\' then DualNamePrefix 0x2E (2 segs) / MultiNamePrefix 0x2F n (n segs) / single seg
paths = set()
for m in re.finditer(rb'\\(\x2e(' + SEG + rb')(' + SEG + rb')|\x2f([\x02-\x06])((?:' + SEG + rb')+)|(' + SEG + rb'))', dbody):
    if m.group(2): segs = [m.group(2), m.group(3)]
    elif m.group(4):
        n = m.group(4)[0]; raw = m.group(5)[:4 * n]; segs = [raw[i:i + 4] for i in range(0, len(raw), 4)]
    else: segs = [m.group(6)]
    paths.add(tuple(s.decode() for s in segs))
print(f'== root paths used inside donor {dev} ({len(paths)}):')
missing = 0
for p in sorted(paths):
    ok = all(s.encode() in tdef or s in ('_SB_', '_PR_', '_GPE') for s in p[:2])
    if not ok or p[1:2] == (dev,): pass
    flag = 'ok' if ok else 'NOT DEFINED in target'
    if not ok: missing += 1
    print(f'   \\{".".join(p):<40} {flag}')
print(f'   -> {missing} path(s) whose first segments the target does not define')
# references into DEV from the rest of the target
rest = target[:td['start']] + target[td['end']:]
into = set(m.group(1).decode() for m in re.finditer(dev.encode() + rb'(' + SEG + rb')', rest))
print(f'== names used as {dev}.XXXX outside {dev} in the target: {sorted(into)}')
for n in sorted(into): print(f'   {dev}.{n}: {"defined in donor " + dev if n.encode() in ddef else "MISSING in donor " + dev}')
print('donor', dev, 'body', len(dbody), 'bytes; target', dev, 'body', td['end'] - td['start'])
