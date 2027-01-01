#!/usr/bin/env python3
"""Build, check and test-sign the Windows drivers of the boards.

    build.py BOARD [name ...]         vita, nova or odroid-m2; all of its drivers when no name is given
    build.py BOARD --list             names, versions and where each package goes
    build.py ... --out DIR            write DIR/package/<name> and DIR/build/<name> instead
                                      (for a check build: the board's packages stay as they are)

Each driver is compiled with Microsoft's ARM64 cl, armasm64 and link (MSVC 14.44,
WDK/SDK 10.0.26100) under the Wine of the toolchain folder, Inf2Cat-checked for
10_NI_ARM64, and catalogued and test-signed. Output: package/<name> (INF, SYS, CAT)
and build/<name> (objects and logs) in the driver's folder (DEST in the tables below).

Sources are never changed: a driver is built from a staged copy of its source tree,
and patches, the WPP stub and INF edits go to that copy only.

What differs from a Visual Studio build of the same sources: no version resource (the
toolchain has no rc.exe), WPP tracing compiled out where a driver uses it (no
tracewpp.exe: tools/nova-drivers/trace_stub.h replaces trace.h), DriverVer stamped here.

A rebuild is not byte-identical to the last one (the linker stamps the time). A package
that was tested on a board must not be rebuilt in place before it is copied on.
"""
from datetime import datetime, timezone
import hashlib
import importlib.util
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET

# WOA_ROOT (default: the folder this repository is in) also holds vita-toolchain, edk2-rk3588 and work, where packages
# go; WOA_TOOLCHAIN is another place for vita-toolchain, which fetch_toolchain.py makes.
home = Path(os.environ.get('WOA_ROOT', Path(__file__).resolve().parents[3]))
work = home / 'work'
here = Path(__file__).resolve().parent
tree = here.parent.parent                          # the one driver tree of both boards (branch vita-nova)
ours = tree / 'drivers'
nova_patches = tree / 'tools/nova-drivers'          # the Nova's patches for third-party sources, the WPP stub
refs = work / 'nova/refs'
wor = refs / 'Rockchip-Windows-Drivers/drivers'
FETCH = {   # other projects' sources, cloned at that commit when they are not there
    refs / 'if_re-win': ('https://github.com/coolstar/if_re-win', '2d2a45d628ccde51ec0bef75e97e176cfca880b1'),
    refs / 'Rockchip-Windows-Drivers': ('https://github.com/worproject/Rockchip-Windows-Drivers', 'e00e70dabe17c3e150ea2b06b5a2b640bf0552b6')}
nova_fw = home / 'edk2-rk3588/edk2-rockchip/Platform/Ameridroid/IndiedroidNova'

os.environ.setdefault('VITA_WINE_RUNNER', str(Path(os.environ.get('WOA_TOOLCHAIN', home / 'vita-toolchain')) / 'wine/wine.sh'))
_spec = importlib.util.spec_from_file_location('bv', here / 'build_vitarmi.py')
bv = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(bv)                         # toolchain paths, Wine runner, catalog writer

HALEXT_KEYS = work / 'vita/drivers/halext-keys'    # halext-test.pem, .key, .cer (not in git)
if not HALEXT_KEYS.exists():
    HALEXT_KEYS = bv.top / 'halext-keys'            # fetch_toolchain.py makes a pair there
SMC = ['sd/rk_sip_sdmmc_lib/rk_sip_sdmmc_lib.c', 'lib/arm_smc_lib/arm64/ArmSmc.asm']
SMC_INC = ['sd/rk_sip_sdmmc_lib', 'lib/arm_smc_lib']

# The sound driver (PortCls, three projects), the same source and version on both boards. It needs
# rk3xi2sbus 1.0.0.18 or later; pl330dma 1.0.0.16 lets a paused stream go on inside the buffer.
CSAUDIO = dict(dir='audio/csaudiork3x/Source/Main', inx='csaudiork3x.inx', version='1.0.1.12',
               projects=['audio/csaudiork3x/Source/Utilities/Utilities.vcxproj',
                         'audio/csaudiork3x/Source/Filters/Filters.vcxproj'],
               inc=['audio/csaudiork3x/Source/Inc', 'audio/csaudiork3x/Source/Utilities',
                    'audio/csaudiork3x/Source/Filters'],
               defines=['_USE_WAVERT_', '_USE_IPortClsRuntimePower', '_NEW_DELETE_OPERATORS_',
                        'DEBUG_LEVEL=DEBUGLVL_TERSE'],
               libs=['portcls.lib', 'stdunk.lib', 'ks.lib', 'ksguid.lib', 'ntstrsafe.lib', 'wdmguid.lib'])

# A driver: dir (in root), inx, version, libs, and where it applies:
#   kind      kmdf (default), wdm, prebuilt (ship the .sys as it is), inf (INF and catalog only) or
#             halext (a HAL extension: one C file, a kernel DLL, its own signer; build_halext below)
#   root      source tree to stage (default: the driver tree's drivers/); rev = build that commit of it
#   dest      folder that gets package/<name> and build/<name> (default: the board's DEST)
#   extra, projects, inc, km_inc, sdk_inc, defines, cflags, forced   more sources, include folders, flags
#   patches, wpp_stub, edits, stage_files, inx_edits               changes to the staged copy
#   (a patch given as a Path applies inside root; a name is one of the Nova's, from drivers/)
#   counters (manifest, header): write the header Microsoft's ctrpp makes from a counter manifest
#   version_header (file, macro): that header of the staged copy defines the macro as L"<version>"
#   wdf_section   add the KMDF section the INF lacks: (device section, service, section name)
#   sources, kmdf a driver without a .vcxproj: its source files and KMDF minor version
#   cer           add the signer's certificate to the package under this name
#   service       a helper program the INF installs: (source in the driver tree, exe name)
#   files, docs   more files of the driver's folder for the package: files are what the INF copies
#                 (firmware; in the catalog), docs are not (their licences)
#   check_imports check the package against the import lists of that Windows build (nova/drivers/ref-*)
# Bluetooth over a three-wire UART: one driver, an INF and Realtek's firmware files for each board's chip.
# firmware/fetch.sh in its folder downloads those.
RTKH5BT = dict(dir='bluetooth/rtkh5bt', version='0.1.0.3', kmdf='31',
               sources=['driver.c', 'uart.c', 'hci.c', 'btgpio.c', 'pdo.c', 'h5.c', 'rtlfw.c', 'rtkboot.c'],
               cflags=['/W4', '/wd5103', '/wd4324'], defines=['POOL_NX_OPTIN=1'], libs=['ntstrsafe.lib'],
               docs=['firmware/LICENCE.rtlwifi_firmware.txt'])

