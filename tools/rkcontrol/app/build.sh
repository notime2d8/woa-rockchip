#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build RkControl.exe (ARM64) into out/, plus the x64 preview for Wine into
# out/build/.  Needs clang-cl/lld-link/llvm-rc 22.
set -eu
cd "$(dirname "$0")"
tc=${VITA_WIN_TOOLCHAIN:-$HOME/windows/work/toolchain}
msvc=$tc/crt/Contents/VC/Tools/MSVC/14.44.35207
sdk=$tc/sdkinc/10.0.26100.0
o=out/build
mkdir -p $o
[ -f rkcontrol.ico ] || python3 make_icon.py
printf '#pragma code_page(65001)\n1 ICON "rkcontrol.ico"\n1 24 "RkControl.manifest"\n1 VERSIONINFO\nFILEVERSION 1,0,0,22\nPRODUCTVERSION 1,0,0,22\nBEGIN\nBLOCK "StringFileInfo"\nBEGIN\nBLOCK "040904B0"\nBEGIN\nVALUE "FileDescription", "RK3588 Control"\nVALUE "FileVersion", "1.0.0.22"\nVALUE "ProductName", "RK3588 Control"\nVALUE "ProductVersion", "1.0.0.22"\nEND\nEND\nBLOCK "VarFileInfo"\nBEGIN\nVALUE "Translation", 0x409, 1200\nEND\nEND\n' > $o/rkcontrol.rc
cp rkcontrol.ico RkControl.manifest $o/
llvm-rc-22 /nologo /fo$o/rkcontrol.res $o/rkcontrol.rc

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
    # the eMMC backup, shared with VitaControl; the preview works on test files only
    for src in emmcbackup android image disk text miniz; do
        obj=$o/$src-$(basename "$output" .exe)-$arch.obj
        warn="/W4 /WX"; [ $src != miniz ] || warn=/w
        clang-cl-22 --target=$target /nologo /c /O2 $warn /MT /GS /guard:cf /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN \
            /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C $defines \
            -Wno-nonportable-include-path -Wno-missing-field-initializers \
            -Xclang -ivfsoverlay -Xclang "$tc/sdk-overlay.yaml" \
            /imsvc "$msvc/include" /imsvc "$sdk/ucrt" /imsvc "$sdk/um" /imsvc "$sdk/shared" \
            /Fo$obj ../../emmcbackup/$src.c
        objs="$objs $obj"
    done
    lld-link-22 /nologo /machine:$arch /subsystem:$subsystem,10.0 /dynamicbase /nxcompat /guard:cf /opt:ref /opt:icf /release /manifest:no \
        /out:$output "/libpath:$msvc/lib/$arch" "/libpath:$tc/sdklib/c/um/$arch" "/libpath:$tc/sdklib/c/ucrt/$arch" \
        $objs $o/rkcontrol.res libcmt.lib libcpmt.lib libucrt.lib libvcruntime.lib kernel32.lib user32.lib gdi32.lib advapi32.lib comctl32.lib cfgmgr32.lib pdh.lib powrprof.lib shell32.lib comdlg32.lib ole32.lib bcrypt.lib uuid.lib
}
build arm64 aarch64-pc-windows-msvc windows out/RkControl.exe "" main hw graphics
build x64 x86_64-pc-windows-msvc windows $o/RkControl-x64.exe "/DPREVIEW /DEMMC_TEST" main hw graphics
ls -l out/RkControl.exe $o/*.exe
