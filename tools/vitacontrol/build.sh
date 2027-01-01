#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Build VitaControl.exe for ARM64 (the Vita) and x64 (previews under Wine),
# and storetest.exe, sharetest.exe and d3d11test.exe (x64), the checks of the
# graphics option store, of file sharing and of DXVK beside a game,
# on Linux with clang-cl and lld-link 22, the MSVC 14.44 static CRT and the
# Windows SDK 10.0.26100 in $VITA_WIN_TOOLCHAIN.
#   build.sh [output directory]   (default: out/vitacontrol)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
out=${1:-$repo/out/vitacontrol}
tc=${VITA_WIN_TOOLCHAIN:?set VITA_WIN_TOOLCHAIN to the MSVC CRT + Windows SDK folder}
msvc=$tc/crt/Contents/VC/Tools/MSVC/14.44.35207
sdk=$tc/sdkinc/10.0.26100.0
mkdir -p "$out/build"
# The option list of the Graphics page must match its sources.
python3 "$here/gen_options.py" --check

# The program icon: drawn by make_icon.py (Python with Pillow) unless vitacontrol.ico is already here.
[ -f "$here/vitacontrol.ico" ] || python3 "$here/make_icon.py"
printf '1 ICON "vitacontrol.ico"\n' > "$out/build/vitacontrol.rc"
cp "$here/vitacontrol.ico" "$out/build/"
llvm-rc-22 /nologo "/fo$out/build/vitacontrol.res" "$out/build/vitacontrol.rc"

for arch in arm64 x64; do
    case $arch in
        arm64) target=aarch64-pc-windows-msvc ;;
        x64) target=x86_64-pc-windows-msvc ;;
    esac
    objs=""
    test=; [ $arch != x64 ] || test=/DEMMC_TEST    # --emmctest
    for src in main pad system keyboard keyboard-focus graphics_store share d3dswap d3d11game; do
        clang-cl-22 "/clang:-fmacro-prefix-map=$repo/=" --target=$target /nologo /c /O2 /W4 /WX /MT /GS /guard:cf /std:c11 $test \
            /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C \
            -Wno-unused-parameter -Wno-missing-field-initializers -Wno-nonportable-include-path \
            -Xclang -ivfsoverlay -Xclang "$tc/sdk-overlay.yaml" \
            /imsvc "$msvc/include" /imsvc "$sdk/ucrt" /imsvc "$sdk/um" /imsvc "$sdk/shared" \
            "/Fo$out/build/$src-$arch.obj" "$here/$src.c"
        objs="$objs $out/build/$src-$arch.obj"
    done
    # the eMMC backup, shared with RK3588 Control
    for src in emmcbackup android image disk text miniz; do
        warn="/W4 /WX"; [ $src != miniz ] || warn=/w
        clang-cl-22 "/clang:-fmacro-prefix-map=$repo/=" --target=$target /nologo /c /O2 $warn /MT /GS /guard:cf /DUNICODE /D_UNICODE $test \
            /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C \
            -Wno-missing-field-initializers -Wno-nonportable-include-path \
            -Xclang -ivfsoverlay -Xclang "$tc/sdk-overlay.yaml" \
            /imsvc "$msvc/include" /imsvc "$sdk/ucrt" /imsvc "$sdk/um" /imsvc "$sdk/shared" \
            "/Fo$out/build/$src-$arch.obj" "$here/../emmcbackup/$src.c"
        objs="$objs $out/build/$src-$arch.obj"
    done
    lld-link-22 /nologo /machine:$arch /subsystem:windows,10.0 /dynamicbase /nxcompat /guard:cf \
        /opt:ref /opt:icf /release "/out:$out/VitaControl-$arch.exe" \
        "/libpath:$msvc/lib/$arch" "/libpath:$tc/sdklib/c/um/$arch" "/libpath:$tc/sdklib/c/ucrt/$arch" \
        $objs "$out/build/vitacontrol.res" libcmt.lib libucrt.lib libvcruntime.lib kernel32.lib user32.lib gdi32.lib shell32.lib \
        ole32.lib oleaut32.lib uuid.lib uiautomationcore.lib advapi32.lib cfgmgr32.lib setupapi.lib powrprof.lib shcore.lib pdh.lib \
        netapi32.lib crypt32.lib iphlpapi.lib bcrypt.lib version.lib
