#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Tests the copy without user data on made-up eMMC files, under Wine:
#   android.sh <emmcbackuptest-x64.exe> <empty folder>      (WINE as for run.sh)
set -u
exe=$(realpath "$1") here=$(cd "$(dirname "$0")" && pwd) wine=${WINE:-wine}
bad=0 good=0
cd "$2" || exit 1
run() { "$wine" "$exe" "$@" 2>/dev/null | tr -d '\r' > last.txt; }
is() { if grep -q -- "$2" last.txt; then good=$((good + 1)); else bad=$((bad + 1)); echo "FAILED: $1"; cat last.txt; fi; }
py() { python3 "$here/android.py" "$@" > last.txt 2>&1; }
save() { rm -f ./*-Android-*.img.gz ./*-Factory-*.txt; run backup . --factory --disk "$1" --board Vita; }
back() { run restore copy.gz --erase --no-backup --disk "$1" --board Vita "${@:2}"; }

py make source.bin 1
save source.bin; is "saved" "result 0 "; is "as signed" "boot files unchanged, kept: vendor storage, security, frp$"
mv ./*-Android-*.img.gz copy.gz; rm -f ./*-Android-*.txt
gunzip -t copy.gz && gunzip -c copy.gz > copy.bin; py saved source.bin copy.bin; is "what is left out" right

py make target.bin 2; cp target.bin before.bin
run restore copy.gz --erase --disk target.bin --board Vita; is "no word about a backup" "There is no backup of what is on the eMMC now.*Nothing was changed"; cmp -s before.bin target.bin && echo same > last.txt; is "untouched" same
back target.bin; is "restored" "result 0 "; py restored before.bin target.bin copy.bin; is "own keys kept" right
cp before.bin target.bin; back target.bin --stop 40; is "broken off" "incomplete 1"
back target.bin --stop 8; is "again broken off" "incomplete 1"
back target.bin; is "again" "result 0 "; py restored before.bin target.bin copy.bin; is "own keys still kept" right
for edge in 1 2 3 4 5; do    # power lost between the writes to the first and last MB
    cp before.bin target.bin; back target.bin --stop-edge $edge; is "stopped at edge write $edge" "result 1[12] .*incomplete 1"
    back target.bin; is "again after $edge" "result 0 "; py restored before.bin target.bin copy.bin; is "own keys kept after $edge" right
done

for kind in moved unknown slots; do
    py make other.bin 3 $kind; cp other.bin other2.bin
    back other.bin; is "$kind target" "could not be kept"; cmp -s other.bin other2.bin && echo same > last.txt; is "$kind target untouched" same
done
head -c 100663296 /dev/zero > empty.bin; back empty.bin; is "empty target" "could not be kept"

for kind in changed unsigned; do py make s.bin 4 $kind; save s.bin; is "$kind" "CHANGED"; done
py make s.bin 4 unknown; save s.bin; is "unknown partition" "(photos)"
py make s.bin 4 slots; save s.bin; is "two slots" "(boot_a)"
py make s.bin 4 scratch; save s.bin; is "changed super" "(super was changed)"
py make s.bin 4 keepmost; save s.bin; is "64 MB kept" "result 0 "; f=$(echo ./*Android*.img.gz); run check "$f"; is "64 MB kept: the file is good" "result 0 "
py make s.bin 4 keeptoomuch; save s.bin; is "more than 64 MB kept" "(frp)"
py make s.bin 4 backup; save s.bin; is "backup not empty" "backup is not empty"
ls ./*.gz* > last.txt; is "nothing left behind" "^./copy.gz$"; grep -q part last.txt && bad=$((bad + 1))
save empty.bin; is "no partitions" "no partition table"
rm -f ./*.bin ./*.gz last.txt
echo "$good passed, $bad failed"
[ $bad = 0 ]