BOARDS = {
    # RG Vita Pro (RK3576). History of each version: git log of the driver's folder in the driver tree.
    'vita': dict(
        dest=work / 'vita/drivers', signer='RG Vita Pro test drivers',
        # Microsoft's helper functions for Interlocked* have no full barrier on processors without LSE atomics.
        cflags=['/forceInterlockedFunctions-'],
        defines=[], cpp=['/Zc:sizedDealloc-'], inf2cat_warnings=False,
        drivers={
            # Our own drivers (Notime2d8).
            'vitarmi': dict(dir='input/vitarmi', inx='vitarmi.inf', version='1.0.0.17', cflags=['/W4'],
                            libs=['vhfkm.lib', 'ntstrsafe.lib']),
            'vitapad': dict(dir='input/vitapad', inx='vitapad.inf', version='1.0.0.27', cflags=['/W4'],
                            libs=['vhfkm.lib', 'ntstrsafe.lib']),
            'vitabatt': dict(dir='power/vitabatt', inx='vitabatt.inf', version='0.2.3.0', cflags=['/W4'],
                             libs=['battc.lib', 'wmilib.lib']),
            'vitaacc': dict(dir='sensors/vitaacc', inx='vitaacc.inf', version='1.0.0.21', cflags=['/W4'],
                            libs=['vhfkm.lib', 'ntstrsafe.lib']),
            'vitausbc': dict(kind='wdm', dir='usb/vitausbc', inx='vitausbc.inf', version='0.4.0.3', cflags=['/W4'],
                             libs=[]),
            'vitacpufreq': dict(dir='power/vitacpufreq', inx='vitacpufreq.inf', version='1.0.0.29', cflags=['/W4'],
                                sources=['policy.c', 'driver.c', 'locks.c', 'smc.asm'],
                                kmdf='33', cer='vita-hardware.cer', libs=['ntstrsafe.lib']),

            # The drivers shared with other Rockchip boards.
            'es8323': dict(dir='audio/codecs/es8323', inx='es8323.inx', version='1.0.0.26',
                           wdf_section=('Es8323_Device.NT', 'es8323', 'ES8323_Wdf'),
                           libs=['ntstrsafe.lib', 'wdmguid.lib']),
            'rk3xspi': dict(dir='spi/rk3xspi', inx='rk3xspi.inf', version='1.0.0.17',
                            libs=['spb/1.0/spbcxstubs.lib']),
            'rk3xsaradc': dict(dir='adc/rk3xsaradc', inx='rk3xsaradc.inf', version='1.0.0.15',
                               libs=['vhfkm.lib', 'ntstrsafe.lib']),
            'rk3xi2c': dict(dir='i2c/rk3xi2c', inx='rk3xi2c.inx', version='1.0.0.22',
                            libs=['spb/1.0/spbcxstubs.lib', 'ntstrsafe.lib', 'wdmguid.lib']),
            'pl330dma': dict(dir='dma/pl330dma', inx='pl330dma.inx', version='1.0.0.17',
                             libs=['ntstrsafe.lib', 'wdmguid.lib']),
            # Install only together with csaudiork3x 1.0.1.10 or later (the interrupt hand-over changed).
            'rk3xi2sbus': dict(dir='audio/rk3xi2sbus', inx='rk3xi2sbus.inx', version='1.0.0.18',
                               libs=['ntstrsafe.lib', 'wdmguid.lib']),
            'rk3xgpio': dict(dir='gpio/rk3xgpio', inx='rk3xgpio.inx', version='1.0.0.3',
                             libs=['ksguid.lib', 'ntstrsafe.lib', 'msgpioclxstub.lib']),
            'csaudiork3x': dict(CSAUDIO),
            # Boot disk: install with reg add, never New-Item -Force on its Parameters key (0x7B), and the
            # WinPE boot.wim needs the same driver when UHS is on. 9.99.0.15 = .13 + a card busy for more
            # than 100 ms is waited for, asleep, as long as sdport allows (0015); .14 was withdrawn.
            'dwcmshc': dict(kind='wdm', dir='sd/dwcmshc', inx='dwcmshc.inx', version='9.99.0.19',
                            cflags=['/W4', '/std:c++17'], defines=['POOL_NX_OPTIN=1'], wpp_stub=True,
                            version_header=('driver_version.h', 'MSHC_DRIVER_VERSION_STRING'),
                            extra=SMC, inc=SMC_INC,   # the RK3588's clock and regulators (firmware calls)
                            cer='vita-hardware.cer', libs=['sdport.lib', 'ntstrsafe.lib']),
            # The internal eMMC, 52 MHz unless Services\dwcsdhc\Parameters\Hs200 = 1.
            'dwcsdhc': dict(kind='wdm', dir='sd/dwcsdhc', inx='dwcsdhc.inx', version='23.0.0.7', extra=SMC, inc=SMC_INC,
                            cer='vita-hardware.cer', libs=['sdport.lib', 'ntstrsafe.lib']),
            # Built with Microsoft cl/link like the rest: a clang-cl build failed to load (Kernel-PnP 219).
            # Bluetooth of the RTL8852BS, on UART6 (ACPI\RKCP8852).
            'rtkh5bt': dict(RTKH5BT, inx='rtkh5bt.inf', cer='RG-Vita-Pro-test-signer.cer',
                            files=['firmware/rtl8852bs_fw.bin', 'firmware/rtl8852bs_config.bin']),
            # The always-on timer the CPU idle states need (HAL extension, loaded by winload).
            'HalExtRk3576Timer': dict(kind='halext', dir='hal/HalExtRk3576Timer', inx='HalExtRk3576Timer.inf',
                                      version='1.0.0.1', cflags=['/W4']),
            'rkled': dict(dir='leds/rkled', inx='rkled.inf', version='1.0.0.2', libs=['ntstrsafe.lib']),
            # Name devices Windows needs no driver for; INF and catalog only.
            'rk3576-null': dict(kind='inf', dir='null', inx='rk3576-null.inf', version='1.0.9.0'),
            'malivop': dict(kind='inf', root=work / 'graphics/mali/wddm-mali/drivers', dir='maliwddm',
                            inx='malivop.inf', version='1.0.1.0'),
            # V383_LOG("text") with no arguments needs the traditional preprocessor (as msbuild uses).
            'vdpu383': dict(dir='video/vdpu383', inx='vdpu383.inf', version='1.0.0.8',
                            cflags=['/Zc:preprocessor-'], libs=['ntstrsafe.lib']),
            # Its INF installs the VitaPowerKeyHold service. 1.0.0.16 is 1.0.0.15 with a 3 s hold in the INF.
            'rk806pwrkey': dict(dir='input/rk806pwrkey', inx='rk806pwrkey.inf', version='1.0.0.16',
                                service=('input/rk806pwrkey/vitapwrhold/vitapwrhold.c', 'vitapwrhold.exe'),
                                libs=['vhfkm.lib', 'ntstrsafe.lib']),
        }),
    # Indiedroid Nova (RK3588S). What the image takes from where: nova/drivers/make_image_packages.py.
    'nova': dict(
        dest=work / 'nova/drivers', signer='Indiedroid Nova test drivers',
        defines=['POOL_NX_OPTIN=1'], cpp=['/Zc:sizedDealloc-', '/std:c++17'], inf2cat_warnings=True,
        drivers={
            # The microSD boot disk: worproject's driver with the fixes of its RK3576 branch, and boot
            # start (DISM only installs a boot-start disk driver into an offline Windows; a demand-start
            # one is merely staged, which ends in bugcheck 0x7B).
            # The microSD boot disk: the driver tree's dwcmshc, as on the Vita. Clock, phases and regulators
            # go through the firmware on the RK3588 (rk_mshc_soc.h). The Wi-Fi controller stays with
            # dwmshcsdio below, so its ID is taken out of this INF.
            'dwcmshc': dict(kind='wdm', dir='sd/dwcmshc', inx='dwcmshc.inx', version='1.0.0.9',
                            cflags=['/W4', '/std:c++17'], defines=['POOL_NX_OPTIN=1'], wpp_stub=True,
                            version_header=('driver_version.h', 'MSHC_DRIVER_VERSION_STRING'),
                            extra=SMC, inc=SMC_INC,
                            inx_edits=[('%DWCMSHC_SDIO.DeviceDesc% = ROCKCHIP, ACPI\\RKCPFE2D\n', '')],
                            libs=['sdport.lib', 'ntstrsafe.lib']),
            # The same source for the SDIO controller (ACPI\RKCPFE2D, RTL8821CS Wi-Fi), with its own INF and
            # service, so that a Wi-Fi host can be tried without touching the boot disk's driver.
            # MSHC_SERVICE: the service its registry records and parameters go under.
            'dwmshcsdio': dict(kind='wdm', dir='sd/dwcmshc', version='0.1.0.10',
                               inx='dwmshcsdio.inx',
                               cflags=['/W4', '/std:c++17'], defines=['POOL_NX_OPTIN=1', 'MSHC_SERVICE=dwmshcsdio'],
                               wpp_stub=True,
                               version_header=('driver_version.h', 'MSHC_DRIVER_VERSION_STRING'),
                               extra=SMC, inc=SMC_INC, libs=['sdport.lib', 'ntstrsafe.lib']),
            # coolstar's Realtek PCIe Ethernet (NetAdapterCx 2.3, KMDF 1.23), for the RTL8111 on PCIe 2.0.
            # Patch 0001 keeps one address on boards whose chip has none, instead of a random one per start;
            # 0002 to 0005 are Meari-Prototype's fixes (MIT), 0006 is ours on top.
            'if_re': dict(root=refs / 'if_re-win', dir='.', inx='if_re.inx', version='1.0.0.5',
                          patches=['if_re-0001-keep-the-generated-address.patch',
                                   'if_re-0002-return-packets-of-a-cancelled-send-queue.patch',
                                   'if_re-0003-reset-only-when-the-link-changes.patch',
                                   'if_re-0004-multicast-filter.patch',
                                   'if_re-0005-rings-after-a-reset.patch'],
                          km_inc=['netcx/kmdf/adapter/2.3'], sdk_inc=['shared/netcx/shared/1.0'],
                          # evntrace.h (TraceLogging) is behind WINNT, which the WDK's MSBuild defines.
                          defines=['NETADAPTER_VERSION_MAJOR=2', 'NETADAPTER_VERSION_MINOR=3', 'WINNT=1'],
                          libs=['netcx/kmdf/adapter/2.3/netadaptercxstub.lib', 'ksecdd.lib', 'ntstrsafe.lib',
                                'wdmguid.lib']),
            # The 40-pin header: serial port (UART0, ACPI\RKCP3006), SPI1 (RKCP3007), PWM (RKCP3008).
            'rk3xuart': dict(dir='serial/rk3xuart', inx='rk3xuart.inf', version='0.1.0.3', km_inc=['sercx/2.0'],
                             inx_edits=[('RK3576 UART Installation Disk', 'Rockchip UART Installation Disk'),
                                        ('Rockchip RK3576 UART (40-pin header)', 'Rockchip UART (40-pin header)'),
                                        ('Rockchip RK3576 UART Driver', 'Rockchip UART Driver')],
                             libs=['sercx/2.0/sercxstubs.lib', 'ntstrsafe.lib']),
            # As on the Vita; until December 24, 2026 the Nova ran the ones of upstream's release 0.8.
            'rk3xi2c': dict(dir='i2c/rk3xi2c', inx='rk3xi2c.inx', version='1.0.0.22',
                            libs=['spb/1.0/spbcxstubs.lib', 'ntstrsafe.lib', 'wdmguid.lib']),
            'rk3xsaradc': dict(dir='adc/rk3xsaradc', inx='rk3xsaradc.inf', version='1.0.0.15',
                               libs=['vhfkm.lib', 'ntstrsafe.lib']),
            'rk3xgpio': dict(dir='gpio/rk3xgpio', inx='rk3xgpio.inx', version='1.0.0.3',
                             libs=['ksguid.lib', 'ntstrsafe.lib', 'msgpioclxstub.lib']),
            # The common INF binds RKCP3003, which is the I2S here: this package binds RKCP3007 only.
            'rk3xspi': dict(dir='spi/rk3xspi', inx='rk3xspi.inf', version='1.0.0.17',
                            inx_edits=[('RKSPI_Inst,ACPI\\RKCP3003', 'RKSPI_Inst,ACPI\\RKCP3007'),
                                       ('Binds ACPI\\RKCP3003. edk2-rk3588 gives the same\n; HID to its I2S '
                                        'controllers; the driver refuses any controller that is not\n'
                                        '; in spi_soc.h, and maps nothing for it.\n',
                                        'This package binds ACPI\\RKCP3007, the Indiedroid\n; Nova\'s header SPI; '
                                        'RKCP3003 is the I2S on that board, so it is not bound here.\n')],
                            libs=['spb/1.0/spbcxstubs.lib', 'ntstrsafe.lib']),
            'rk3xpwm': dict(root=ours / 'pwm/rk3xpwm', dir='.', inx='rk3xpwm.inx', version='0.1.0.1',
                            libs=['ntstrsafe.lib', 'wdmguid.lib']),
            # Names three devices Windows needs no driver for; an INF and nothing else.
            'novanull': dict(kind='inf', root=ours / 'null/novanull', dir='.', inx='novanull.inx', version='1.0.0.0'),
            # USB 2.0 hosts: Windows' own driver with one setting.
            'rkcp0d20-ehci': dict(kind='inf', dir='usb/rkcp0d20-ehci', inx='rkcp0d20-ehci.inf', version='1.0.166.0'),

            # Sound (nova/drivers/audio). The codec is worproject's with three patches; the other two are the
            # driver tree's, the same source and version numbers as the RG Vita Pro's.
            'es8323': dict(root=wor, dir='audio/codecs/es8323', inx='es8323.inx', version='1.0.0.3',
                           dest=work / 'nova/drivers/audio',
                           patches=['es8323-0001-nova-headset-microphone.patch',
                                    'es8323-0002-no-jack-interrupt.patch', 'es8323-0003-clear-handles.patch'],
                           libs=['ntstrsafe.lib', 'wdmguid.lib']),
            'csaudiork3x': dict(CSAUDIO, dest=work / 'nova/drivers/audio'),
            # The firmware's I2S devices are RKCP3003 here.
            'rk3xi2sbus': dict(dir='audio/rk3xi2sbus', inx='rk3xi2sbus.inx', version='1.0.0.18',
                               dest=work / 'nova/drivers/audio',
                               inx_edits=[('RK3XI2SBus_Device, ACPI\\RKCP3004', 'RK3XI2SBus_Device, ACPI\\RKCP3003')],
                               libs=['ntstrsafe.lib', 'wdmguid.lib']),

            # The driver tree's, as on the RG Vita Pro; the numbers stay above the image's ci package.
            'pl330dma': dict(dir='dma/pl330dma', inx='pl330dma.inx', version='1.1.0.3',
                             dest=work / 'nova/drivers/work/woa-out',
                             libs=['spb/1.0/spbcxstubs.lib', 'ntstrsafe.lib', 'wdmguid.lib']),
            # The eMMC host, a boot disk driver like dwcmshc. The image's ci package is 22.17.31.30; this adds
            # HS400 (or HS200), on by default on the Nova; Services\dwcsdhc\Parameters\NoFastEmmc = 1 turns it off.
            'dwcsdhc': dict(kind='wdm', dir='sd/dwcsdhc', inx='dwcsdhc.inx', version='23.0.0.7',
                            dest=work / 'nova/drivers/work/woa-out', extra=SMC, inc=SMC_INC,
                            libs=['sdport.lib', 'ntstrsafe.lib']),
            'rkohci': dict(dir='usb/rkohci', inx='rkohci.inf', version='23.0.0.3',
                           dest=work / 'nova/drivers/work/woa-out', km_inc=['ucx/1.6'],
                           libs=['ucx/1.6/ucxstub.lib', 'ntstrsafe.lib', 'wdmguid.lib']),
            # V383_LOG("text") with no arguments needs the traditional preprocessor (as msbuild uses).
            'vdpu383': dict(dir='video/vdpu383', inx='vdpu383.inf', version='23.0.0.5',
                            dest=work / 'nova/drivers/work/woa-out',
                            cflags=['/Zc:preprocessor-'], libs=['ntstrsafe.lib', 'wdmguid.lib']),

            # The video encoder. Its device needs the firmware's AcpiVenc at 1, the Nova's default. The programs for it:
            # tools/rkvencmft/build.sh.
            'rkvenc': dict(dir='video/rkvenc', inx='rkvenc.inf', version='0.1.0.1',
                           dest=work / 'nova/drivers/work/woa-out', libs=['ntstrsafe.lib', 'wdmguid.lib']),

            # GPU and NPU speed for RK3588 Control (tools/rkcontrol).
            'rkclock': dict(root=ours / 'power/rkclock', dir='.', inx='rkclock.inx', version='1.0.0.13',
                            extra=['RkSmc.asm'], libs=['ntstrsafe.lib', 'wdmguid.lib']),
            # USB-C power, data role and DisplayPort (nova/drivers/usbc2). The register header is the firmware's.
            'novausbcpd': dict(root=ours / 'usb/novausbcpd', dir='.', inx='novausbcpd.inx', version='1.0.0.8',
                               dest=work / 'nova/drivers/usbc2', cflags=['/W4'], defines=['POOL_ZERO_DOWN_LEVEL_SUPPORT=1'],
                               stage_files=[(nova_fw / 'Include/NovaUsbcI2c.h', 'NovaUsbcI2c.h')],
                               check_imports='ref-26300', libs=['ntstrsafe.lib', 'wdmguid.lib']),

            # RTL8821CS on UART9 (ACPI\RKCP8821). The image has the build of November 29 (kit/drivers/rtkh5bt).
            'rtkh5bt': dict(RTKH5BT, inx='rtkh5bt-rtl8821cs.inf',
                            files=['firmware/rtl8821cs_fw.bin', 'firmware/rtl8821cs_config.bin']),
        }),
    # Hardkernel ODROID-M2 (RK3588S). Only what the Nova's packages do not have; the image takes the rest from those.
    'odroid-m2': dict(
        dest=work / 'odroid-m2/drivers', signer='ODROID-M2 test drivers',
        defines=['POOL_NX_OPTIN=1'], cpp=['/Zc:sizedDealloc-', '/std:c++20'], inf2cat_warnings=True,
        drivers={
            # The RK3588's own Ethernet (GMAC1, ACPI\RKCP6543). NetAdapterCx 2.1: Windows 11.
            'dwc_eqos': dict(dir='net/dwc_eqos', inx='dwc_eqos.inf', version='1.0.0.2',
                             counters=('dwc_eqos_perf.man', 'dwc_eqos_perf.h'),
                             km_inc=['netcx/kmdf/adapter/2.1'], sdk_inc=['shared/netcx/shared/1.0'],
                             defines=['NETADAPTER_VERSION_MAJOR=2', 'NETADAPTER_VERSION_MINOR=1', 'WINNT=1'],
                             libs=['netcx/kmdf/adapter/2.1/netadaptercxstub.lib', 'ksecdd.lib', 'ntstrsafe.lib',
                                   'wdmguid.lib']),
            # The headphone jack's codec; the sound itself is the Nova's rk3xi2sbus and csaudiork3x.
            'es8316': dict(dir='audio/codecs/es8316', inx='es8316.inx', version='1.0.0.1', libs=['ntstrsafe.lib']),
            # The power button. The same package is for the Nova: both have the RK806 behind TF-A.
            'rk806pwrkey': dict(dir='input/rk806pwrkey', inx='rk806pwrkey-rk3588.inf', version='1.0.0.17',
                                defines=['PK_SMC=1'], extra=SMC[1:], inc=SMC_INC[1:],
                                libs=['vhfkm.lib', 'ntstrsafe.lib']),
        }),
}


