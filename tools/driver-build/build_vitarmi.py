# The toolchain paths, Wine runner, catalog writer and signer that the driver build of both boards
# (build.py) and the other build scripts import. Run by itself it is the first version of that build:
# vitarmi with Microsoft's ARM64 cl/link under Wine.
# WOA_TOOLCHAIN is the toolchain folder (README.md); code-sign.pem and .key in it are your own test signer.
from copy import deepcopy
from dataclasses import dataclass
from datetime import datetime, timezone
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import uuid
import xml.etree.ElementTree as ET

VERSION = '1.0.0.13'
top = Path(os.environ.get('WOA_TOOLCHAIN', Path(os.environ.get('WOA_ROOT', Path(__file__).resolve().parents[3])) / 'vita-toolchain'))
drivers = Path(__file__).resolve().parents[2] / 'drivers'
source = drivers / 'input/vitarmi'
stage = top / 'tmp/vita-upstream-wdk'
build = stage / 'build/vitarmi'
package = stage / 'package/vitarmi'
wdk = top / 'tmp/vita-rtw-wdk/c'
sdk = top / 'tmp/vita-rtw-sdk/c/Include/10.0.26100.0'
crt = next((top / 'tmp/vita-rtw-sdk/crt').rglob('excpt.h')).parent
km = wdk / 'Include/10.0.26100.0/km'
lib = wdk / 'Lib/10.0.26100.0/km/ARM64'
tools = next((top / 'tmp/vita-native-wdk/msvc').rglob('cl.exe')).parent
inf2cat = wdk / 'bin/10.0.26100.0/x86/Inf2Cat.exe'
runner = os.environ.get('VITA_WINE_RUNNER', str(top / 'wine/wine.sh'))
osslsign = str(top / 'tmp/vita-rtw-wine/root/usr/bin/osslsigncode')
strip = str(top / 'tmp/vita-full-catgen/strip-pe-image')
pem = top / 'tmp/vita-full-hardware/code-sign.pem'
key = top / 'tmp/vita-full-hardware/code-sign.key'
template_cat = top / 'tmp/vita-full-hardware/es8323-original.cat'


def win(path):
    return 'Z:' + str(path).replace('/', '\\')


def wine(executable, arguments, log, timeout=600, check=True):
    with log.open('w') as f:
        proc = subprocess.run(['bash', runner, str(executable), *arguments],
                              stdout=f, stderr=subprocess.STDOUT, timeout=timeout)
    if check and proc.returncode:
        raise RuntimeError(f'{log.name}: {log.read_text(errors="replace")[-2400:]}')
    return proc.returncode


def kmdf_minor(project):
    match = re.search(r'<KMDF_VERSION_MINOR>(\d+)<', project.read_text())
    return match.group(1) if match else '33'


def compile_and_link():
    if build.exists():
        shutil.rmtree(build)
    build.mkdir(parents=True)
    project = source / 'vitarmi.vcxproj'
    minor = kmdf_minor(project)
    inf_kmdf = re.search(r'KmdfLibraryVersion\s*=\s*1\.(\d+)', (source / 'vitarmi.inf').read_text()).group(1)
    assert minor == inf_kmdf, f'vcxproj KMDF 1.{minor} vs INF KMDF 1.{inf_kmdf}'
    wdf = wdk / f'Lib/wdf/kmdf/ARM64/1.{minor}'
    includes = [km, wdk / f'Include/wdf/kmdf/1.{minor}', km / 'spb/1.0', km / 'crt', sdk / 'shared',
                wdk / 'Include/10.0.26100.0/shared', sdk / 'um', crt, sdk / 'ucrt']
    files = [source / e.attrib['Include'].replace('\\', '/')
             for e in ET.parse(project).findall('.//{*}ClCompile') if 'Include' in e.attrib]
    flags = ['/nologo', '/c', '/kernel', '/Zl', '/O2', '/GS', '/guard:cf', '/Zc:wchar_t', '/GR-', '/W4',
             '/D_ARM64_', '/D_ARM64_WINAPI_PARTITION_DESKTOP_SDK_AVAILABLE=1', '/D_KERNEL_MODE',
             '/D_WIN32_WINNT=0x0A00', '/DNTDDI_VERSION=0x0a00000c', '/DKMDF_VERSION_MAJOR=1',
             f'/DKMDF_VERSION_MINOR={minor}', '/DSPB_VERSION_MAJOR=1', '/DSPB_VERSION_MINOR=0', '/std:c11']
    objects = []
    for file in files:
        obj = build / f'{file.stem}.obj'
        wine(tools / 'cl.exe', [*flags, *[f'/I{win(d)}' for d in includes], win(file), '/Fo' + win(obj)],
             build / f'{file.stem}.log')
        objects.append(obj)
    libs = [wdf / 'wdfdriverentry.lib', wdf / 'wdfldr.lib'] + [lib / x for x in
            ['bufferoverflowfastfailk.lib', 'ntoskrnl.lib', 'hal.lib', 'libcntpr.lib', 'vhfkm.lib', 'ntstrsafe.lib']]
    wine(tools / 'link.exe',
         ['/nologo', '/machine:arm64', '/driver', '/subsystem:native,10.00', '/osversion:10.0',
          '/entry:FxDriverEntry', '/nodefaultlib', '/dynamicbase', '/nxcompat', '/guard:cf', '/opt:ref',
          '/opt:icf', '/release', '/out:' + win(build / 'vitarmi.sys'), *map(win, objects), *map(win, libs)],
         build / 'link.log')
    for log in build.glob('*.log'):
        text = log.read_text(errors='replace')
        if re.search(r'\b(warning|error) [A-Z]*\d{4}', text):
            print(f'--- {log.name}\n{text.strip()}')
    print(f'vitarmi: compiled {len(files)} files with cl.exe (KMDF 1.{minor}) and linked', flush=True)


