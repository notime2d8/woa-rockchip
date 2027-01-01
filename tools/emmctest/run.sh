#!/bin/sh
# Builds and runs emmctest in a temporary folder. DRIVER= names another copy of drivers/sd/dwcsdhc.
set -e
here=$(cd "$(dirname "$0")" && pwd)
src=${DRIVER:-$here/../../drivers/sd/dwcsdhc}
get="$here/../mshcbusytest/extract.sh"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# the register names, the extension and the error codes of dwcsdhc.h
{
    sed -n '/^#define SDHC_SYSADDR/,/^#define SDHC_SPEC_VERSION_3/p' "$src/dwcsdhc.h"
    sed -n '/^typedef struct _SDHC_EXTENSION {/,/^} SDHC_EXTENSION/p' "$src/dwcsdhc.h"
    sed -n '/^#define SDHC_RECORDED_ERRORS/p' "$src/dwcsdhc.h" "$src/dwcsdhc.cpp"
    # its body, not its declaration
    awk '/^SdhcConvertErrorToStatus\(/ { on = 1; text = "NTSTATUS\n" }
         on { text = text $0 "\n" }
         on && /^    \);/ { on = 0 }
         on && /^}/ { printf "%s", text; exit }' "$src/dwcsdhc.h"
} > "$tmp/header.inc"

# the driver's own variables and functions
{
    sed -n '/^static BOOLEAN s_Hs200Parameter;/,/^INIT_SEGMENT_BEGIN;/p' "$src/dwcsdhc.cpp" | sed '$d'
    "$get" "$src/dwcsdhc.cpp" SdhcHs200NoteSector SdhcProcessRecordedEvents \
        SdhcResetHost DwcSdhcRkConfigurePhy DwcSdhcRkSetClock
    sed -n '/^SdhcStateValue($/,/^SdhcSetVoltage($/p' "$src/dwcsdhc.cpp" | sed '1i VOID' | head -n -3
    "$get" "$src/dwcsdhc.cpp" SdhcSetSpeed SdhcSetHighSpeed SdhcExecuteTuning SdhcIsBusTest SdhcSendCommand
} > "$tmp/functions.inc"

g++ -std=gnu++17 -O1 -g -Wall -Wextra -Werror -Wno-unused-function -Wno-unused-variable -Wno-unused-parameter -Wno-multichar \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$tmp" -I"$src" -o "$tmp/emmctest" "$here/main.cpp"
"$tmp/emmctest"
