#!/usr/bin/env python3
"""fetch_toolchain.py <folder> [--headers] [--accept-license]: the toolchain folder of the Windows driver builds.

Downloads Microsoft's compiler, headers and libraries from Microsoft (735 MB, 3 GB unpacked) and checks each file. Then it
makes the rest: test signers of your own, the catalog helper, and a Wine folder with wine-mono for Inf2Cat.
--headers leaves that rest out: enough for the user-mode graphics drivers. What is there already stays as it is.
Needs curl; without --headers also git, gcc, make, openssl, osslsigncode and Wine 10 (WINE= for another one)."""
import base64, hashlib, os, shlex, shutil, subprocess, sys, zipfile, zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from urllib.parse import unquote

VS = 'https://download.visualstudio.microsoft.com/download/pr/'
VC = 'Microsoft.VC.14.44.17.14.'
LIBS, HEAD, TOOLS = '67cf767c-5e71-47c2-a54a-cd5631e28942', 'c610cd8c-801b-44b8-a80a-82cc382aeb43', '68398668-2749-47a9-a7be-0f777acfa4bf'
CRT, CL, SDK, WDK = 'tmp/vita-rtw-sdk/crt', 'tmp/vita-native-wdk/msvc', 'tmp/vita-rtw-sdk', 'tmp/vita-rtw-wdk'
VSIX = [(HEAD, 'CRT.Headers.base', '852382a9aa73502b7849c1bcadfb603ba7175c4e8b60e6aba03c7de711d4ece5', CRT),
        (LIBS, 'CRT.ARM64.Desktop.base', 'ba1aeca6d6470d2b3b318ec7bffb3e61f9a736cfb76d8a7d18e004a8e7c26651', CRT),
        (LIBS, 'CRT.ARM64.Store.base', '57ece91747be72fdd9ed0c39b83225011c8afba6b6f616a23ace54d0522f79e9', CRT),
        (LIBS, 'CRT.x64.Desktop.base', 'f01f701a7bcd9587a340898c851424f6a52bb913a70c185ff0d5bf0288c5831a', CRT),
        (LIBS, 'CRT.x64.Store.base', '9135b03c0df53c7a0aa9bef7230a1c2ff4263a0ee7baa7e419d034f484f6bb56', CRT),
        (LIBS, 'CRT.x86.Desktop.base', 'e4dc8ef4551d621501295d2175c890788368d8f8a218401c7c96405d31cb8e41', CRT),
        (LIBS, 'CRT.x86.Store.base', 'd29d5bd117b1b3a4485a9172d57180417adcb47e004d492b47e031d4c2933dd5', CRT),
        (TOOLS, 'Tools.HostX64.TargetARM64.base', '471d30fd528753f375b233749648bda09078f79722d48b411279014b71bb7910', CL),
        (TOOLS, 'Tools.HostX64.TargetARM64.Res.base.enu', '1188ea791eb00361c46d1f25fd044e110181afb4796c8ce2380923c98b4bed50', CL)]
NUGET = [('microsoft.windows.sdk.cpp', '10.0.26100.1', 'b4730a467a8f29145fc0136b2b3f626767e985f6aa6e32f1352953c38d6ff5d2', SDK),
         ('microsoft.windows.sdk.cpp.arm64', '10.0.26100.1', 'e0d6e5e019e28d92f24c9807afb04ad9e95ec685a1f742c30c3c7fe5abd0a109', SDK),
         ('microsoft.windows.sdk.cpp.x64', '10.0.26100.1', '7670843ddee568ca1e89b0feb36046ede6a3df5dbf5fa0106ec2eee9e8224e38', SDK),
         ('microsoft.windows.sdk.cpp.x86', '10.0.26100.1', '8cdb82aef5cbec569fad2d50413b9d7faf5b8b8f5b5b06c8ebe294ef77a0258a', SDK),
         ('microsoft.windows.wdk.arm64', '10.0.26100.6584', 'e705b2a63eab891def8f98087666f93e8f21da8e3b5def81a624b83fef5bdae9', WDK)]
FILES = [(f'{VS}{build}/{sha}/{VC}{name}.vsix', sha, to, ('Contents/VC/Tools/',)) for build, name, sha, to in VSIX]
FILES += [(f'https://api.nuget.org/v3-flatcontainer/{n}/{v}/{n}.{v}.nupkg', sha, to, ('c/Include/', 'c/um/', 'c/ucrt/', 'c/Lib/') + (('c/bin/10.0.26100.0/x86/',) if to == WDK else ()))
          for n, v, sha, to in NUGET]
