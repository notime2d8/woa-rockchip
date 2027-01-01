#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Builds emmcbackup.exe and its test build (restores to virtual disks only) for
# ARM64 and x64 into the folder given, or out/emmcbackup.  Needs LLVM 22.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
tc=${VITA_WIN_TOOLCHAIN:-$HOME/windows/work/toolchain}
msvc=$tc/crt/Contents/VC/Tools/MSVC/14.44.35207
sdk=$tc/sdkinc/10.0.26100.0
out=${1:-$here/../../out/emmcbackup}
mkdir -p "$out/build"
for arch in arm64 x64; do
    case $arch in arm64) target=aarch64-pc-windows-msvc ;; x64) target=x86_64-pc-windows-msvc ;; esac
    for kind in "" test; do
        objs=
        for src in emmcbackup android image disk text main miniz; do
            obj=$out/build/$src$kind-$arch.obj
            warn="/W4 /WX"; [ $src != miniz ] || warn=/w
            clang-cl-22 --target=$target /nologo /c /O2 $warn /MT /GS /guard:cf ${kind:+/DEMMC_TEST} \
                /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C /DWIN32_LEAN_AND_MEAN \
                -Wno-nonportable-include-path -Wno-missing-field-initializers \
                -Xclang -ivfsoverlay -Xclang "$tc/sdk-overlay.yaml" \
                /imsvc "$msvc/include" /imsvc "$sdk/ucrt" /imsvc "$sdk/um" /imsvc "$sdk/shared" \
                "/Fo$obj" "$here/$src.c"
            objs="$objs $obj"
        done
        lld-link-22 /nologo /machine:$arch /subsystem:console,10.0 /dynamicbase /nxcompat /guard:cf /opt:ref /opt:icf /release \
            "/out:$out/emmcbackup$kind-$arch.exe" "/libpath:$msvc/lib/$arch" "/libpath:$tc/sdklib/c/um/$arch" "/libpath:$tc/sdklib/c/ucrt/$arch" \
            $objs libcmt.lib libucrt.lib libvcruntime.lib kernel32.lib user32.lib advapi32.lib cfgmgr32.lib bcrypt.lib
    done
done
ls -l "$out"/*.exe
