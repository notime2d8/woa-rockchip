#!/bin/sh
# SPDX-License-Identifier: MIT
# Build the encoders for Media Foundation without Visual Studio, into out/ (or the folder given):
#   rkvencmft.dll        ARM64X: for ARM64 and x64 programs
#   x86/rkvencmft.dll    for 32-bit programs
#   encoder.ps1, LICENSE  the script that turns it on
#   rkvencmft-tool.exe   ARM64; build/ has it for x64 and x86 as well, for tests
# Needs clang-cl/lld-link/llvm-rc 22. SIGN_PEM and SIGN_KEY sign the files (osslsigncode, or OSSLSIGN).
set -eu
cd "$(dirname "$0")"
tc=${VITA_WIN_TOOLCHAIN:-$HOME/windows/work/toolchain}
msvc=$tc/crt/Contents/VC/Tools/MSVC/14.44.35207
sdk=$tc/sdkinc/10.0.26100.0
out=${1:-out}
o=$out/build
v=0.2.0.0
mkdir -p $o $out/x86

version() { # file description
    printf '1 VERSIONINFO\nFILEVERSION %s\nPRODUCTVERSION %s\nBEGIN\nBLOCK "StringFileInfo"\nBEGIN\nBLOCK "040904B0"\nBEGIN\nVALUE "FileDescription", "%s"\nVALUE "FileVersion", "%s"\nVALUE "ProductName", "Rockchip video encoder"\nVALUE "ProductVersion", "%s"\nEND\nEND\nBLOCK "VarFileInfo"\nBEGIN\nVALUE "Translation", 0x409, 1200\nEND\nEND\n' \
        $(echo $v | tr . ,) $(echo $v | tr . ,) "$2" $v $v > $o/$1.rc
    llvm-rc-22 /nologo /fo$o/$1.res $o/$1.rc
}
version dll 'Rockchip H.264 and HEVC encoder for Media Foundation'
version tool 'Rockchip video encoder tool'

compile() { # arch target sources...
    arch=$1 target=$2; shift 2
    for src in "$@"; do
        case $src in *.c) std= ;; *) std="/std:c++17 /EHs-c- /D_HAS_EXCEPTIONS=0 /GR-" ;; esac
        clang-cl-22 --target=$target /nologo /c /O2 /W4 /WX /MT /GS /guard:cf /Brepro $std /DUNICODE /D_UNICODE \
            /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C /D_CRT_SECURE_NO_WARNINGS \
            -Wno-nonportable-include-path -Wno-missing-field-initializers -Wno-unused-command-line-argument \
            -Xclang -ivfsoverlay -Xclang "$tc/sdk-overlay.yaml" \
            /imsvc "$msvc/include" /imsvc "$sdk/ucrt" /imsvc "$sdk/um" /imsvc "$sdk/shared" /imsvc "$sdk/winrt" \
            /Fo$o/${src%.*}-$arch.obj $src
    done
}
objects() { arch=$1; shift; for src in "$@"; do echo $o/${src%.*}-$arch.obj; done; }
link() { # library folder, then lld-link's own arguments
    libs=$1; shift
    lld-link-22 /nologo /dynamicbase /nxcompat /guard:cf /opt:ref /opt:icf /release /manifest:no /Brepro \
        "/libpath:$msvc/lib/$libs" "/libpath:$tc/sdklib/c/um/$libs" "/libpath:$tc/sdklib/c/ucrt/$libs" "$@" \
        libcmt.lib libcpmt.lib libucrt.lib libvcruntime.lib kernel32.lib advapi32.lib uuid.lib mfplat.lib mfuuid.lib strmiids.lib ole32.lib oleaut32.lib
}
dll="encoder.cpp device.cpp ratecontrol.c"
for a in "arm64 aarch64" "arm64ec arm64ec" "x64 x86_64" "x86 i686"; do
    set -- $a
    [ $1 = x64 ] || compile $1 $2-pc-windows-msvc $dll
    [ $1 = arm64ec ] || compile $1 $2-pc-windows-msvc tool.cpp
done
link arm64 /dll /machine:arm64x /def:rkvencmft.def /defarm64native:rkvencmft.def /implib:$o/a.lib /out:$out/rkvencmft.dll \
    $(objects arm64ec $dll) $(objects arm64 $dll) $o/dll.res softintrin.lib
link x86 /dll /machine:x86 /safeseh /def:rkvencmft.def /implib:$o/x.lib /out:$out/x86/rkvencmft.dll $(objects x86 $dll) $o/dll.res
for a in arm64 x64 x86; do
    link $a /machine:$a /subsystem:console,10.0 /out:$o/rkvencmft-tool-$a.exe $o/tool-$a.obj $o/tool.res \
        mfreadwrite.lib dxgi.lib d3d11.lib
done
mv $o/rkvencmft-tool-arm64.exe $out/rkvencmft-tool.exe
for f in $out/rkvencmft.dll $out/x86/rkvencmft.dll $out/rkvencmft-tool.exe; do
    ! grep -aq "$HOME" $f || { echo "$f: has a build path"; exit 1; }
    [ -z "${SIGN_KEY:-}" ] || {
        ${OSSLSIGN:-osslsigncode} sign -certs "$SIGN_PEM" -key "$SIGN_KEY" -h sha256 -in $f -out $f.signed > /dev/null
        mv $f.signed $f
    }
done
cp ../../drivers/video/rkvenc/encoder.ps1 LICENSE $out/
ls -l $out/*.dll $out/x86/*.dll $out/*.exe
