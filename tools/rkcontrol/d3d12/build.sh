#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Build D3d12Games.exe (ARM64) into out/, and into out/build/ its x64 copy and
# d3d12test.exe, the check of its rules, for Wine:  wine.sh out/build/d3d12test.exe <empty folder>
# Needs clang-cl/lld-link/llvm-rc 22.
set -eu
cd "$(dirname "$0")"
tc=${VITA_WIN_TOOLCHAIN:-$HOME/windows/work/toolchain}
msvc=$tc/crt/Contents/VC/Tools/MSVC/14.44.35207
sdk=$tc/sdkinc/10.0.26100.0
o=out/build
mkdir -p $o
printf '#pragma code_page(65001)\n1 24 "manifest.xml"\n1 VERSIONINFO\nFILEVERSION 1,0,0,1\nPRODUCTVERSION 1,0,0,1\nBEGIN\nBLOCK "StringFileInfo"\nBEGIN\nBLOCK "040904B0"\nBEGIN\nVALUE "FileDescription", "Direct3D 12 for games, through vkd3d-proton"\nVALUE "FileVersion", "1.0.0.1"\nVALUE "ProductName", "D3d12Games"\nEND\nEND\nBLOCK "VarFileInfo"\nBEGIN\nVALUE "Translation", 0x409, 1200\nEND\nEND\n' > $o/d3d12games.rc
printf '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0"><trustInfo xmlns="urn:schemas-microsoft-com:asm.v3"><security><requestedPrivileges><requestedExecutionLevel level="asInvoker" uiAccess="false"/></requestedPrivileges></security></trustInfo></assembly>\n' > $o/manifest.xml
llvm-rc-22 /nologo /fo$o/d3d12games.res $o/d3d12games.rc

build() { # arch target subsystem output defines sources...
    arch=$1 target=$2 subsystem=$3 output=$4 defines=$5; shift 5
    objs=""
    for src in "$@"; do
        obj=$o/$(basename "$src")-$(basename "$output" .exe)-$arch.obj
        clang-cl-22 --target=$target /nologo /c /O2 /W4 /WX /MT /GS /guard:cf /std:c11 /DUNICODE /D_UNICODE /DD3D12_GAMES \
            /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C $defines \
            -Wno-nonportable-include-path -Wno-missing-field-initializers \
            -Xclang -ivfsoverlay -Xclang "$tc/sdk-overlay.yaml" \
            /imsvc "$msvc/include" /imsvc "$sdk/ucrt" /imsvc "$sdk/um" /imsvc "$sdk/shared" \
            /Fo$obj $src.c
        objs="$objs $obj"
    done
    lld-link-22 /nologo /machine:$arch /subsystem:$subsystem,10.0 /dynamicbase /nxcompat /guard:cf /opt:ref /opt:icf /release /manifest:no \
        /out:$output "/libpath:$msvc/lib/$arch" "/libpath:$tc/sdklib/c/um/$arch" "/libpath:$tc/sdklib/c/ucrt/$arch" \
        $objs $o/d3d12games.res libcmt.lib libucrt.lib libvcruntime.lib kernel32.lib user32.lib advapi32.lib shell32.lib bcrypt.lib
}
game=../../vitacontrol/d3d11game
build arm64 aarch64-pc-windows-msvc windows out/D3d12Games.exe "" d3d12games $game
build x64 x86_64-pc-windows-msvc windows $o/D3d12Games-x64.exe "" d3d12games $game
build x64 x86_64-pc-windows-msvc console $o/d3d12test.exe /DD3D12_TEST d3d12test d3d12games $game
ls -l out/D3d12Games.exe $o/*.exe
