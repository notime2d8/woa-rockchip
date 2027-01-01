#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Tests emmcbackup on made-up eMMC files, under Wine:
#   run.sh <emmcbackuptest-x64.exe> <empty folder>
# WINE names the program that runs an .exe (default: wine).
set -u
exe=$(realpath "$1") t=$(realpath "$2")
wine=${WINE:-wine}
bad=0 good=0
cd "$t" || exit 1

run() { "$wine" "$exe" "$@" 2>/dev/null | tr -d '\r' > last.txt; tail -n 1 last.txt > /dev/null; }
is() { # name, expected text in the output
    if grep -q -- "$2" last.txt; then good=$((good + 1)); else bad=$((bad + 1)); echo "FAILED: $1"; cat last.txt; fi
}
same() { if [ "$2" = "$3" ]; then good=$((good + 1)); else bad=$((bad + 1)); echo "FAILED: $1: $2 / $3"; fi; }
sum() { sha256sum < "$1" | cut -d' ' -f1; }
disk() { "$py" "$t/make.py" "$@"; }
py=python3

cat > make.py <<'P'
import random, sys
name, size, seed = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
r = random.Random(seed)
with open(name, 'wb') as f:
    f.truncate(size)
    f.write(r.randbytes(3 << 20))                       # noise from the first byte on
    f.seek(9 << 20); f.write(b'text that packs well. ' * 200000)
    f.seek(size - (2 << 20)); f.write(r.randbytes(2 << 20))
P

