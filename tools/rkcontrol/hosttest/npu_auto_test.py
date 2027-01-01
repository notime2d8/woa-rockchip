#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Runs rkclock.c's own timer, settings, power and ACPI code on a made-up
firmware, NPU and time: the automatic speeds and their trial."""
import re, subprocess, sys, tempfile
from pathlib import Path
here = Path(__file__).resolve().parent
src = (here.parents[2] / 'drivers/power/rkclock/rkclock.c').read_text()
def fn(name):
    m = re.search(r'^(?:static )?\w+\n%s \(\n.*?^}\n' % name, src, re.S | re.M)
    assert m, name
    return m.group(0)
names = ['RkNow', 'RkGoals', 'RkSafeGoals', 'RkEndTrial', 'RkEvaluate', 'RkNpuWork', 'RkLook', 'RkApply', 'RkApplyAll', 'RkAim', 'RkLoad',
         'RkSettings', 'RkEvtTimer', 'RkEvtD0Entry', 'RkEvtD0Exit']
body = '\n'.join(fn(n) for n in names)
defs = '\n'.join(re.findall(r'^#define (?:NPU_LOAD|TICK_MS|LOAD_MS|PROVEN_TICKS|HOLD_TRIES|AUTO_MHZ)\b.*$', src, re.M))
ctl = (here.parents[2] / 'drivers/power/rkclock/rkclockctl.h').read_text()
test = r'''
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#define __inline inline
#define DEFINE_GUID(...) extern int guid_
typedef uint32_t ULONG; typedef int INT; typedef unsigned char BOOLEAN; typedef uint64_t ULONG64; typedef uintptr_t ULONG_PTR;
typedef void VOID; typedef int NTSTATUS; typedef int WDFKEY; typedef unsigned short USHORT; typedef void *WDFDEVICE, *WDFTIMER; typedef int WDF_POWER_DEVICE_STATE;
#define _In_
#define _In_opt_
#define _Out_
#define TRUE 1
#define FALSE 0
#define MAXULONG 0xFFFFFFFFu
#define min(a,b) ((a) < (b) ? (a) : (b))
#define KernelMode 0
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER -1
#define STATUS_ACPI_INVALID_DATA -2
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define RtlZeroMemory(p,n) memset(p,0,n)
#define RtlCopyMemory memcpy
#define ZONE_GPU 5
#define ZONE_NPU 6
#define SIP_PERF_SET 1
#define SIP_PERF_GET 2
#define CTL_CODE(a,b,c,d) (b)
@CTL@
@DEFS@
typedef struct { long long QuadPart; } LARGE_INTEGER;
#include "@POLICY@"
typedef struct { ULONG Want[2], Goal[2], Set[2], Max[2], High, Trial, Profile, Hold, FellBack; BOOLEAN Held, Running, CanLook; CP_HEAT Heat[2]; CP_LOAD Load; ULONG64 Ticked, Looked; int Lock; void *Timer, *Device; } RK_DEVICE, *PRK_DEVICE;
static RK_DEVICE d;
#define RkGetDevice(x) (&d)
#define WdfTimerGetParentObject(x) (x)
static ULONG64 ms = 100000, due; static int locked, bad, evals, saves;
static void WdfWaitLockAcquire (int l, void *t) { (void)l; (void)t; bad += locked++; }
static void WdfWaitLockRelease (int l) { (void)l; bad += --locked; }
#define WDF_REL_TIMEOUT_IN_MS(x) (x)
#define WDF_REL_TIMEOUT_IN_SEC(x) ((x) * 1000)
static void WdfTimerStart (void *t, int v) { (void)t; due = ms + v; }
static void WdfTimerStop (void *t, int w) { (void)t; (void)w; bad += locked; due = 0; }
static ULONG64 KeQueryInterruptTime (void) { return ms * 10000; }
static void KeDelayExecutionThread (int a, int b, LARGE_INTEGER *w) { (void)a; (void)b; (void)w; }
/* ACPI */
#define ACPI_EVAL_INPUT_BUFFER_SIGNATURE 0x43696541
#define ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE 0x426F6541
#define ACPI_METHOD_ARGUMENT_INTEGER 0
#define IOCTL_ACPI_EVAL_METHOD 7
#define WDF_REQUEST_SEND_OPTION_IGNORE_TARGET_STATE 1
typedef struct { ULONG Signature; union { unsigned char MethodName[4]; ULONG MethodNameAsUlong; }; } ACPI_EVAL_INPUT_BUFFER;
#define ACPI_EVAL_INPUT_BUFFER_SIMPLE_INTEGER_SIGNATURE 0x49696541
typedef struct { ULONG Signature; union { unsigned char MethodName[4]; ULONG MethodNameAsUlong; }; ULONG IntegerArgument; } ACPI_EVAL_INPUT_BUFFER_SIMPLE_INTEGER;
typedef struct { USHORT Type, DataLength; ULONG Argument; } ARG;
typedef struct { ULONG Signature, Length, Count; ARG Argument[1]; } ACPI_EVAL_OUTPUT_BUFFER;
typedef struct { void *p; ULONG n; } WDF_MEMORY_DESCRIPTOR; typedef int WDF_REQUEST_SEND_OPTIONS;
#define WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(m,b,s) ((m)->p = (b), (m)->n = (s))
#define WDF_REQUEST_SEND_OPTIONS_INIT(o,f) (*(o) = (f))
#define WdfDeviceGetIoTarget(x) (x)
enum { WORKS, MISSING, SHORT_REPLY, STRING, NO_VALUE } acpi; static ULONG work;
static NTSTATUS WdfIoTargetSendIoctlSynchronously (void *t, void *r, int code, WDF_MEMORY_DESCRIPTOR *i, WDF_MEMORY_DESCRIPTOR *o, int *f, ULONG_PTR *n) {
  (void)t; (void)r; (void)f; ACPI_EVAL_OUTPUT_BUFFER *b = o->p; evals++;
  bad += code != 7 || i->n != 8 || memcmp (((ACPI_EVAL_INPUT_BUFFER *)i->p)->MethodName, "NLOD", 4);
  if (acpi == MISSING) return -5;
  b->Signature = ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE; b->Length = sizeof *b; b->Count = acpi != NO_VALUE;
  b->Argument[0].Type = acpi == STRING; b->Argument[0].DataLength = 4; b->Argument[0].Argument = work;
  *n = acpi == SHORT_REPLY ? 12 : sizeof *b; return 0;
}
/* registry, power mode */
#define NONE 0xDEAD
static ULONG gpuStored, gpuHigh, gpuHold, gpuProfile = CP_BALANCED, gpuGoal = NONE, gpuMax = 900;
static ULONG stored = 300, storedTrial; static int saveFails;
#define KEY_QUERY_VALUE 0
#define KEY_SET_VALUE 1
static NTSTATUS RkOpenKey (int a, WDFKEY *k) { (void)a; *k = 0; return 0; }
static void WdfRegistryClose (WDFKEY k) { (void)k; }
static ULONG RkRead (WDFKEY k, const wchar_t *n, ULONG e) { (void)k; return !wcscmp (n, L"NpuMHz") ? stored == NONE ? e : stored : !wcscmp (n, L"Trial") ? storedTrial : !wcscmp (n, L"GpuMHz") ? gpuStored : !wcscmp (n, L"High") ? gpuHigh : !wcscmp (n, L"Hold") ? gpuHold : !wcscmp (n, L"Profile") ? gpuProfile : !wcscmp (n, L"GpuGoal") && gpuGoal != NONE ? gpuGoal : e; }
static void RkWrite (WDFKEY k, const wchar_t *n, ULONG v) { (void)k; if (!wcscmp (n, L"Hold")) gpuHold = v; else { bad += wcscmp (n, L"Trial") != 0; storedTrial = v; } }
static ULONG mode = CP_BALANCED;
static ULONG RkProfile (void) { return mode; }
static NTSTATUS RkSave (PRK_DEVICE x) { saves++; if (saveFails) return -9; stored = x->Want[1]; storedTrial = x->Trial; gpuStored = x->Want[0]; gpuHigh = x->High; gpuProfile = x->Profile; gpuGoal = x->Goal[0]; gpuHold = x->Hold; return 0; }
static void RkSigns (PRK_DEVICE x, BOOLEAN on) { (void)x; (void)on; bad += locked; }
/* chip */
static int npuOff, asks; static ULONG clk[2] = { 750, 300 }; static INT npuC = 45000; static int npuSets;
static BOOLEAN RkFirmware (ULONG64 f, ULONG u, ULONG m, ULONG *o) { bad += !locked && f == SIP_PERF_SET; if (u && npuOff) { asks += f == SIP_PERF_SET; o[0] = o[1] = 0; o[2] = 850000; return f == SIP_PERF_GET; } if (f == SIP_PERF_SET) { clk[u] = m; npuSets += u; } o[0] = 0; o[1] = clk[u] == 750 ? 750 : clk[u] < 750 ? clk[u] * 99 / 100 : clk[u] - 8; o[2] = 850000; return TRUE; }
static BOOLEAN RkTemperature (PRK_DEVICE x, ULONG z, INT *c) { (void)x; *c = z == ZONE_NPU ? npuC : 45000; return TRUE; }
@BODY@
static int checks, failed, late;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf ("line %d: %s (clock %u want %u goal %u busy %d at %llu)\n", __LINE__, #c, clk[1], d.Want[1], d.Goal[1], d.Load.Busy, (unsigned long long)ms); } } while (0)
static void run (int t) { ULONG64 end = ms + t; while (due && due + late <= end) { ms = due + late; due = 0; RkEvtTimer (0); } ms = end; }
static NTSTATUS set (ULONG npu, ULONG high) { RKCLOCK_SETTINGS s = { sizeof s, high, { 0, npu } }; WdfWaitLockAcquire (0, 0); NTSTATUS r = RkSettings (&d, &s); WdfWaitLockRelease (0); return r; }
static NTSTATUS setGpu (ULONG gpu, ULONG high) { RKCLOCK_SETTINGS s = { sizeof s, high, { gpu, d.Want[1] } }; WdfWaitLockAcquire (0, 0); NTSTATUS r = RkSettings (&d, &s); WdfWaitLockRelease (0); return r; }
static void start (void) { ULONG w; memset (&d, 0, sizeof d); d.Max[0] = gpuMax; d.Max[1] = 1000; d.CanLook = NT_SUCCESS (RkNpuWork (&d, &w)); CpLoadReset (&d.Load); RkLoad (&d); RkEvtD0Entry (0, 0); }
int main (void) {
  for (late = 0; late <= 200; late += 100) {
    acpi = WORKS; work = 0; npuC = 45000; stored = 300; storedTrial = 0;
    start (); CHECK (clk[1] == 300 && d.CanLook); evals = 0; run (10000); CHECK (clk[1] == 300 && evals == 0);   // the default asks nothing
    CHECK (set (0, 0) == 0 && clk[1] == 750 && stored == 0);                     // busy until seen quiet
    run (2500); CHECK (clk[1] == 750); run (1500); CHECK (clk[1] == 300);
    npuSets = 0; run (20000); CHECK (clk[1] == 300 && npuSets == 0);             // stays, and keeps looking
    work = 1; run (500); CHECK (clk[1] == 750); npuSets = 0; run (30000); CHECK (clk[1] == 750 && npuSets == 0);
    for (int i = 0; i < 20; i++) { work = 0; run (2000); CHECK (clk[1] == 750); work = 1; run (500); }   // pauses between jobs
    CHECK (npuSets == 0);
    work = MAXULONG; run (20000); CHECK (clk[1] == 750);                         // not known: stays fast
    work = 0; run (4000); CHECK (clk[1] == 300); work = MAXULONG; run (9000); CHECK (clk[1] == 300);   // or slow
    work = 2; run (3000); CHECK (clk[1] == 300);
    for (int b = MISSING; b <= NO_VALUE; b++) { work = 1; acpi = b; run (2000); CHECK (clk[1] == 300); }   // broken answers
    acpi = WORKS; work = 1; run (500); CHECK (clk[1] == 750);
    npuC = 87000; run (40000); CHECK (clk[1] == 300 && d.Load.Busy);             // heat wins over work
    npuC = 45000; run (1000); CHECK (clk[1] == 300); run (200000); CHECK (clk[1] == 750);
    // the seconds that heat counts are no faster than with a fixed speed
    ULONG64 t0; int took[2];
    for (int a = 0; a < 2; a++) { npuC = 45000; CHECK (set (a ? 0 : 750, 0) == 0); run (100000); CHECK (clk[1] == 750); npuC = 87000; t0 = ms; while (clk[1] == 750 && ms < t0 + 60000) run (50); took[a] = (int)(ms - t0); }
    CHECK (took[1] >= took[0] - 1000); npuC = 45000; run (200000);
    CHECK (set (900, 0) != 0 && clk[1] == 750 && d.Want[1] == 0);                // refused: still automatic
    CHECK (set (900, RKCLOCK_HIGH_NPU) == 0 && clk[1] == 900 && storedTrial); evals = 0; work = 0;
    run (30000); CHECK (storedTrial && evals == 0 && clk[1] == 900); run (90000); CHECK (!storedTrial && clk[1] == 900);
    CHECK (set (0, 0) == 0 && clk[1] == 750); run (5000); CHECK (clk[1] == 300);
    CHECK (set (600, 0) == 0 && clk[1] == 600); run (9000); CHECK (clk[1] == 600);
    saveFails = 1; CHECK (set (0, 0) != 0 && clk[1] == 600 && d.Want[1] == 600); saveFails = 0;
    // sleep and restart in Automatic
    CHECK (set (0, 0) == 0); run (5000); CHECK (clk[1] == 300);
    RkEvtD0Exit (0, 0); evals = 0; ms += 3600000; run (10000); CHECK (evals == 0 && !d.Running);
    RkEvtD0Entry (0, 0); CHECK (clk[1] == 750); run (2500); CHECK (clk[1] == 750); run (1500); CHECK (clk[1] == 300);
    RkEvtD0Exit (0, 0); start (); CHECK (d.Want[1] == 0 && clk[1] == 750); run (4000); CHECK (clk[1] == 300);
    RkEvtD0Exit (0, 0); acpi = MISSING; start (); CHECK (d.Want[1] == 300 && clk[1] == 300 && !d.CanLook);   // older firmware
    CHECK (set (0, 0) != 0 && clk[1] == 300 && set (750, 0) == 0 && clk[1] == 750);
    evals = 0; run (9000); CHECK (evals == 0); RkEvtD0Exit (0, 0);
    // nothing saved: automatic where the firmware tells, else 300; a saved one is kept
    stored = NONE; start (); CHECK (d.Want[1] == 300 && clk[1] == 300); RkEvtD0Exit (0, 0);
    acpi = WORKS; work = 0; start (); CHECK (d.Want[1] == 0 && clk[1] == 750); run (4000); CHECK (clk[1] == 300); work = 1; run (500); CHECK (clk[1] == 750); RkEvtD0Exit (0, 0);
    stored = 300; start (); CHECK (d.Want[1] == 300 && clk[1] == 300); RkEvtD0Exit (0, 0);
    stored = 1234; start (); CHECK (d.Want[1] == 0); RkEvtD0Exit (0, 0);
    stored = 1000; storedTrial = 7; start (); CHECK (d.Want[1] == 0 && clk[1] == 750 && d.FellBack && stored == 0 && !storedTrial); RkEvtD0Exit (0, 0);   // after a crash
    acpi = MISSING; stored = 1000; storedTrial = 7; start (); CHECK (d.Want[1] == 300 && d.FellBack); RkEvtD0Exit (0, 0);
    npuOff = 1; acpi = WORKS; stored = 0; work = 0; start (); evals = asks = 0; run (10000);      // no power: asked for once a second
    CHECK (d.Want[1] == 0 && !d.Set[1] && evals == 0 && asks >= 7 && asks <= 11);
    npuOff = 0; clk[1] = 594; run (1300); CHECK (clk[1] == 750); run (4500); CHECK (clk[1] == 300 && stored == 0); RkEvtD0Exit (0, 0);
  }
  // the GPU: 900 by itself, on trial the first time; 1000 with the switch, where the firmware has it
#define CRASH start ()
#define STOP RkEvtD0Exit (0, 0)
  late = 0; acpi = WORKS; stored = 0; work = 0; storedTrial = gpuHold = 0; gpuGoal = NONE; gpuMax = 900;
  start (); CHECK (clk[0] == 900 && storedTrial && !d.FellBack); run (30000); CHECK (storedTrial); run (60000); CHECK (!storedTrial && clk[0] == 900); STOP;
  start (); CHECK (clk[0] == 900 && !storedTrial); CHECK (setGpu (1000, RKCLOCK_HIGH_GPU) != 0 && setGpu (900, 0) == 0 && clk[0] == 900 && setGpu (400, 0) == 0 && clk[0] == 400);
  mode = CP_PERFORMANCE; CHECK (setGpu (0, RKCLOCK_HIGH_GPU) == 0 && clk[0] == 900); run (90000); CHECK (!storedTrial); STOP;
  gpuMax = 1000; start (); CHECK (clk[0] == 1000 && storedTrial); STOP; CHECK (!storedTrial && !gpuHold);     // newer firmware; an orderly stop is no crash
  start (); CHECK (clk[0] == 1000 && !storedTrial && !d.FellBack); CHECK (setGpu (0, 0) == 0 && clk[0] == 900 && setGpu (1000, 0) != 0); run (90000); STOP;
  mode = CP_POWERSAVE; start (); run (2000); CHECK (clk[0] == 400 && !storedTrial); STOP; mode = CP_BALANCED; start (); run (2000); CHECK (clk[0] == 900 && storedTrial); run (90000); STOP;
  // stopped while it was new: 750 for one start; then once more; then until something changes
  gpuGoal = NONE; start (); CHECK (clk[0] == 900 && storedTrial); CRASH; CHECK (d.FellBack && clk[0] == 750 && !storedTrial && gpuHold == 1); run (90000); CHECK (clk[0] == 750 && gpuHold == 1); STOP;
  start (); CHECK (clk[0] == 900 && storedTrial && !d.FellBack && gpuHold == 1); run (90000); CHECK (clk[0] == 900 && !storedTrial && !gpuHold); STOP;
  gpuGoal = NONE; start (); CRASH; STOP; start (); CHECK (clk[0] == 900 && gpuHold == 1); CRASH; CHECK (clk[0] == 750 && gpuHold == 2); STOP;
  start (); CHECK (clk[0] == 750 && !storedTrial && !d.FellBack); run (90000); CHECK (clk[0] == 750 && gpuHold == 2); mode = CP_PERFORMANCE; run (2000); CHECK (clk[0] == 900 && storedTrial && !gpuHold); run (90000); CHECK (!storedTrial); STOP;
  // a chosen speed is given up with it
  start (); CHECK (setGpu (1000, RKCLOCK_HIGH_GPU) == 0 && clk[0] == 1000 && storedTrial); CRASH; CHECK (d.FellBack && !d.Want[0] && clk[0] == 750); STOP; mode = CP_BALANCED;
  // nothing can be written down: nothing new
  gpuGoal = NONE; gpuHold = 0; saveFails = 1; start (); CHECK (clk[0] == 750 && !storedTrial && !d.Trial); saveFails = 0; run (5000); STOP;
  CHECK (bad == 0);
  printf ("%d checks, %d failed\n", checks, failed); return failed != 0;
}
'''
ctl = re.sub(r'^#(include|pragma).*$', '', ctl, flags=re.M)
test = (test.replace('#include <stdint.h>', '#include <stdint.h>\n#include <wchar.h>').replace('@CTL@', ctl).replace('@DEFS@', defs)
        .replace('@POLICY@', str(here.parents[2] / 'drivers/power/rkclock/clock_policy.h')).replace('@BODY@', body))
with tempfile.TemporaryDirectory() as t:
    c = Path(t) / 't.c'; c.write_text(test)
    subprocess.run(['cc', '-O1', '-g', '-fsanitize=address,undefined', '-Wall', '-Wextra', '-Wno-sign-compare', '-Wno-multichar', '-Wno-unused-function', '-Wno-unused-parameter', '-o', t + '/t', str(c)], check=True)
    sys.exit(subprocess.run([t + '/t']).returncode)