def sign(signer, before, after):
    subprocess.run([bv.osslsign, 'sign', '-certs', bv.pem, '-key', bv.key, '-h', 'sha256', '-n', signer,
                    '-in', before, '-out', after], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=True)


def project_sources(project):
    base = project.parent
    return [(base / e.attrib['Include'].replace('\\', '/')).resolve()
            for e in ET.parse(project).findall('.//{*}ClCompile') if 'Include' in e.attrib]


def check_logs(name, out, own):
    """Errors and linker warnings fail the build; compiler warnings in the driver's own files are shown."""
    bad = 0
    for log in sorted(out.glob('*.log')):
        if log.name == 'inf2cat.log':
            continue
        for line in log.read_text(errors='replace').splitlines():
            if re.search(r'\b(fatal )?error [A-Z]*\d{4}', line) or re.search(r'warning LNK\d{4}', line):
                print(f'  {name}/{log.name}: {line.strip()[:220]}')
                bad += 1
            elif re.search(r'warning C\d{4}', line) and 'C4117' not in line and own in line and '\\km\\' not in line \
                    and '\\shared\\' not in line and 'command line' not in line:
                print(f'  {name}/{log.name}: {line.strip()[:220]}')
    return bad


def discarded(image):
    """Addresses in the INIT section that code or data hands on. Windows frees INIT after DriverEntry, so a
    dispatch routine or callback there is a crash at its first call."""
    d = image.read_bytes()
    u32 = lambda o: int.from_bytes(d[o:o + 4], 'little')
    pe = u32(0x3c)
    first, base = pe + 24 + int.from_bytes(d[pe + 20:pe + 22], 'little'), int.from_bytes(d[pe + 48:pe + 56], 'little')
    secs = [(u32(o + 12), min(u32(o + 8), u32(o + 16)), u32(o + 20), u32(o + 36))
            for o in range(first, first + 40 * int.from_bytes(d[pe + 6:pe + 8], 'little'), 40)]
    init = [(va, va + size) for va, size, _, flags in secs if flags & 0x22000000 == 0x22000000]
    found = set()
    for va, size, raw, flags in secs:
        if flags & 0x20000000:
            page = {}
            for k in range(0, size - 3, 4):
                w = u32(raw + k)
                if w & 0x9f000000 == 0x90000000:                        # adrp
                    imm = (w >> 5 & 0x7ffff) << 2 | w >> 29 & 3
                    page[w & 31] = (va + k & ~0xfff) + (imm - (imm >> 20 << 21) << 12)
                elif w & 0xffc00000 == 0x91000000 and w >> 5 & 31 in page:   # add, the low 12 bits
                    found.add(page[w >> 5 & 31] + (w >> 10 & 0xfff))
        else:
            found.update(int.from_bytes(d[raw + k:raw + k + 8], 'little') - base for k in range(0, size - 7, 8))
    return sorted(hex(a) for a in found if any(x <= a < y for x, y in init))