done
# No folder of this PC in the program, in plain or UTF-16 text (assert has the source file's name).
if { strings -a "$out/VitaControl-arm64.exe"; strings -a -el "$out/VitaControl-arm64.exe"; } | grep -F "$HOME"; then
    echo "build paths inside"; exit 1
fi
cp "$out/VitaControl-arm64.exe" "$out/VitaControl.exe"

# DxvkSwap.exe: d3dswap.c alone, for boards without VitaControl.
printf '#pragma code_page(65001)\n1 VERSIONINFO\nFILEVERSION 1,0,0,0\nPRODUCTVERSION 1,0,0,0\nBEGIN\nBLOCK "StringFileInfo"\nBEGIN\nBLOCK "040904B0"\nBEGIN\nVALUE "FileDescription", "Direct3D 8 and 9 through DXVK for 32-bit programs"\nVALUE "FileVersion", "1.0.0.0"\nVALUE "ProductName", "DxvkSwap"\nEND\nEND\nBLOCK "VarFileInfo"\nBEGIN\nVALUE "Translation", 0x409, 1200\nEND\nEND\n' > "$out/build/dxvkswap.rc"
llvm-rc-22 /nologo "/fo$out/build/dxvkswap.res" "$out/build/dxvkswap.rc"
for arch in arm64 x64; do
    case $arch in
        arm64) target=aarch64-pc-windows-msvc name=DxvkSwap ;;
        x64) target=x86_64-pc-windows-msvc name=build/DxvkSwap-x64 ;;
    esac
    clang-cl-22 "/clang:-fmacro-prefix-map=$repo/=" --target=$target /nologo /c /O2 /W4 /WX /MT /GS /guard:cf /std:c11 /DUNICODE /D_UNICODE /DDXVK_SWAP \
        /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C -Wno-nonportable-include-path -Wno-missing-field-initializers \
        -Xclang -ivfsoverlay -Xclang "$tc/sdk-overlay.yaml" \
        /imsvc "$msvc/include" /imsvc "$sdk/ucrt" /imsvc "$sdk/um" /imsvc "$sdk/shared" \
        "/Fo$out/build/dxvkswap-$arch.obj" "$here/d3dswap.c"
    lld-link-22 /nologo /machine:$arch /subsystem:windows,10.0 /dynamicbase /nxcompat /guard:cf /opt:ref /opt:icf /release \
        "/out:$out/$name.exe" "/libpath:$msvc/lib/$arch" "/libpath:$tc/sdklib/c/um/$arch" "/libpath:$tc/sdklib/c/ucrt/$arch" \
        "$out/build/dxvkswap-$arch.obj" "$out/build/dxvkswap.res" libcmt.lib libucrt.lib libvcruntime.lib kernel32.lib user32.lib advapi32.lib version.lib
done

# storetest: a console check of graphics_store.c on a scratch registry key
# (x64, for Wine):  wine.sh "$out/storetest.exe"
objs=""
for src in storetest graphics_store; do
    clang-cl-22 "/clang:-fmacro-prefix-map=$repo/=" --target=x86_64-pc-windows-msvc /nologo /c /O2 /W4 /WX /MT /GS /guard:cf /std:c11 \
        /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C \
        -Wno-unused-parameter -Wno-missing-field-initializers -Wno-nonportable-include-path \
        -Xclang -ivfsoverlay -Xclang "$tc/sdk-overlay.yaml" \
        /imsvc "$msvc/include" /imsvc "$sdk/ucrt" /imsvc "$sdk/um" /imsvc "$sdk/shared" \
        "/Fo$out/build/$src-test-x64.obj" "$here/$src.c"
    objs="$objs $out/build/$src-test-x64.obj"
