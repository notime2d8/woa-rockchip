#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Runs rkclock.c's own RkApply on a made-up firmware and clock: right after a
speed above 750 is set, a clock that runs too fast, stands still or is refused
has to end at 750 with that speed taken away; one without power does not."""
import re, subprocess, sys, tempfile
from pathlib import Path
here = Path(__file__).resolve().parent
src = (here.parents[2] / 'drivers/power/rkclock/rkclock.c').read_text()
end = src.index('static VOID\nRkApplyAll (')
start = src.rindex('// One unit, once a second', 0, end)
body = src[start:end]
test = r'''
#include <stdio.h>
#include <string.h>
#define __inline inline
typedef unsigned int ULONG; typedef int INT; typedef unsigned char BOOLEAN; typedef unsigned long long ULONG64; typedef void VOID;
#define _In_
#define TRUE 1
#define FALSE 0
#define min(a,b) ((a) < (b) ? (a) : (b))
#define RKCLOCK_GPU 0
#define RKCLOCK_NPU 1
#define ZONE_GPU 5
#define ZONE_NPU 6
#define AUTO_MHZ 750
#define SIP_PERF_SET 1
#define SIP_PERF_GET 2
#define KernelMode 0
typedef struct { long long QuadPart; } LARGE_INTEGER;
#include "@POLICY@"
typedef struct { ULONG Want[2], Goal[2], Set[2], Max[2]; CP_HEAT Heat[2]; } RK_DEVICE, *PRK_DEVICE;
enum { GOOD, TOO_FAST, STOPPED, REFUSED, NO_POWER, POWER_LOST };
static int mode, waited, sets; static ULONG now;
static BOOLEAN RkFirmware (ULONG64 f, ULONG u, ULONG mhz, ULONG *o) {
  (void)u; BOOLEAN ok = TRUE;
  if (f == SIP_PERF_SET) {
    sets++;
    if (mode == NO_POWER) ok = FALSE;
    else if (mhz <= 750) now = mhz == 750 ? 750 : mhz * 99 / 100;
    else if (mode == REFUSED) { ok = FALSE; now = 594; }
    else now = mode == TOO_FAST ? mhz + 6 + mhz / 9 : mode == STOPPED ? 0 : mhz - 8;
  }
  o[0] = 0; o[1] = mode == NO_POWER ? 0 : now; o[2] = 850000; return ok;
}
static BOOLEAN RkTemperature (PRK_DEVICE d, ULONG z, INT *c) { (void)d; (void)z; *c = 50000; return TRUE; }
static void KeDelayExecutionThread (int a, int b, LARGE_INTEGER *w) { (void)a; (void)b; (void)w; waited++; if (mode == POWER_LOST) now = 0; }
@BODY@
static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("unit %d %u MHz mode %d, line %d: %s (now %u set %u max %u)\n", u, m, mode, __LINE__, #c, now, d.Set[u], d.Max[u]); } } while (0)
int main (void) {
  static const ULONG fast[] = { 800, 900, 1000 };
  for (int old = 0; old < 2; old++) for (int u = 0; u < 2; u++) for (int i = 0; i < 3; i++) for (int tick = 0; tick < 2; tick++) for (mode = GOOD; mode <= POWER_LOST; mode++) {
    ULONG m = fast[i], top = u || !old ? 1000 : 900; RK_DEVICE d; memset (&d, 0, sizeof d);
    if (m > top) continue;                                          // firmware whose GPU ends at 900
    if (!u && (mode == NO_POWER || mode == POWER_LOST)) continue;   // the GPU's power stays on
    d.Want[u] = d.Goal[u] = m; d.Max[u] = top; CpHeatReset (&d.Heat[u]); now = 750; waited = sets = 0;
    RkApply (&d, u, tick);
    if (mode == GOOD) { CHECK (now == m - 8 && d.Set[u] == m && d.Max[u] == top); sets = 0; for (int t = 0; t < 9; t++) RkApply (&d, u, TRUE); CHECK (sets == 0 && now == m - 8); }
    else if (mode == NO_POWER) { CHECK (d.Set[u] == 0 && d.Max[u] == 1000 && d.Want[u] == m); mode = GOOD; RkApply (&d, u, TRUE); CHECK (now == m - 8 && d.Set[u] == m); mode = NO_POWER; }
    else if (mode == POWER_LOST) { CHECK (d.Set[u] == 0 && d.Max[u] == 1000 && d.Want[u] == m); }
    else if (u && mode == STOPPED) { CHECK (d.Set[u] == 0 && d.Want[u] == m); }
    else { CHECK (now == 750 && d.Set[u] == 750 && d.Max[u] < m && d.Want[u] == d.Max[u] && d.Goal[u] == d.Max[u] && waited == 1);
      for (int t = 0; t < 9; t++) RkApply (&d, u, TRUE);
      CHECK (now == 750 && d.Max[u] == 750); }
  }
  printf ("%d checks, %d failed\n", checks, failed); return failed != 0;
}
'''.replace('@POLICY@', str(here.parents[2] / 'drivers/power/rkclock/clock_policy.h')).replace('@BODY@', body)
with tempfile.TemporaryDirectory() as d:
    c = Path(d) / 't.c'; c.write_text(test)
    subprocess.run(['cc', '-O1', '-Wall', '-Wextra', '-Wno-sign-compare', '-o', d + '/t', str(c)], check=True)
    sys.exit(subprocess.run([d + '/t']).returncode)
