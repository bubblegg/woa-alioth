"""Find %tokens% that an INF uses but does not define in [Strings], and REG_* constants with a wrong value.
usage: python -I build\\inf_check.py <folder or .inf>..."""
import sys, os, re
OK = {'REG_SZ': 0, 'REG_BINARY': 1, 'REG_DWORD': 0x10001, 'REG_MULTI_SZ': (0x10000, 0x10008), 'REG_EXPAND_SZ': 0x20000, 'REG_NONE': 0x20001,
      'FLG_ADDREG_TYPE_SZ': 0, 'FLG_ADDREG_BINVALUETYPE': 1, 'FLG_ADDREG_TYPE_DWORD': 0x10001, 'FLG_ADDREG_TYPE_MULTI_SZ': 0x10000, 'FLG_ADDREG_TYPE_EXPAND_SZ': 0x20000}
def text(p):
    b = open(p, 'rb').read()
    return b.decode('utf-16') if b[:2] in (b'\xff\xfe', b'\xfe\xff') else b.decode('utf-8-sig', 'replace')
def strip(l):
    q = False; o = ''
    for c in l:
        if c == '"': q = not q
        if c == ';' and not q: break
        o += c
    return o
bad = files = 0
for a in sys.argv[1:]:
    ps = [a] if a.lower().endswith('.inf') else [os.path.join(d, f) for d, _, fs in os.walk(a) for f in fs if f.lower().endswith('.inf')]
    for p in sorted(ps):
        files += 1; sec = ''; defs = {}; use = {}
        for i, l in enumerate(text(p).splitlines(), 1):
            l = strip(l).strip(); m = re.match(r'\[([^\]]+)\]', l)
            if m: sec = m.group(1).lower(); continue
            if sec.startswith('strings'):
                m = re.match(r'"?([^"=]+?)"?\s*=\s*(.*)', l)
                if m: defs[m.group(1).strip().lower()] = m.group(2).strip().strip('"')
                continue
            for t in re.findall(r'%([^%\s]+)%', l):
                if not t.isdigit(): use.setdefault(t.lower(), []).append((i, t, l[:90]))
        for t, u in sorted(use.items()):
            if t not in defs and t.lower() not in ('systemroot', 'windir', 'driverdata', 'systemdrive', 'programfiles', 'programdata'):
                bad += 1; print(f'{p}: %{u[0][1]}% NOT DEFINED, used {len(u)}x, first line {u[0][0]}: {u[0][2]}')
        for n, v in OK.items():
            d = defs.get(n.lower())
            if d is not None:
                try: x = int(d, 0)
                except ValueError: x = None
                if x not in (v if isinstance(v, tuple) else (v,)): bad += 1; print(f'{p}: {n} = {d}, expected {v}')
print(f'{files} INF files, {bad} problems')
sys.exit(1 if bad else 0)