MONO = ('https://dl.winehq.org/wine/wine-mono/9.4.0/wine-mono-9.4.0-x86.msi', 'cf6173ae94b79e9de13d9a74cdb2560a886fc3d271f9489acb1cfdbd961cacb2')
CATGEN = ('https://github.com/LINBIT/generate-cat-file.git', '65ebf4de79a42b0a1104fbef37b1c207ff13e1e9')
# An unsigned driver catalog with blank hashes and names: the form add_catalog of build_vitarmi.py fills in
CATALOG = ('eNrFkj9Lw1AUxc99eY02pm2GggoSMoiDSrmvLRUcBME/dSiFigiC1MGKgoMUqavNkNHPEPw6Ik6ufggXRRx8qVHTIrQ41Ht5kBzu7+ac8NiXU2Z6MagGLxmaEKFvvLNvvAoileOMmT4KqtQypKAUtP'
           '5kppdMkuSvWKRHH7R0x7ZpxaJNJB0M1HSmWGGlu1cHnE2MG72tee6+SQ9DSnUf2flhhaHENXg5oZByec6dxBbOcI6WkA6BpHXy+apXcLlveoHnXRt17GIdl7rbMZEtYhUKjII+mjr8pgRJVecazySU'
           'HFuGSIWhvI38qIGfNjwXd59HCX8/GN4fT/i9vvDbvJnwIWj2z6FvZP7XoJ1/yjm6ofHcurDNF7yWJCVzwZURGRNeE50ewWjqZQ3UUEFZPzf08lL05UIf77HrWqhiHzvYQOnL6SmutNfjKCs+ABCJdH'
           'U=')
LICENCE = """These downloads are Microsoft's and come with Microsoft's licence terms:
  Visual Studio Build Tools   https://go.microsoft.com/fwlink/?LinkId=2179911
  Windows SDK                 https://aka.ms/WinSDKLicenseURL
  Windows Driver Kit          the licence in https://www.nuget.org/packages/Microsoft.Windows.WDK.ARM64
"""

args = [a for a in sys.argv[1:] if not a.startswith('--')]
opts = set(sys.argv[1:]) - set(args)
if len(args) != 1 or opts - {'--headers', '--accept-license'}: sys.exit(__doc__)
top = Path(args[0]).absolute()


def run(*a, **k): subprocess.run([str(x) for x in a], check=True, **k)


def fetch(url, sha):
    f = top / 'dl' / url.rsplit('/', 1)[1]
    good = lambda p: hashlib.sha256(p.read_bytes()).hexdigest() == sha
    if f.exists() and good(f): return f
    part = f.with_name(f.name + '.part')
    run('curl', '-fL', '--retry', '3', '-sS', '-o', part, url)
    if not good(part): sys.exit(f'{url}: another checksum than expected')
    part.rename(f)
    return f


def unpack(item):
    url, sha, to, wanted = item
    f, base = fetch(url, sha), (top / to).resolve()
    with zipfile.ZipFile(f) as z:
        for i in z.infolist():
            name = unquote(i.filename)
            if i.is_dir() or not name.startswith(wanted): continue
            t = (base / name).resolve()
            if not t.is_relative_to(base): sys.exit(f'{f}: {name}')
            t.parent.mkdir(parents=True, exist_ok=True)
            with z.open(i) as a, open(t, 'wb') as b: shutil.copyfileobj(a, b)
    f.unlink()
    (top / '.have' / sha[:16]).touch()
    print('  ' + url.rsplit('/', 1)[1], flush=True)


for d in ('dl', '.have'): (top / d).mkdir(parents=True, exist_ok=True)
if not (top / '.gitignore').exists(): (top / '.gitignore').write_text('*\n')   # never into a repository
missing = [i for i in FILES if not (top / '.have' / i[1][:16]).exists()]
if missing:
    print(LICENCE)
    if '--accept-license' not in opts and (not sys.stdin.isatty() or input('Do you accept them? yes/no: ').strip().lower() not in ('y', 'yes')):
        sys.exit('Not accepted, nothing downloaded. (--accept-license answers this in a script.)')
    print(f'Downloading {len(missing)} files into {top}')
    with ThreadPoolExecutor(4) as pool: list(pool.map(unpack, missing))
# One folder as cross.py of the graphics drivers wants it, made of links
inc, crt = top / SDK / 'c/Include/10.0.26100.0', top / CRT / 'Contents/VC/Tools/MSVC/14.44.35207'
links = {'crt/include': crt / 'include', 'crt/lib': crt / 'lib', 'sdk/lib/um': top / SDK / 'c/um', 'sdk/lib/ucrt': top / SDK / 'c/ucrt',
         **{f'sdk/include/{n}': inc / n for n in ('ucrt', 'um', 'shared', 'winrt')}, **{f'wdk/{n}': top / WDK / 'c/Include/10.0.26100.0' / n for n in ('um', 'shared')}}