def counters_header(manifest):
    """Register<symbol> and Unregister<symbol> for every counter set of a kernel-mode manifest."""
    text = '#pragma once\n'
    for cs in ET.parse(manifest).findall('.//{*}counterSet'):
        symbol, struct = cs.get('symbol'), cs.find('.//{*}struct').get('type')
        rows = ',\n'.join(f'        {{ {c.get("id")}, 0, FIELD_OFFSET({struct}, {c.get("field")}), '
                          f'RTL_FIELD_SIZE({struct}, {c.get("field")}) }}' for c in cs.findall('{*}counter'))
        text += f"""
static PPCW_REGISTRATION {symbol};

static NTSTATUS Register{symbol}(PPCW_CALLBACK Callback, PVOID Context)
{{
    static PCW_COUNTER_DESCRIPTOR counters[] = {{
{rows}
    }};
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"{cs.get('name')}");
    PCW_REGISTRATION_INFORMATION info = {{}};
    info.Version = PCW_CURRENT_VERSION;
    info.Name = &name;
    info.CounterCount = RTL_NUMBER_OF(counters);
    info.Counters = counters;
    info.Callback = Callback;
    info.CallbackContext = Context;
    return PcwRegister(&{symbol}, &info);
}}

static void Unregister{symbol}()
{{
    PcwUnregister({symbol});
    {symbol} = nullptr;
}}
"""
    return text


