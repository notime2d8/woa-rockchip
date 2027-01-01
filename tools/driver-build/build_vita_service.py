#!/usr/bin/env python3
# Build a Vita Pro Windows service (user-mode ARM64, no C runtime) on Linux
# with cl.exe under Wine and lld-link. The local SDK has headers but no user-mode import
# libraries, so those are generated here from the functions each DLL exports.
#   build_vita_service.py usb/vitausbc/service.c VitaUsbCPower.exe
#   build_vita_service.py input/rk806pwrkey/vitapwrhold/vitapwrhold.c vitapwrhold.exe
# Sources are named from drivers/. Output goes to out/services in this repository.
import os
from pathlib import Path
import subprocess
import sys

repo = Path(__file__).resolve().parents[2]
drivers = repo / 'drivers'
top = Path(os.environ.get('WOA_TOOLCHAIN', Path(os.environ.get('WOA_ROOT', Path(__file__).resolve().parents[3])) / 'vita-toolchain'))
sdk = top / 'tmp/vita-rtw-sdk/c/Include/10.0.26100.0'
crt = next((top / 'tmp/vita-rtw-sdk/crt').rglob('excpt.h')).parent
out = repo / 'out/services'
# Wine's sandbox can only write under /tmp: compile there.
scratch = Path('/tmp/vita-service-build')
tools = next((top / 'tmp/vita-native-wdk/msvc').rglob('cl.exe')).parent
runner = os.environ.get('VITA_WINE_RUNNER', str(top / 'wine/wine.sh'))


def win(path):
    return 'Z:' + str(path).replace('/', '\\')
IMPORTS = {
    'KERNEL32': ['CancelIoEx', 'CloseHandle', 'CreateEventW', 'CreateFileW', 'CreateProcessW', 'DeviceIoControl', 'ExitProcess',
                 'FlushFileBuffers', 'GetCurrentProcess', 'GetExitCodeProcess', 'GetFileSize', 'GetLocalTime', 'GetOverlappedResult',
                 'GetFirmwareEnvironmentVariableW', 'GetLastError', 'GetSystemDirectoryW',
                 'GetTickCount', 'GetTickCount64', 'GetWindowsDirectoryW', 'ResetEvent', 'SetEvent', 'SetLastError',
                 'Sleep', 'WaitForMultipleObjects', 'WaitForSingleObject', 'WriteFile', 'lstrcatW',
                 'lstrcpyW', 'lstrlenW'],
    'ADVAPI32': ['AdjustTokenPrivileges', 'InitiateShutdownW', 'InitiateSystemShutdownExW', 'LookupPrivilegeValueW', 'OpenProcessToken', 'RegCloseKey',
                 'RegGetValueW', 'RegOpenKeyExW', 'RegQueryValueExW', 'RegSetValueExW',
                 'RegisterServiceCtrlHandlerExW', 'SetServiceStatus', 'StartServiceCtrlDispatcherW'],
    'CFGMGR32': ['CM_Get_Device_Interface_ListW', 'CM_Get_Device_Interface_List_SizeW', 'CM_Register_Notification',
                 'CM_Unregister_Notification'],
}
# clang may still call these for struct copies and zero fills.
SHIM = r'''
typedef unsigned long long size_t;
void *memset(void *d, int c, size_t n) { volatile unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, size_t n) { volatile unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }
/* cl leaves these as calls in C mode at this optimisation level. */
long VitaCompareExchange(long volatile *d, long x, long c) __asm__("_InterlockedCompareExchange");
long VitaExchange(long volatile *d, long v) __asm__("_InterlockedExchange");
long VitaCompareExchange(long volatile *d, long x, long c) { return __sync_val_compare_and_swap(d, c, x); }
long VitaExchange(long volatile *d, long v) { return __atomic_exchange_n(d, v, __ATOMIC_SEQ_CST); }
'''


def main(source, name, dest=None):
    source = drivers / source
    out_dir = Path(dest) if dest else out
    work = out_dir / (Path(name).stem + '.build')
    work.mkdir(parents=True, exist_ok=True)
    libs = []
    for dll, functions in IMPORTS.items():
        definition = work / f'{dll}.def'
        definition.write_text(f'LIBRARY {dll}.dll\nEXPORTS\n' + ''.join(f'  {f}\n' for f in functions))
        lib = work / f'{dll}.lib'
        subprocess.run(['llvm-dlltool-22', '-m', 'arm64', '-d', definition, '-l', lib], check=True)
        libs.append(lib)
    # A service with its own shim.c (vitapwrhold) uses it instead of the generic one.
    shim = source.parent / 'shim.c'
    if not shim.exists():
        shim = work / 'shim.c'
        shim.write_text(SHIM)
    # cl.exe under Wine compiles the service: the SDK headers refer to each
    # other in mixed case, which only a case-insensitive file system resolves.
    scratch.mkdir(parents=True, exist_ok=True)
    objects = [scratch / (Path(name).stem + '.obj'), work / 'shim.obj']
    includes = [f'/I{win(d)}' for d in (sdk / 'um', sdk / 'shared', sdk / 'ucrt', crt)]
    log = scratch / (Path(name).stem + '.cl.log')
    with log.open('w') as f:
        proc = subprocess.run(['bash', runner, str(tools / 'cl.exe'), '/nologo', '/c', '/O1', '/Oi', '/GS-', '/Zl',
                               '/W4', '/DVITA_SERVICE_NO_CRT', '/DUNICODE', '/D_UNICODE', '/D_ARM64_',
                               '/std:c11', *includes, win(source), '/Fo' + win(objects[0])],
                              stdout=f, stderr=subprocess.STDOUT, timeout=600)
    text = log.read_text(errors='replace')
    if proc.returncode or ' error ' in text:
        sys.exit(text[-3000:])
    for line in text.splitlines():
        if 'warning' in line:
            print('  ' + line.strip()[:200])
    subprocess.run(['clang-22', '--target=aarch64-pc-windows-msvc', '-O2', '-c', '-ffreestanding',
                    '-fno-builtin', '-fno-stack-protector', shim, '-o', objects[1]], check=True)
    exe = out_dir / name
    subprocess.run(['lld-link-22', '/machine:arm64', '/subsystem:console,6.00', '/entry:ServiceEntry',
                    '/nodefaultlib', '/dynamicbase', '/nxcompat', '/opt:ref', '/opt:icf', '/release',
                    f'/out:{exe}', *objects, *libs], check=True)
    info = subprocess.check_output(['llvm-readobj-22', '--file-headers', '--coff-imports', exe], text=True)
    assert 'IMAGE_FILE_MACHINE_ARM64' in info and 'IMAGE_SUBSYSTEM_WINDOWS_CUI' in info
    used = sorted(line.split()[1] for line in info.splitlines() if line.strip().startswith('Symbol:'))
    print(f'{name}: {exe.stat().st_size} bytes, imports {", ".join(used)}')


if __name__ == '__main__':
    main(*sys.argv[1:4])