for name, target in links.items():
    l = top / 'winsdk' / name
    if l.exists(): continue
    if not target.is_dir(): sys.exit(f'{target} is missing')
    l.parent.mkdir(parents=True, exist_ok=True)
    l.symlink_to(os.path.relpath(target, l.parent))

for l in (top / 'winsdk').glob('*/lib/**/', recurse_symlinks=True):   # libraries are asked for in lower case
    for f in l.iterdir():
        if f.name != f.name.lower() and not (l / f.name.lower()).exists(): (l / f.name.lower()).symlink_to(f.name)
h = top / WDK / 'c/Include/wdf/kmdf/1.33/wdfrequest.h'   # C++ wants the type its forward declaration has
s = h.read_bytes()
if b'enum _WDF_REQUEST_TYPE {' in s:
    h.write_bytes(s.replace(b'enum _WDF_REQUEST_TYPE {', b'enum _WDF_REQUEST_TYPE\r\n#ifdef __cplusplus\r\n    : int\r\n#endif\r\n{'))

if '--headers' not in opts:
    wine = shutil.which(os.environ.get('WINE', 'wine'))
    for t in ('git', 'gcc', 'make', 'openssl', 'osslsigncode'):
        if not shutil.which(t): sys.exit(f'{t} is missing')
    if not wine: sys.exit('Wine is missing (WINE= names another one)')
    cat = top / 'tmp/vita-full-catgen'   # strip-pe-image: a PE file as Authenticode hashes it
    if not (cat / 'strip-pe-image').exists():
        run('git', 'init', '-q', cat)
        run('git', '-C', cat, 'fetch', '-q', '--depth', '1', *CATGEN); run('git', '-C', cat, 'checkout', '-q', 'FETCH_HEAD')
        run('make', '-s', '-C', cat, 'strip-pe-image')
    signer = top / 'tmp/vita-full-hardware'
    for f, name, usage in ((signer / 'code-sign', 'Windows driver test', 'codeSigning'),   # your own signers: keep the .key files to yourself
                           (top / 'halext-keys/halext-test', 'HAL extension test', 'codeSigning,1.3.6.1.4.1.311.61.5.1')):
        if f.with_suffix('.key').exists(): continue
        f.parent.mkdir(parents=True, exist_ok=True)
        run('openssl', 'req', '-x509', '-newkey', 'rsa:3072', '-sha256', '-nodes', '-days', '3650', '-subj', f'/CN={name}', '-keyout', f'{f}.key', '-out', f'{f}.pem',
            '-addext', 'basicConstraints=critical,CA:FALSE', '-addext', 'keyUsage=critical,digitalSignature', '-addext', f'extendedKeyUsage={usage}', stderr=subprocess.DEVNULL)
        f.with_suffix('.key').chmod(0o600)
        run('openssl', 'x509', '-in', f'{f}.pem', '-outform', 'DER', '-out', f'{f}.cer')
    form = signer / 'es8323-original.cat'
    if not form.exists(): form.write_bytes(zlib.decompress(base64.b64decode(''.join(CATALOG))))
    ossl = top / 'tmp/vita-rtw-wine/root/usr/bin/osslsigncode'
    if not ossl.exists():
        ossl.parent.mkdir(parents=True, exist_ok=True); ossl.symlink_to(shutil.which('osslsigncode'))
    sh = top / 'wine/wine.sh'
    if not sh.exists():
        sh.parent.mkdir(exist_ok=True)
        sh.write_text(f'''#!/bin/sh
# Runs its arguments with Wine, in a Wine folder of its own.
export WINEPREFIX="${{WINEPREFIX:-{top}/wine/prefix}}" WINEDEBUG="${{WINEDEBUG:--all}}"
unset DISPLAY WAYLAND_DISPLAY
exec {shlex.quote(wine)} "$@"
''')
        sh.chmod(0o755)
    if not (top / 'wine/prefix/drive_c/windows/mono').exists():
        print('Setting up Wine')
        msi = fetch(*MONO)
        env = {**os.environ, 'WINEPREFIX': str(top / 'wine/prefix')}
        run(sh, 'wineboot', '-i', env={**env, 'WINEDLLOVERRIDES': 'mscoree='}, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        run(sh, 'msiexec', '/i', 'Z:' + str(msi).replace('/', '\\'), '/qn', env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        msi.unlink()
if not any((top / 'dl').iterdir()): (top / 'dl').rmdir()
print(f'ready: {top}')
