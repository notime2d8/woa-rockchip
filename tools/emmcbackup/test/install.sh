#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Tests writing a Windows image, on made-up files, under Wine:
#   install.sh <emmcbackuptest-x64.exe> <empty folder>      (WINE as for run.sh)
set -u
exe=$(realpath "$1") here=$(cd "$(dirname "$0")" && pwd) wine=${WINE:-wine}
bad=0 good=0
cd "$2" || exit 1
run() { "$wine" "$exe" "$@" 2>/dev/null | tr -d '\r' > last.txt; }
is() { if grep -q -- "$2" last.txt; then good=$((good + 1)); else bad=$((bad + 1)); echo "FAILED: $1"; cat last.txt; fi; }
put() { run install "$1" --erase --no-backup --disk disk.bin --board "${2:-Indiedroid Nova}" "${@:3}"; }
fresh() { head -c "${1:-62914560}" /dev/zero | tr '\0' 'U' > disk.bin; }
untouched() { [ "$(tr -d U < disk.bin | wc -c)" = 0 ] && echo same > last.txt; is "$1: untouched" same; }
written() {
    python3 - <<'P' > last.txt 2>&1
i, d = open('a.img', 'rb').read(), open('disk.bin', 'rb').read()
rest = d[len(i):]
print('right' if d[:len(i)] == i and rest[-min(1 << 20, len(rest)):].count(0) == min(1 << 20, len(rest)) else 'wrong')
P
    is "$1: the image is on it" right
}
for kind in "" odd; do
    python3 "$here/image.py" a.img $kind; sha256sum a.img > a.img.sha256
    run look a.img; is "look" "complete and undamaged"
    fresh; put a.img; is "install .img $kind" "Written and compared"; written ".img $kind"
    for how in "-1" "-9" "-9 -n"; do
        gzip -c $how a.img > a.img.gz
        fresh; put a.img.gz; is "install gzip $how $kind" "Written and compared"; written "gzip $how $kind"
    done
    (head -c 20000001 a.img | gzip -c; tail -c +20000002 a.img | gzip -1 -c) > a.img.gz
    fresh; put a.img.gz; is "two members $kind" "Written and compared"; written "two members $kind"
done
fresh $((45 << 20)); put a.img; is "just as large" "Written and compared"; cmp -s a.img disk.bin && echo right > last.txt; is "just as large: same" right
put a.img "Indiedroid Nova" --stop 20; is "broken off" "NOT complete"; put a.img; is "again" "Written and compared"

fresh $((44 << 20)); put a.img; is "too large" "needs an eMMC of"; untouched "too large"
fresh; put a.img "RG Vita Pro"; is "for another board" "Nothing was changed"; untouched "for another board"
gzip -c a.img > whole.gz; rm a.img.sha256
head -c -9 whole.gz > cut.img.gz; put cut.img.gz; is "cut off" "end is missing"; untouched "cut off"
head -c 5000000 whole.gz > cut.img.gz; put cut.img.gz; is "cut in half" "end is missing"
cp whole.gz bad.img.gz; printf XX | dd of=bad.img.gz bs=1 seek=9000000 conv=notrunc status=none; put bad.img.gz; is "damaged" "damaged"; untouched "damaged"
head -c 40000000 a.img > cut.img; put cut.img; is "cut .img" "not a Windows image"
run look a.img; is "no list" "no .sha256 file"
echo "0000 x" > a.img.sha256; put a.img; is "wrong list" "checksum is wrong"; untouched "wrong list"; rm a.img.sha256
for kind in linux other; do python3 "$here/image.py" b.img $kind; put b.img; is "$kind" "not a Windows image"; untouched "$kind"; done
run install a.img --disk disk.bin; is "without --erase" "add --erase"