def stage_source(d, stage):
    root = d.get('root', ours)
    for repo, (url, commit) in FETCH.items():
        if (root == repo or repo in root.parents) and not repo.exists():
            new = repo.with_name(repo.name + '.new')
            subprocess.run(['git', 'init', '-q', new], check=True)
            subprocess.run(['git', '-C', new, 'fetch', '-q', '--depth', '1', url, commit], check=True)
            subprocess.run(['git', '-C', new, 'checkout', '-q', 'FETCH_HEAD'], check=True)
            new.rename(repo)
    if d.get('rev'):
        tar = subprocess.run(['git', '-C', tree, 'archive', d['rev'], 'drivers'], check=True, capture_output=True).stdout
        stage.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(['tar', 'xf', '-', '-C', stage.parent], input=tar, check=True)
    else:
        shutil.copytree(root, stage, ignore=shutil.ignore_patterns('.git', 'test'))
    # Patches: their paths start at drivers/, like a diff of the repository they are for.
    for patch in d.get('patches', []):
        where, file = (stage, patch) if isinstance(patch, Path) else (stage.parent, nova_patches / 'patches' / patch)
        subprocess.run(['patch', '-p1', '--forward', '--no-backup-if-mismatch', '-d', str(where), '-i', str(file)],
                       check=True, stdout=subprocess.DEVNULL)
    for rel, old, new in d.get('edits', []):
        text = (stage / rel).read_text()
        assert old in text, f'{rel}: {old}'
        (stage / rel).write_text(text.replace(old, new))
    source = stage / d['dir']
    for src, rel in d.get('stage_files', []):
        if not Path(src).exists():
            raise SystemExit(f'{src} is missing: clone edk2-rk3588 next to this repository')
        if (root / d['dir'] / rel).exists() and (root / d['dir'] / rel).read_bytes() != Path(src).read_bytes():
            print(f'  note: {rel} in the driver tree differs from {src}; building with the latter')
        shutil.copyfile(src, source / rel)
    if d.get('counters'):
        manifest, header = d['counters']
        (source / header).write_text(counters_header(source / manifest))
    if d.get('version_header'):
        rel, macro = d['version_header']
        (source / rel).write_text(f'#pragma once\n#define {macro}  L"{d["version"]}"\n')
    if d.get('wpp_stub'):
        shutil.copyfile(nova_patches / 'trace_stub.h', source / 'trace.h')
        for f in source.glob('*.cpp'):
            (source / f'{f.stem}.tmh').write_text('// WPP compiled out (trace_stub.h)\n')
    return source


