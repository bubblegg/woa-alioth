r"""Compile every driver of this repository for ARM64 (unsigned) into <out>\sys.

usage: python -I build\build_drivers.py [out dir, default out] [driver ...]
"""
import glob, os, sys
import xml.etree.ElementTree as ET
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import toolchain as T

# driver -> extra import libraries (relative to the WDK's km\ARM64 library folder)
DRIVERS = {'f3batt': ['battc.lib'], 'f3typec': [r'ucm\1.0\UcmCxStub.lib'], 'f3wdt': [], 'f3pcie': [], 'f3tsens': [], 'f3vts': [],
           'f3ptcc': [], 'cs35l41amp': [], 'ft3658spi': [], 'spi5stub': [], 'f3uart': [r'sercx\2.0\sercxstubs.lib'], 'f3bt': [], 'f3ipcc': [],
           'f3cdc': ['wdmsec.lib'], 'f3sector': ['fltMgr.lib']}
FILTERS = ('f3sector',)   # file system filters: no KMDF
NS = {'m': 'http://schemas.microsoft.com/developer/msbuild/2003'}


def build_small(name, out):
    src = os.path.join(T.REPO, 'drivers', name); od = os.path.join(out, 'obj', name); os.makedirs(od, exist_ok=True)
    objs = []
    for c in sorted(glob.glob(src + r'\*.c')):
        o = os.path.join(od, os.path.splitext(os.path.basename(c))[0] + '.obj')
        rc, t = T.run([T.CL] + T.CFLAGS + ['/W4', '/WX', '/wd4201'] + ['/I' + p for p in T.SYS_INC] +
                      ['/D' + d for d in T.DEFS + ['POOL_NX_OPTIN=1']] + ['/Fo' + o, c], os.path.basename(c))
        if rc:
            sys.exit(f'{name}: compile failed\n{t}')
        objs.append(o)
    libs = [T.KMLIB + '\\' + l for l in ('BufferOverflowFastFailK.lib', 'ntoskrnl.lib', 'hal.lib')] + \
           ([] if name in FILTERS else [T.KMDFLIB + r'\WdfLdr.lib', T.KMDFLIB + r'\WdfDriverEntry.lib']) + [T.KMLIB + '\\' + l for l in DRIVERS[name]]
    return T.link(od, name, objs, libs, entry='GsDriverEntry' if name in FILTERS else 'FxDriverEntry')


def build_pep(out):
    """QualcommPEP (QcPep8250.vcxproj, Release|ARM64) without the Visual Studio WDK toolset: tracewpp + cl + link."""
    proj = os.path.join(T.REPO, 'drivers', 'pep', 'qcpep8250'); od = os.path.join(out, 'obj', 'pep'); os.makedirs(od, exist_ok=True)
    root = ET.parse(os.path.join(proj, 'QcPep8250.vcxproj')).getroot()
    cfg = "'$(Configuration)|$(Platform)'=='Release|ARM64'"
    clc = [g for g in root.findall('m:ItemDefinitionGroup', NS) if g.get('Condition', '').replace(' ', '') == cfg][0].find('m:ClCompile', NS)
    split = lambda k: [x for x in clc.find('m:' + k, NS).text.split(';') if x and '%(' not in x]
    incs = [od if x == '$(IntDir)' else os.path.normpath(os.path.join(proj, x)) for x in split('AdditionalIncludeDirectories')]
    scan = clc.find('m:WppScanConfigurationData', NS).text.replace('$(MSBuildProjectDirectory)', proj)
    srcs = []
    for it in root.iter('{%s}ClCompile' % NS['m']):
        if not it.get('Include'):
            continue
        s = os.path.normpath(os.path.join(proj, it.get('Include'))); on = it.find('m:ObjectFileName', NS); w = it.find('m:WppEnabled', NS)
        o = os.path.basename(on.text.replace('$(IntDir)', '')) if on is not None else os.path.splitext(os.path.basename(s))[0] + '.obj'
        srcs.append((s, os.path.join(od, o), w is not None and w.text == 'true'))
    rc, t = T.run([T.TRACEWPP, '-km', f'-cfgdir:{T.WPPCFG}', f'-odir:{od}', f'-scan:{scan}', '-p:' + clc.find('m:WppModuleName', NS).text,
                   '-gen:{km-WdfDefault.tpl}*.tmh'] + [s for s, _, w in srcs if w])
    if rc:
        sys.exit('pep: tracewpp failed\n' + t)
    flags = T.CFLAGS + ['/W3', '/WX-'] + ['/I' + p for p in incs + T.SYS_INC] + ['/D' + d for d in T.DEFS + split('PreprocessorDefinitions')]

    def one(a):
        s, o, w = a
        return (s,) + T.run([T.CL] + flags + (['/DENABLE_WPP_RECORDER=1'] if w else []) + ['/Fo' + o, s], os.path.basename(s))
    with ThreadPoolExecutor(os.cpu_count()) as ex:
        bad = [f'{s}\n{t}' for s, rc, t in ex.map(one, srcs) if rc]
    if bad:
        sys.exit('pep: compile failed\n' + '\n'.join(bad))
    libs = [T.KMLIB + '\\' + l for l in ('BufferOverflowFastFailK.lib', 'ntoskrnl.lib', 'hal.lib', 'wmilib.lib')] + \
           [T.KMDFLIB + r'\WdfLdr.lib', T.KMDFLIB + r'\WdfDriverEntry.lib', T.KMLIB + r'\wpprecorder.lib']
    return T.link(od, 'qcpep', [o for _, o, _ in srcs], libs, ['/pdbcompress'])


def main():
    T.check()
    out = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(T.REPO, 'out')); want = sys.argv[2:] or list(DRIVERS) + ['pep']
    dst = os.path.join(out, 'sys'); os.makedirs(dst, exist_ok=True)
    with ThreadPoolExecutor(4) as ex:
        for f in ex.map(lambda n: build_pep(out) if n == 'pep' else build_small(n, out), want):
            b = open(f, 'rb').read(); open(os.path.join(dst, os.path.basename(f)), 'wb').write(b)
            print(f'built {os.path.basename(f):16} {len(b):8} bytes')


if __name__ == '__main__':
    main()