# the backup from before, and what is on the eMMC now
nova() { run "$@" --disk disk.bin --board "Indiedroid Nova"; }
ask() { nova look a.img --ask; }
run forget; python3 "$here/image.py" a.img; python3 "$here/image.py" disk.bin linux; mkdir -p b
ask; is "no backup" "saved 0: There is no backup"
nova install a.img --erase; is "install without a backup" "no backup of what is on the eMMC now.*Nothing was changed"
nova backup b; is "backup" "result 0 "; f=$(echo b/*.img.gz); ask; is "not checked" "saved 1: .*not checked yet"
nova install a.img --erase; is "install, not checked" "not checked yet or is damaged. Nothing was changed"
nova check "$f"; ask; is "checked" "saved 3: Your backup of it: .*eMMC.*saved 20"
cp disk.bin before.bin
printf X | dd of=disk.bin bs=1 seek=$((20 * 1048576 + 1080)) conv=notrunc status=none    # as a mount does
ask; is "used since" "saved 2: .*used since"; nova install a.img --erase; is "install, used since" "result [0-9]* .*incomplete 0"; is "install, used since: why" "used since"
cp before.bin disk.bin
cp "$f" good.gz; printf X | dd of="$f" bs=1 seek=3000000 conv=notrunc status=none
nova install a.img --erase; is "damaged since" "is damaged. Nothing was changed"; cmp -s before.bin disk.bin && echo same > last.txt; is "damaged since: untouched" same
ask; is "damaged: remembered" "saved 1"
cp good.gz "$f"; nova check "$f"; ask; is "good again" "saved 3"
printf X | dd of="$f" bs=1 seek=3000000 conv=notrunc status=none; nova check "$f"; is "check" "damaged"; ask; is "failed check: remembered" "saved 1"
head -c 1000000 good.gz > "$f"; ask; is "cut off" "saved 0"; cp good.gz "$f"; nova check "$f"
nova install a.img --erase; is "install with a backup" "Written and compared"; is "install: looked again" "Checking the backup from before"
nova check "$f" --ask; is "remove: Windows is in no backup" "saved 2"
nova restore "$f" --erase; is "remove without a word" "used since"
nova restore "$f" --erase --no-backup; is "remove" "result 0 "; cmp -s before.bin disk.bin && echo same > last.txt; is "removed" same
printf Y | dd of=disk.bin bs=1 seek=$((20 * 1048576 + 1080)) conv=notrunc status=none
nova check "$f" --ask; is "an old backup" "saved 2: .*What is newer is lost"
nova restore "$f" --erase; is "an old backup: asks" "newer is lost. Nothing was changed"
nova restore "$f" --erase --no-backup; is "an old backup goes back" "result 0 "; cmp -s before.bin disk.bin && echo same > last.txt; is "an old backup is back" same
nova check "$f" --ask; is "nothing to lose" "saved 3: The eMMC was not used since"; nova restore "$f" --erase; is "nothing to lose: no word needed" "result 0 "
nova install a.img --erase --stop 20; is "broken off" "NOT complete"
nova backup b; is "backup of a half-written eMMC" "written only in part"; g=$(echo b/*-2.img.gz); nova check "$g"; ask; is "it is not remembered" "saved 2: .*since Indiedroid-Nova-eMMC-....-..-...img.gz"
nova backup b --unknown; is "a drive nobody knows" "did not say of every drive"
nova restore "$f" --erase --unknown; is "a drive nobody knows: restore" "did not say of every drive.*Nothing was changed"
run forget; rm -r b
# a larger eMMC: partitions behind the image lose their start
python3 "$here/image.py" big.img big; cp big.img disk.bin; put a.img; is "larger eMMC" "result 0 "
python3 - > last.txt 2>&1 <<'P'
d = open('disk.bin', 'rb').read()
print('right' if not any(d[60 << 20:76 << 20]) and any(d[76 << 20:80 << 20]) else 'wrong')
P
is "larger eMMC: the start of the partition behind is gone" right
rm -f ./*.img ./*.gz ./*.sha256 disk.bin last.txt
echo "$good passed, $bad failed"
[ $bad = 0 ]