def build(board, name, dest=None):
    b = BOARDS[board]
    d = dict(b['drivers'][name])
    d.setdefault('kind', 'kmdf')
    dest = Path(dest) if dest else d.get('dest', b['dest'])
    tmp, out, pkg = dest / 'work' / name, dest / 'build' / name, dest / 'package' / name
    for p in (tmp, out, pkg):
        if p.exists():
            shutil.rmtree(p)
        p.mkdir(parents=True)
    stage = tmp / 'drivers'
    source = stage_source(d, stage)
    try:
        if d['kind'] == 'inf':
            return package(b, name, d, source, out, pkg, None, '0')
        if d['kind'] == 'prebuilt':
            shutil.copyfile(source / f'{name}.sys', out / f'{name}.sys')
            return package(b, name, d, source, out, pkg, out / f'{name}.sys', '0')
        if d['kind'] == 'halext':
            return build_halext(b, name, d, source, stage, out, pkg)

        if d.get('sources'):
            files, minor = [(source / x).resolve() for x in d['sources']], d.get('kmdf', '0')
        else:
            project = next(source.glob('*.vcxproj'))
            files, minor = project_sources(project), bv.kmdf_minor(project)
        for p in d.get('projects', []):
            files += project_sources(stage / p)
        files += [stage / x for x in d.get('extra', [])]

        includes = [source, *[stage / x for x in d.get('inc', [])], stage / 'include', stage / 'shared',
                    *[bv.km / x for x in d.get('km_inc', [])], *[bv.sdk / x for x in d.get('sdk_inc', [])],
                    bv.km, bv.km / 'spb/1.0', bv.km / 'crt', bv.sdk / 'shared',
                    bv.wdk / 'Include/10.0.26100.0/shared', bv.sdk / 'um', bv.crt, bv.sdk / 'ucrt']
        defines = ['_ARM64_', '_ARM64_WINAPI_PARTITION_DESKTOP_SDK_AVAILABLE=1', '_KERNEL_MODE',
                   '_WIN32_WINNT=0x0A00', 'NTDDI_VERSION=0x0a00000c', *b['defines'],
                   'SPB_VERSION_MAJOR=1', 'SPB_VERSION_MINOR=0', *d.get('defines', [])]
        if d['kind'] == 'kmdf':
            includes.insert(1, bv.wdk / f'Include/wdf/kmdf/1.{minor}')
            defines += ['KMDF_VERSION_MAJOR=1', f'KMDF_VERSION_MINOR={minor}']
        forced = []
        if d.get('forced'):
            # String defines do not survive Wine's command-line quoting.
            header = tmp / 'forced.h'
            header.write_text(d['forced'])
            forced = ['/FI' + bv.win(header)]
        # __FILE__ without the staging folder: the driver is the same wherever it is built.
        trim = '/d1trimfile:' + bv.win(stage.parent) + '\\'
        flags = [*forced, *b.get('cflags', []), *d.get('cflags', []), trim, '/nologo', '/c', '/kernel', '/Zl', '/O2',
                 '/GS', '/guard:cf', '/Zc:wchar_t', '/GR-', *[f'/D{x}' for x in defines]]

        objs = []
        for f in files:
            stem = f'{f.parent.name}_{f.stem}'
            obj, log = out / f'{stem}.obj', out / f'{stem}.log'
            if f.suffix.lower() == '.asm':
                # Visual Studio runs kernel .asm through the C preprocessor first (// comments,
                # #include); armasm64 alone does not take them.
                pre = out / f'{stem}.pre.asm'
                bv.wine(bv.tools / 'cl.exe', ['/nologo', '/EP', '/P', '/TC', '/Fi' + bv.win(pre), bv.win(f)],
                        out / f'{stem}.pre.log', check=False)
                bv.wine(bv.tools / 'armasm64.exe', ['-nologo', bv.win(pre), '-o', bv.win(obj)], log, check=False)
            else:
                std = b['cpp'] if f.suffix == '.cpp' else ['/std:c11']
                # a driver's own C++ level is for its C++ files only
                these = flags if f.suffix == '.cpp' else [x for x in flags if not x.startswith('/std:c++')]
                bv.wine(bv.tools / 'cl.exe', [*these, *std, *[f'/I{bv.win(x)}' for x in includes], bv.win(f),
                                             '/Fo' + bv.win(obj)], log, check=False)
            objs.append(obj)

        libs = [bv.lib / x for x in ['bufferoverflowfastfailk.lib', 'ntoskrnl.lib', 'hal.lib', 'libcntpr.lib',
                                     *d['libs']]]
        entry = 'GsDriverEntry'
        if d['kind'] == 'kmdf':
            wdf = bv.wdk / f'Lib/wdf/kmdf/ARM64/1.{minor}'
            libs = [wdf / 'wdfdriverentry.lib', wdf / 'wdfldr.lib', *libs]
            entry = 'FxDriverEntry'
        sysraw = out / f'{name}.sys'
        bv.wine(bv.tools / 'link.exe',
                ['/nologo', '/machine:arm64', '/driver', '/subsystem:native,10.00', '/osversion:10.0',
                 f'/entry:{entry}', '/nodefaultlib', '/dynamicbase', '/nxcompat', '/guard:cf', '/opt:ref',
                 '/opt:icf', '/release', '/out:' + bv.win(sysraw), *map(bv.win, objs), *map(bv.win, libs)],
                out / 'link.log', check=False)
        if check_logs(name, out, source.name if d['dir'] != '.' else name) or not sysraw.exists():
            raise SystemExit(f'{name}: build failed, logs in {out}')
        info = subprocess.check_output(['llvm-readobj-22', '--file-headers', '--coff-load-config', sysraw])
        assert b'IMAGE_FILE_MACHINE_ARM64' in info and b'IMAGE_DLL_CHARACTERISTICS_GUARD_CF' in info
        if gone := discarded(sysraw):
            raise SystemExit(f'{name}: {gone} are handed on, but lie in INIT, which Windows frees after DriverEntry')
        return package(b, name, d, source, out, pkg, sysraw, minor)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
        if not any(tmp.parent.iterdir()):
            tmp.parent.rmdir()


