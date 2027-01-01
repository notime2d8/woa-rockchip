#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build PinControl.exe (ARM64) into out/pincontrol of this repository, plus the
# x64 preview and pintest.exe for Wine into its build/.  Needs clang-cl/lld-link/llvm-rc 22.
set -eu
cd "$(dirname "$0")"
tc=${VITA_WIN_TOOLCHAIN:-$HOME/windows/work/toolchain}
msvc=$tc/crt/Contents/VC/Tools/MSVC/14.44.35207
sdk=$tc/sdkinc/10.0.26100.0
out=../../out/pincontrol
o=$out/build
mkdir -p $o
[ -f pincontrol.ico ] || python3 make_icon.py
printf '#pragma code_page(65001)\n1 ICON "pincontrol.ico"\n1 24 "PinControl.manifest"\n1 VERSIONINFO\nFILEVERSION 1,5,0,0\nPRODUCTVERSION 1,5,0,0\nBEGIN\nBLOCK "StringFileInfo"\nBEGIN\nBLOCK "040904B0"\nBEGIN\nVALUE "FileDescription", "Pin Control"\nVALUE "FileVersion", "1.5.0.0"\nVALUE "ProductName", "Pin Control"\nVALUE "ProductVersion", "1.5.0.0"\nEND\nEND\nBLOCK "VarFileInfo"\nBEGIN\nVALUE "Translation", 0x409, 1200\nEND\nEND\n' > $o/pincontrol.rc
cp pincontrol.ico PinControl.manifest $o/
llvm-rc-22 /nologo /fo$o/pincontrol.res $o/pincontrol.rc

build() { # arch target subsystem output defines sources...
    arch=$1 target=$2 subsystem=$3 output=$4 defines=$5; shift 5
    objs=""
    for src in "$@"; do
        obj=$o/$src-$(basename "$output" .exe)-$arch.obj
        clang-cl-22 --target=$target /nologo /c /O2 /W4 /WX /MT /GS /guard:cf /std:c++17 /EHs-c- /D_HAS_EXCEPTIONS=0 /GR- /DUNICODE /D_UNICODE \
            /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C $defines \
            -Wno-nonportable-include-path -Wno-missing-field-initializers \
            -Xclang -ivfsoverlay -Xclang "$tc/sdk-overlay.yaml" \
            /imsvc "$msvc/include" /imsvc "$sdk/ucrt" /imsvc "$sdk/um" /imsvc "$sdk/shared" /imsvc "$sdk/winrt" \
            /Fo$obj $src.cpp
        objs="$objs $obj"
    done
    lld-link-22 /nologo /machine:$arch /subsystem:$subsystem,10.0 /dynamicbase /nxcompat /guard:cf /opt:ref /opt:icf /release /manifest:no \
        /out:$output "/libpath:$msvc/lib/$arch" "/libpath:$tc/sdklib/c/um/$arch" "/libpath:$tc/sdklib/c/ucrt/$arch" \
        $objs $o/pincontrol.res libcmt.lib libcpmt.lib libucrt.lib libvcruntime.lib kernel32.lib user32.lib gdi32.lib advapi32.lib comctl32.lib cfgmgr32.lib uuid.lib
}
build arm64 aarch64-pc-windows-msvc windows $out/PinControl.exe "" main header pins i2c winrt_gpio winrt_i2c sim_gpio serial terminal spi winrt_spi pwm win_pwm
build arm64 aarch64-pc-windows-msvc console $out/pwmcheck.exe "" pwmcheck pins pwm win_pwm winrt_gpio winrt_pwm spi
build arm64 aarch64-pc-windows-msvc console $out/spicheck.exe "" spicheck pins spi winrt_gpio winrt_spi
build arm64 aarch64-pc-windows-msvc console $out/serialcheck.exe "" serialcheck serial pins
build x64 x86_64-pc-windows-msvc windows $o/PinControl-x64.exe /DPREVIEW main header pins i2c winrt_gpio winrt_i2c sim_gpio serial terminal spi winrt_spi pwm win_pwm
build x64 x86_64-pc-windows-msvc console $o/pintest.exe "" pintest header pins i2c serial spi pwm
ls -l $out/PinControl.exe $o/*.exe