# ---- catalog writer (sign-local.py) ----
@dataclass
class Tlv:
    tag: int
    data: object

    @classmethod
    def read(cls, data, offset=0):
        tag = data[offset]
        length = data[offset + 1]
        offset += 2
        if length & 0x80:
            width = length & 0x7f
            length = int.from_bytes(data[offset:offset + width], 'big')
            offset += width
        end = offset + length
        assert end <= len(data)
        if not tag & 0x20:
            return cls(tag, data[offset:end]), end
        children = []
        while offset < end:
            entry, offset = cls.read(data, offset)
            children.append(entry)
        return cls(tag, children), end

    def der(self):
        if isinstance(self.data, list):
            children = [item.der() for item in self.data]
            if self.tag == 0x31:
                children.sort()
            data = b''.join(children)
        else:
            data = self.data
        length = len(data)
        field = bytes([length]) if length < 128 else length.to_bytes((length.bit_length() + 7) // 8, 'big')
        if length >= 128:
            field = bytes([0x80 | len(field)]) + field
        return bytes([self.tag]) + field + data


def data_of(raw):
    item, end = Tlv.read(raw)
    assert end == len(raw)
    return item


original = data_of(template_cat.read_bytes())
inner = lambda root: root.data[1].data[0]
baseline = inner(original).data[2].data[1].data[0]
templates = baseline.data[4].data
assert [len(x.data[0].data) for x in templates] == [32, 32, 20, 20]
os_attribute = baseline.data[5].data[0].data[0]
attr_template = baseline.data[5].data[0].data[1]
name_oid = attr_template.data[0].data

# Pick each member template by what it is, not by its position. The
# template catalog lists its members in hash order (as every catalog
# must), so position says nothing about the file type: es8323's SHA-1
# entries happen to come INF first, and taking them by index gave the
# .sys file's SHA-1 entry the flat-file member type and the INF's the
# PE-image type. The member type is the context tag inside the
# CAT_MEMBERINFO2 attribute (1.3.6.1.4.1.311.12.2.3): [0] for a PE image,
# [2] for a flat file.
MEMBERINFO2_OID = bytes.fromhex('2b0601040182370c0203')


def member_is_pe(member):
    for attribute in member.data[1].data:
        if attribute.data[0].data == MEMBERINFO2_OID:
            return attribute.data[1].data[0].tag == 0x80
    raise AssertionError('catalog member without CAT_MEMBERINFO2')


member_templates = {(member_is_pe(t), len(t.data[0].data) == 32): t for t in templates}
assert len(member_templates) == 4, 'template catalog lacks a member kind'


def add_catalog(files, hardware, output):
    root = deepcopy(original)
    signed_data = inner(root)
    signed_data.data = signed_data.data[:3] + [Tlv(0x31, [])]
    ctl = signed_data.data[2].data[1].data[0]
    ctl.data[1].data = uuid.uuid4().bytes_le
    ctl.data[2].data = datetime.now(timezone.utc).strftime('%y%m%d%H%M%SZ').encode()
    ctl.data[4].data = []
    for file in files:
        pe = file.suffix.lower() in ('.sys', '.dll', '.exe')
        content = subprocess.check_output([strip, file]) if pe else file.read_bytes()
        for modern in (True, False):
            member = deepcopy(member_templates[(pe, modern)])
            digest = (hashlib.sha256(content) if modern else hashlib.sha1(content)).digest()
            member.data[0].data = digest
            for attribute in member.data[1].data:
                if attribute.data[0].data == name_oid:
                    triple = attribute.data[1].data[0].data
                    if triple[0].data.decode('utf-16be') == 'File':
                        triple[2].data = (file.name.lower() + '\0').encode('utf-16le')
                elif (len(attribute.data[1].data[0].data) == 2 and
                      attribute.data[0].data == templates[0].data[1].data[-1].data[0].data):
                    attribute.data[1].data[0].data[1].data[1].data = digest
            assert digest in member.der()
            assert member_is_pe(member) == pe
            ctl.data[4].data.append(member)
    # Windows looks members up by hash in a list it expects sorted by the
    # hash bytes; every catalog Inf2Cat writes is in that order. Ours were
    # in file order, and pnputil /add-driver then reported 0xE000024B
    # ("Catalog did not contain file hash") for an INF whose hash was there.
    ctl.data[4].data.sort(key=lambda member: member.data[0].data)
    attrs = [deepcopy(os_attribute)]
    for idx, device in enumerate(hardware, start=1):
        attribute = deepcopy(attr_template)
        data = data_of(attribute.data[1].data)
        data.data[0].data = ('HWID' + str(idx)).encode('utf-16be')
        data.data[2].data = (device.lower() + '\0').encode('utf-16le')
        attribute.data[1].data = data.der()
        attrs.append(attribute)
    ctl.data[5].data[0].data = attrs
    output.write_bytes(root.der())


def sign(before, after):
    subprocess.run([osslsign, 'sign', '-certs', pem, '-key', key, '-h', 'sha256', '-n',
                    'RG Vita Pro test drivers', '-in', before, '-out', after],
                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=True)


def make_package():
    if package.exists():
        shutil.rmtree(package)
    package.mkdir(parents=True)
    binary = build / 'vitarmi.sys'
    info = subprocess.check_output(['llvm-readobj-22', '--file-headers', '--coff-load-config', binary])
    assert b'IMAGE_FILE_MACHINE_ARM64' in info and b'IMAGE_DLL_CHARACTERISTICS_GUARD_CF' in info
    today = datetime.now(timezone.utc).strftime('%m/%d/%Y')
    text = (source / 'vitarmi.inf').read_text(encoding='ascii').replace('\r\n', '\n')
    text, count = re.subn(r'(?m)^DriverVer\s*=.*$', f'DriverVer   = {today},{VERSION}', text)
    assert count == 1
    inf = package / 'vitarmi.inf'
    inf.write_bytes(text.replace('\n', '\r\n').encode('ascii'))
    shutil.copyfile(source / 'LICENSE', package / 'LICENSE')
    models = [l.split(';', 1)[0] for l in text.splitlines() if not l.lstrip().startswith(';')]
    hwids = sorted(set(re.findall(r'ACPI\\[A-Z0-9_&]+', '\n'.join(models), re.I)))
    assert hwids == ['ACPI\\RKCP0A12'], hwids
    sys_out = package / 'vitarmi.sys'
    sign(binary, sys_out)

    # Inf2Cat's signability test passes or fails before it tries to write
    # the catalog, which is the step Wine cannot finish.
    log = build / 'inf2cat.log'
    wine(inf2cat, ['/driver:' + win(package), '/os:10_NI_ARM64', '/verbose'], log, check=False)
    report = log.read_text(errors='replace').replace('\r', '')
    assert 'Signability test complete' in report, report[-2000:]
    assert 'Errors:\nNone' in report and 'Warnings:\nNone' in report, report[-2000:]
    for stray in package.glob('*.cat'):
        stray.unlink()

    files = [inf, sys_out]
    raw = build / 'vitarmi.unsigned.cat'
    catalog = package / 'vitarmi.cat'
    add_catalog(files, hwids, raw)
    sign(raw, catalog)
    for args in (['-in', catalog], ['-in', sys_out], ['-catalog', catalog, '-in', sys_out]):
        out = subprocess.check_output([osslsign, 'verify', '-CAfile', pem, *args])
        assert b'Succeeded' in out, out[-800:]
    blob = catalog.read_bytes()
    for file in files:
        body = subprocess.check_output([strip, file]) if file.suffix == '.sys' else file.read_bytes()
        assert hashlib.sha256(body).digest() in blob, file
        assert (file.name.lower() + '\0').encode('utf-16le') in blob, file
    print(f'vitarmi {VERSION}: Inf2Cat 10_NI_ARM64 clean; signed catalog and driver verified', flush=True)
    for p in sorted(package.iterdir()):
        print(f'  {p.name} {p.stat().st_size} {hashlib.sha256(p.read_bytes()).hexdigest()[:16]}')


if __name__ == '__main__':
    steps = sys.argv[1:] or ['build', 'package']
    if 'build' in steps:
        compile_and_link()
    if 'package' in steps:
        make_package()
