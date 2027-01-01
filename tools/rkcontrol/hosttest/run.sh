#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# All tests on the PC: run.sh <arm-trusted-firmware of a built edk2-rk3588>
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
rk=$(readlink -f "$1")/plat/rockchip/rk3588/drivers
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
cp "$here"/*.[ch] "$t"; cd "$t"
for h in "$rk"/cppc/*.h "$rk"/perf/*.h; do command grep -v '^#include' "$h" > "$(basename "$h")"; done
part() {   # <stand-ins> <source> <result>: the firmware's file, with the stand-ins for its other headers
    { printf '#include <errno.h>\n#include "%s"\n' "$1"
      for h in $(command grep -o '^#include "[^"]*"' "$2" | cut -d'"' -f2); do [ ! -f "$h" ] || echo "#include \"$h\""; done
      command grep -v '^#include' "$2"; } > "$3"
}
part cppc_stubs.h "$rk/cppc/rk3588_cppc.c" build_cppc.c
part stubs.h "$rk/perf/rk3588_perf.c" build_perf.c
gcc -O2 -w heat_test.c -o heat
gcc -O2 -w perf_test.c build_perf.c -o perf
gcc -O2 -I"$here/../../../drivers/power/rkclock" policy_test.c -o policy
g++ -std=c++17 -O2 -Wall -fshort-wchar -I"$here/../app" "$here/umd_test.cpp" -o umd
pids=()
./heat & pids+=($!); ./perf & pids+=($!); ./policy & pids+=($!); ./umd & pids+=($!)
python3 -B "$here/apply_test.py" & pids+=($!); python3 -B "$here/npu_auto_test.py" & pids+=($!)
bad=0; for p in "${pids[@]}"; do wait "$p" || bad=1; done
exit $bad