def build_halext(b, name, d, source, stage, out, pkg):
    """A HAL extension differs from a driver in three ways: it is a kernel DLL (entry HalExtensionInit
    from halextlib.lib, exports from its .def) that may import nothing; winload wants the HAL extension
    EKU (1.3.6.1.4.1.311.61.5.1) in the DLL's own signature, so the DLL is signed with HALEXT_KEYS and
    not with the board's test signer; the catalog is signed like every other package, so that PnP
    installs it. Both certificates go into the package."""
    includes = [bv.km, bv.km / 'crt', bv.sdk / 'shared', bv.wdk / 'Include/10.0.26100.0/shared', bv.sdk / 'um',
                bv.crt, bv.sdk / 'ucrt']
    flags = [*b.get('cflags', []), *d.get('cflags', []), '/d1trimfile:' + bv.win(stage.parent) + '\\', '/nologo',
             '/c', '/kernel', '/Zl', '/O2', '/GS', '/guard:cf', '/Zc:wchar_t', '/GR-', '/D_ARM64_',
             '/D_ARM64_WINAPI_PARTITION_DESKTOP_SDK_AVAILABLE=1', '/D_KERNEL_MODE', '/D_WIN32_WINNT=0x0A00',
             '/DNTDDI_VERSION=0x0a00000c', '/std:c11']
    obj, raw = out / f'{name}.obj', out / f'{name}.dll'
    bv.wine(bv.tools / 'cl.exe', [*flags, *[f'/I{bv.win(x)}' for x in includes], bv.win(source / f'{name}.c'),
                                 '/Fo' + bv.win(obj)], out / f'{name}.log', check=False)
    libs = [bv.lib / x for x in ['halextlib.lib', 'libcntpr.lib', 'bufferoverflowfastfailk.lib']]
    bv.wine(bv.tools / 'link.exe',
            ['/nologo', '/machine:arm64', '/dll', '/kernel', '/subsystem:native,10.00', '/osversion:10.0',
             '/entry:HalExtensionInit', '/nodefaultlib', '/dynamicbase', '/nxcompat', '/guard:cf', '/opt:ref',
             '/opt:icf', '/release', '/def:' + bv.win(source / f'{name}.def'), '/out:' + bv.win(raw), bv.win(obj),
             *map(bv.win, libs)], out / 'link.log', check=False)
    if check_logs(name, out, source.name) or not raw.exists():
        raise SystemExit(f'{name}: build failed, logs in {out}')
    info = subprocess.check_output(['llvm-readobj-22', '--file-headers', '--coff-load-config', raw])
    assert b'IMAGE_FILE_MACHINE_ARM64' in info and b'IMAGE_FILE_DLL' in info
    imports = subprocess.check_output(['llvm-readobj-22', '--coff-imports', raw], text=True)
    assert 'Name:' not in imports, f'{name} imports from another image:\n{imports}'

    today = datetime.now(timezone.utc).strftime('%m/%d/%Y')
    text = (source / d['inx']).read_text(encoding='ascii').replace('\r\n', '\n')
    text, count = re.subn(r'(?m)^DriverVer\s*=.*$', f'DriverVer = {today},{d["version"]}', text)
    assert count == 1
    inf, dll, cat = pkg / f'{name}.inf', pkg / f'{name}.dll', pkg / f'{name}.cat'
    inf.write_bytes(text.replace('\n', '\r\n').encode('ascii'))
    models = [l.split(';', 1)[0] for l in text.splitlines() if not l.lstrip().startswith(';')]
    hwids = sorted(set(re.findall(r'ACPI\\[A-Z0-9_&]+', '\n'.join(models))))
    assert hwids, name
    pem = HALEXT_KEYS / 'halext-test.pem'
    subprocess.run([bv.osslsign, 'sign', '-certs', pem, '-key', HALEXT_KEYS / 'halext-test.key', '-h', 'sha256',
                    '-n', 'RK3576 always-on timer HAL extension (test)', '-in', raw, '-out', dll],
                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=True)
    log = out / 'inf2cat.log'
    bv.wine(bv.inf2cat, ['/driver:' + bv.win(pkg), '/os:10_NI_ARM64', '/verbose'], log, check=False)
    report = log.read_text(errors='replace').replace('\r', '')
    assert 'Signability test complete' in report and 'Errors:\nNone' in report, report[-2500:]
    for stray in pkg.glob('*.cat'):
        stray.unlink()
    bv.add_catalog([inf, dll], hwids, out / f'{name}.unsigned.cat')
    sign(b['signer'], out / f'{name}.unsigned.cat', cat)
    for args in (['-CAfile', bv.pem, '-in', cat], ['-CAfile', pem, '-in', dll],
                 ['-CAfile', bv.pem, '-catalog', cat, '-in', dll]):
        assert b'Succeeded' in subprocess.check_output([bv.osslsign, 'verify', *map(str, args)])
    blob = cat.read_bytes()
    for f in (inf, dll):
        body = subprocess.check_output([bv.strip, f]) if f.suffix == '.dll' else f.read_bytes()
        assert hashlib.sha256(body).digest() in blob, f
    shutil.copyfile(HALEXT_KEYS / 'halext-test.cer', pkg / 'RGVitaProHalExtTest.cer')
    subprocess.run(['openssl', 'x509', '-in', bv.pem, '-outform', 'DER', '-out',
                    pkg / 'RGVitaProWindowsHardwareTest.cer'], check=True)
    print(f'{name} {d["version"]}: HAL extension, HWIDs {", ".join(hwids)}; no imports; Inf2Cat clean; '
          f'DLL (HAL extension signer) and catalog signed and verified', flush=True)