mkdir -p out
for size in 16777216 60000256 134217728; do
    disk a.img $size $size
    rm -f out/*
    run backup out --disk a.img --board "Test Board"
    is "backup $size" "Backup saved"
    file=$(ls out/*.img.gz)
    gunzip -t "$file"; same "gunzip -t $size" $? 0
    gunzip -c "$file" | cmp -s - a.img; same "gunzip gives every byte $size" $? 0
    same "same data $size" "$(gunzip -c "$file" | sha256sum | cut -d' ' -f1)" "$(sum a.img)"
    same "hash in the list $size" "$(grep -c "$(sum a.img)" out/*.txt)" 1
    same "no .part left $size" "$(ls out | grep -c part)" 0
    run check "$file"; is "check $size" "complete and undamaged"
    disk b.img $size 7
    run restore "$file" --erase --disk b.img --board "Test Board"
    is "restore $size" "Restored and compared"
    same "restored $size" "$(sum b.img)" "$(sum a.img)"
done
cp "$file" good.img.gz; cp out/*.txt good.txt; want=$(sum a.img); size=134217728

run backup out --disk a.img --board "Test Board"; is "second name" "Backup saved: .*-2.img.gz"
for n in 1 16; do
    rm -f out/*; run backup out --disk a.img --board "Test Board" --threads $n
    same "threads $n" "$(gunzip -c out/*.img.gz | sha256sum | cut -d' ' -f1)" "$want"
done
same "same file from 1 and 16 threads" "$(gunzip -c out/*.img.gz | sha256sum)" "$(gunzip -c good.img.gz | sha256sum)"

# broken files: refused before anything is written
broken() { # name, expected text; tests broken.img.gz
    disk b.img $size 7; before=$(sum b.img)
    run check broken.img.gz; is "check: $1" "$2"
    run restore broken.img.gz --erase --disk b.img --board "Test Board"
    is "restore: $1" "$2"; is "restore: $1" "Nothing was changed"
    same "untouched: $1" "$(sum b.img)" "$before"
}
rm -f broken.txt
bytes=$(stat -c %s good.img.gz)
head -c $((bytes / 2)) good.img.gz > broken.img.gz; broken "half" "not complete"
head -c $((bytes - 1)) good.img.gz > broken.img.gz; broken "one byte short" "not complete"
head -c 100 good.img.gz > broken.img.gz; broken "only a start" "not a backup"
(cat good.img.gz; echo more) > broken.img.gz; broken "longer" "damaged"
cp good.img.gz broken.img.gz; printf X | dd of=broken.img.gz bs=1 seek=$((bytes / 3)) conv=notrunc status=none; broken "one byte changed" "damaged"
cp good.img.gz broken.img.gz; printf X | dd of=broken.img.gz bs=1 seek=90 conv=notrunc status=none; broken "header changed" "damaged"
gzip -c a.img > broken.img.gz; broken "gzip of another program" "not a backup"
cp a.img broken.img.gz; broken "no gzip" "not a backup"
: > broken.img.gz; broken "empty" "not a backup"
cp good.img.gz broken.img.gz; sed 's/image: ..../image: 0000/' good.txt > broken.txt; broken "other hash in the list" "checksum is wrong"
rm -f broken.txt
# a member that was replaced by a valid one of the same length: only the hash of all can tell
"$py" - <<'P'
import struct
d = bytearray(open('good.img.gz', 'rb').read())
at, members = 0, []
while at < len(d):
    n, = struct.unpack_from('<I', d, at + 16); members.append((at, n)); at += n
empty = [m for m in members if m[1] == min(x[1] for x in members)]
import zlib
a, n = empty[0]
# the same empty block, but one byte of it is 1: packed without compression it would be longer, so rebuild the file
raw = bytearray(4 << 20); raw[5] = 1
c = zlib.compressobj(1, zlib.DEFLATED, -15); body = c.compress(bytes(raw)) + c.flush()
m = bytearray(d[a:a + 24]) + body + struct.pack('<II', zlib.crc32(raw), len(raw))
struct.pack_into('<I', m, 16, len(m))
e = d[:a] + m + d[a + n:]
struct.pack_into('<Q', e, 24 + 4 + 16, len(e))
info = 28; crc_at = info + (struct.unpack_from('<H', e, 26)[0] - 4)
struct.pack_into('<I', e, crc_at, zlib.crc32(e[info:crc_at]))
open('broken.img.gz', 'wb').write(e)
P
gunzip -t broken.img.gz; same "swapped member is valid gzip" $? 0
broken "swapped member" "checksum is wrong"

# wrong target
disk small.img $((size - 4194304)) 7; before=$(sum small.img)
run restore good.img.gz --erase --disk small.img --board "Test Board"; is "smaller eMMC" "another size"; same "smaller eMMC untouched" "$(sum small.img)" "$before"
disk large.img $((size + 4194304)) 7; before=$(sum large.img)
run restore good.img.gz --erase --disk large.img --board "Test Board"; is "larger eMMC" "another size"; same "larger eMMC untouched" "$(sum large.img)" "$before"
disk b.img $size 7; before=$(sum b.img)
run restore good.img.gz --erase --disk b.img --board "Other"; is "other board" "another computer: Test Board"; same "other board untouched" "$(sum b.img)" "$before"
run restore good.img.gz --disk b.img; is "no --erase" "add --erase"
run restore good.img.gz --erase; is "no --disk" "writes to --disk only"

# a restore that breaks off, at the start, in the middle and by Cancel: reported, does not look good, can be repeated
for how in "--stop 1" "--stop 64" "--cancel 40"; do
    disk b.img $size 7
    run restore good.img.gz --erase --disk b.img --board "Test Board" $how
    is "broken off ($how)" "NOT complete"
    same "first and last MB empty ($how)" "$( (head -c 1048576 b.img; tail -c 1048576 b.img) | tr -d '\0' | wc -c)" 0
    run restore good.img.gz --erase --disk b.img --board "Test Board"
    is "repeated ($how)" "Restored and compared"; same "repeated ($how)" "$(sum b.img)" "$want"
done

# backup: cancelled, too large, bad folder
rm -f out/*
run backup out --disk a.img --board "Test Board" --cancel 20; is "backup cancelled" "Cancelled"; same "nothing left" "$(ls out | wc -l)" 0
run backup out --disk a.img --board "Test Board" --limit 2; is "limit" "not enough room"; same "nothing left (limit)" "$(ls out | wc -l)" 0
run backup nowhere --disk a.img; is "no folder" "cannot be used"
run backup out --disk missing.img; is "no eMMC" "not found"
if [ -n "${SMALL:-}" ]; then    # a folder on a drive with too little room
    run backup "$SMALL" --disk a.img --board "Test Board"; is "full disk" "not enough room"; same "nothing left (full disk)" "$(ls "$SMALL" | wc -l)" 0
fi
rm -f a.img b.img small.img large.img broken.img.gz good.* out/* last.txt make.py; rmdir out
echo "$good passed, $bad failed"
[ $bad = 0 ]