done
lld-link-22 /nologo /machine:x64 /subsystem:console,10.0 /dynamicbase /nxcompat /guard:cf \
    /opt:ref /opt:icf /release "/out:$out/storetest.exe" \
    "/libpath:$msvc/lib/x64" "/libpath:$tc/sdklib/c/um/x64" "/libpath:$tc/sdklib/c/ucrt/x64" \
    $objs libcmt.lib libucrt.lib libvcruntime.lib kernel32.lib user32.lib advapi32.lib

# sharetest: a console check of share.c (the password, its DPAPI round trip,
# the folder choices and the state rules) on a scratch key, with no account,
# share or firewall change (x64, for Wine):  wine.sh "$out/sharetest.exe"
objs=""
for src in sharetest share; do
    clang-cl-22 "/clang:-fmacro-prefix-map=$repo/=" --target=x86_64-pc-windows-msvc /nologo /c /O2 /W4 /WX /MT /GS /guard:cf /std:c11 \
        /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C \
        -Wno-unused-parameter -Wno-missing-field-initializers -Wno-nonportable-include-path \
        -Xclang -ivfsoverlay -Xclang "$tc/sdk-overlay.yaml" \
        /imsvc "$msvc/include" /imsvc "$sdk/ucrt" /imsvc "$sdk/um" /imsvc "$sdk/shared" \
        "/Fo$out/build/$src-test-x64.obj" "$here/$src.c"
    objs="$objs $out/build/$src-test-x64.obj"
done
lld-link-22 /nologo /machine:x64 /subsystem:console,10.0 /dynamicbase /nxcompat /guard:cf \
    /opt:ref /opt:icf /release "/out:$out/sharetest.exe" \
    "/libpath:$msvc/lib/x64" "/libpath:$tc/sdklib/c/um/x64" "/libpath:$tc/sdklib/c/ucrt/x64" \
    $objs libcmt.lib libucrt.lib libvcruntime.lib kernel32.lib user32.lib advapi32.lib ole32.lib oleaut32.lib \
    netapi32.lib crypt32.lib iphlpapi.lib bcrypt.lib

# d3d11test: a console check of d3d11game.c on a scratch key and a folder of
# its own (x64, for Wine):  wine.sh "$out/d3d11test.exe" <empty folder>
objs=""
for src in d3d11test d3d11game; do
    clang-cl-22 "/clang:-fmacro-prefix-map=$repo/=" --target=x86_64-pc-windows-msvc /nologo /c /O2 /W4 /WX /MT /GS /guard:cf /std:c11 \
        /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C \
        -Wno-unused-parameter -Wno-missing-field-initializers -Wno-nonportable-include-path \
        -Xclang -ivfsoverlay -Xclang "$tc/sdk-overlay.yaml" \
        /imsvc "$msvc/include" /imsvc "$sdk/ucrt" /imsvc "$sdk/um" /imsvc "$sdk/shared" \
        "/Fo$out/build/$src-test-x64.obj" "$here/$src.c"
    objs="$objs $out/build/$src-test-x64.obj"
done
lld-link-22 /nologo /machine:x64 /subsystem:console,10.0 /dynamicbase /nxcompat /guard:cf \
    /opt:ref /opt:icf /release "/out:$out/d3d11test.exe" \
    "/libpath:$msvc/lib/x64" "/libpath:$tc/sdklib/c/um/x64" "/libpath:$tc/sdklib/c/ucrt/x64" \
    $objs libcmt.lib libucrt.lib libvcruntime.lib kernel32.lib user32.lib advapi32.lib bcrypt.lib
ls -l "$out"/VitaControl*.exe "$out/storetest.exe" "$out/sharetest.exe" "$out/d3d11test.exe"