def package(b, name, d, source, out, pkg, sysraw, minor):
    # INF from the INX: $ARCH$, DriverVer.
    raw = (source / d['inx']).read_bytes()
    utf16 = raw[:2] in (b'\xff\xfe', b'\xfe\xff')
    if utf16:
        text = raw.decode('utf-16')
    else:
        try:
            text = raw.decode('utf-8-sig')
        except UnicodeDecodeError:
            text = raw.decode('latin-1')
        utf16 = not text.isascii()   # INFs take UTF-16 with a BOM, not UTF-8
    text = text.replace('\r\n', '\n').replace('$ARCH$', 'ARM64').replace('$KMDFVERSION$', f'1.{minor}')
    for old, new in d.get('inx_edits', []):
        assert text.count(old) == 1, f'{name}: {old}'
        text = text.replace(old, new)
    today = datetime.now(timezone.utc).strftime('%m/%d/%Y')
    version = d['version']
    if re.search(r'(?im)^DriverVer\s*=', text):
        text = re.sub(r'(?im)^DriverVer\s*=.*$', f'DriverVer = {today},{version}', text, count=1)
    else:
        text = re.sub(r'(?im)^\[Version\]\s*\n', f'[Version]\nDriverVer = {today},{version}\n', text, count=1)
    if d.get('wdf_section') and 'KmdfService' not in text:
        device, service, section = d['wdf_section']
        text = text.replace('[Strings]\n', f'[{device}.Wdf]\nKmdfService = {service}, {section}\n\n'
                            f'[{section}]\nKmdfLibraryVersion = 1.{minor}\n\n[Strings]\n', 1)
    kmdf_inf = re.search(r'KmdfLibraryVersion\s*=\s*1\.(\d+)', text)
    assert kmdf_inf is None or int(kmdf_inf.group(1)) <= int(minor), f'{name}: INF KMDF 1.{kmdf_inf.group(1)}'
    inf = pkg / f'{name}.inf'
    inf.write_bytes(b'\xff\xfe' + text.replace('\n', '\r\n').encode('utf-16-le') if utf16
                    else text.replace('\n', '\r\n').encode('ascii'))
    stage = source if d['dir'] == '.' else Path(*source.parts[:len(source.parts) - len(Path(d['dir']).parts)])
    for lic in ('LICENSE', 'LICENSE.txt', 'LICENSE.md'):
        found = [p for p in (source / lic, source.parent / lic, stage / lic) if p.exists()]
        if found:
            shutil.copyfile(found[0], pkg / lic)
            break

    models = [l.split(';', 1)[0] for l in text.splitlines() if not l.lstrip().startswith(';')]
    hwids = sorted(set(m.group(0) for line in models if '=' in line and ',' in line.split('=', 1)[1]
                       for m in re.finditer(r'(?:ACPI|[A-Z0-9]+)\\[A-Za-z0-9_&]+', line.split('=', 1)[1])))
    assert hwids, name
    signer = b['signer']
    sysf = pkg / f'{name}.sys'
    extras = []
    if d['kind'] == 'prebuilt':
        shutil.copyfile(sysraw, sysf)   # keeps its own embedded signature
    elif d['kind'] != 'inf':
        sign(signer, sysraw, sysf)
    if d.get('service'):
        rel, exe = d['service']
        spec = importlib.util.spec_from_file_location('bvs', here / 'build_vita_service.py')
        bvs = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(bvs)
        bvs.main(rel, exe, out)
        sign(signer, out / exe, pkg / exe)
        extras.append(pkg / exe)

    payload = []
    for rel in d.get('files', []):
        shutil.copyfile(source / rel, pkg / Path(rel).name)
        payload.append(pkg / Path(rel).name)
    for rel in d.get('docs', []):
        shutil.copyfile(source / rel, pkg / Path(rel).name)

    log = out / 'inf2cat.log'
    bv.wine(bv.inf2cat, ['/driver:' + bv.win(pkg), '/os:10_NI_ARM64', '/verbose'], log, check=False)
    report = log.read_text(errors='replace').replace('\r', '')
    assert 'Signability test complete' in report, report[-1500:]
    assert 'Errors:\nNone' in report, report[-2500:]
    warnings = 'Warnings:\nNone' not in report
    assert not warnings or b['inf2cat_warnings'], report[-2500:]
    for stray in pkg.glob('*.cat'):
        stray.unlink()

    files = [inf, *payload] if d['kind'] == 'inf' else [inf, sysf, *extras, *payload]
    cat = pkg / f'{name}.cat'
    bv.add_catalog(files, hwids, out / f'{name}.unsigned.cat')
    sign(signer, out / f'{name}.unsigned.cat', cat)
    checks = [['-in', cat]]
    if d['kind'] != 'inf':
        checks += [['-catalog', cat, '-in', sysf]]
    if d['kind'] not in ('inf', 'prebuilt'):
        checks += [['-in', sysf], *(['-in', e] for e in extras)]
    for args in checks:
        assert b'Succeeded' in subprocess.check_output([bv.osslsign, 'verify', '-CAfile', bv.pem, *map(str, args)])
    blob = cat.read_bytes()
    for f in files:
        body = subprocess.check_output([bv.strip, f]) if f.suffix in ('.sys', '.exe') else f.read_bytes()
        assert hashlib.sha256(body).digest() in blob, f
    if d.get('cer'):
        subprocess.run(['openssl', 'x509', '-in', bv.pem, '-outform', 'DER', '-out', pkg / d['cer']], check=True)
    checker = work / 'nova/drivers/check_imports.py'
    if d.get('check_imports') and checker.exists():
        subprocess.run([sys.executable, '-I', checker, '--ref', d['check_imports'], pkg],
                       check=True)
    kind = d['kind'].upper() + (f' 1.{minor}' if d['kind'] == 'kmdf' else '')
    print(f'{name} {version}: {kind}, HWIDs {", ".join(hwids)}; '
          f'Inf2Cat {"warnings, see " + str(log) if warnings else "clean"}; signed and verified', flush=True)


def main(argv):
    out = None
    if '--out' in argv:
        i = argv.index('--out')
        out = Path(argv[i + 1]).resolve()
        del argv[i:i + 2]
    if not argv or argv[0] not in BOARDS:
        raise SystemExit(__doc__.split('\n\n')[1])
    board, names = argv[0], argv[1:]
    drivers = BOARDS[board]['drivers']
    if '--list' in names:
        for n, d in drivers.items():
            print(f'{n:14} {d["version"]:10} {d.get("dest", BOARDS[board]["dest"])}/package/{n}')
        return
    unknown = [n for n in names if n not in drivers]
    if unknown:
        raise SystemExit(f'{board} has no driver named {", ".join(unknown)}; see --list')
    for n in names or list(drivers):
        build(board, n, out)


if __name__ == '__main__':
    sys.dont_write_bytecode = True
    main(sys.argv[1:])
