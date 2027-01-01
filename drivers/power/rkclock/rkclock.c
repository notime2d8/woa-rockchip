/** @file
 *
 *  rkclock: the RK3588's GPU and NPU speed, as a setting.
 *
 *  TF-A does the work (rk3588_perf.c in the board's firmware): one secure
 *  call moves a clock together with its supply, and refuses what the supply
 *  does not allow.  The firmware shows the device (ACPI\RKCP0C10) only on
 *  boards where that service runs.  This driver
 *    - keeps the settings (service Parameters: GpuMHz, NpuMHz, High) and
 *      applies them at every start; 0 is automatic. Without a
 *      setting the GPU is automatic and the NPU at its lowest, 300 MHz;
 *    - follows Windows' power mode with the GPU (clock_policy.h CpGpuGoal);
 *    - looks once a second whether the graphics driver has put its own speed
 *      back (it does when it restarts), and sets the chosen one again;
 *    - runs an automatic NPU at 750 MHz while it works and at 300 otherwise;
 *    - gives speed up while the GPU or the NPU is hot (clock_policy.h);
 *    - takes a speed away again when the clock does not run as asked, or
 *      runs faster;
 *    - goes back to automatic, and to 750 MHz at most, when Windows stopped
 *      without a shutdown within a minute of a new speed above that, of either.
 *      The next start tries the automatic speed again, a second failure not.
 *  It also passes a fan mode on to the firmware, where the board has a fan
 *  that Windows may set (service Parameters: FanMode).
 *
 *  Copyright (c) 2026, Notime2d8
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 **/

#include <ntddk.h>
#include <wdf.h>
#include <acpiioct.h>
#include <initguid.h>
#include "rkclockctl.h"
#include "clock_policy.h"

// Something that changes with the power mode; which mode it is comes from the
// registry. The mode's own processor settings (the panel's hw.cpp) and the
// kind of plan.
DEFINE_GUID (RK_PROC_MIN,  0x893dee8e, 0x2bef, 0x41e0, 0x89, 0xc6, 0xb5, 0x5d, 0x09, 0x29, 0x96, 0x4c);
DEFINE_GUID (RK_PROC_MAX,  0x75b0ae3f, 0xbce0, 0x45a7, 0x8c, 0x89, 0xc9, 0x61, 0x1c, 0x25, 0xe1, 0x00);
DEFINE_GUID (RK_PLAN_KIND, 0x245d8541, 0x3943, 0x4422, 0xb0, 0x25, 0x13, 0xa7, 0x84, 0xf6, 0x79, 0xb7);
#define RK_SIGNS  3

#define SIP_PERF_SET  0x82000035ULL
#define SIP_PERF_GET  0x82000036ULL
#define PERF_FASTEST  0x100         // GET with this added to the unit: its fastest speed (rk3588_perf.h)
#define CPU_HEAT      2             // in place of a unit: the processor (rk3588_cppc.h RK3588_PERF_CPU_HEAT)

#define AUTO_MHZ      750   // the graphics driver's and the firmware's own
#define PROVEN_TICKS  60
#define HOLD_TRIES    2     // crashes in a new speed, after which only a change brings it back

#define TSADC_BASE    0xFEC00000ULL
#define TSADC_SIZE    0x1000
#define TSADC_AUTO    0x04
#define TSADC_DATA(n) (0x2C + 4 * (n))
#define CRU_BASE      0xFD7C0000ULL
#define CRU_SIZE      0x1000
#define CRU_GATE12    0x830   // bits 0-1: pclk and clk of the TSADC, 1 = off
#define CRU_RST12     0xA30   // bits 0-1: its resets, 1 = held

// Each CPU cluster's clock: which source it runs from (its clock unit) and
// what its ring oscillator counts (its GRF), as TF-A's rk3588_clk.c reads them.
#define CPU_SIZE      0x1000
#define CPU_SEL(n)    (0x300 + 4 * (n))
#define CPU_LITTLE    0             // in RkCpu, RKCLOCK_CPU's order

static const struct {
  ULONG64    Clock;
  ULONG64    Grf;
  ULONG      Count;
} RkCpu[RKCLOCK_CLUSTERS] = {
  { 0xFD818000ULL, 0xFD594000ULL, 0x60 },
  { 0xFD810000ULL, 0xFD590000ULL, 0x18 },
  { 0xFD812000ULL, 0xFD592000ULL, 0x18 },
};

// Whether the NPU has worked since the last call: 1 or 0, anything else not
// known. The firmware asks the NPU itself, because a core that is in reset or
// without power hangs the chip when it is read, and the method that resets one
// is the firmware's too. Missing in older firmware.
#define NPU_LOAD       'DOLN'         // NLOD, on this device

#define FAN_GET        'GNAF'         // FANG and FANS, on this device
#define FAN_SET        'SNAF'

#define TICK_MS        1000           // heat, trials and the power mode
#define LOAD_MS        250            // an automatic NPU's work

#define ZONE_GPU      5
#define ZONE_NPU      6

VOID RkSmc (_Inout_updates_ (4) ULONG64 *Args);

typedef struct {
  WDFDEVICE    Device;
  WDFWAITLOCK  Lock;                    // everything below
  WDFTIMER     Timer;
  PUCHAR       Tsadc;
  PUCHAR       Cru;
  PUCHAR       CpuClock[RKCLOCK_CLUSTERS];
  PUCHAR       CpuGrf[RKCLOCK_CLUSTERS];
  BOOLEAN      Running;                 // between D0 entry and exit
  ULONG        High;
  ULONG        FellBack;
  ULONG        Want[RKCLOCK_UNITS];
  ULONG        Profile;                 // CP_POWERSAVE..
  ULONG        Hold;                    // how often Windows stopped in this profile's fast speed; at HOLD_TRIES not again
  BOOLEAN      Held;                    // no fast speed until the next start, or a change
  ULONG        Goal[RKCLOCK_UNITS];     // from Want and the profile
  PVOID        Sign[RK_SIGNS];
  ULONG        Set[RKCLOCK_UNITS];      // by this driver since it started, 0 none
  CP_HEAT      Heat[RKCLOCK_UNITS];
  BOOLEAN      CanLook;                 // the firmware tells whether the NPU works
  CP_LOAD      Load;                    // the NPU's
  ULONG64      Ticked;                  // ms, the last second's work
  ULONG64      Looked;                  // ms, the last look at the NPU
  ULONG        Max[RKCLOCK_UNITS];      // what its clock has shown it can do
  ULONG        Trial;                   // ticks left until a new fast speed counts as proven
} RK_DEVICE, *PRK_DEVICE;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME (RK_DEVICE, RkGetDevice)

DRIVER_INITIALIZE                   DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD           RkEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE     RkEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE     RkEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY             RkEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT              RkEvtD0Exit;
EVT_WDF_TIMER                       RkEvtTimer;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL  RkEvtIoDeviceControl;
EVT_WDFDEVICE_WDM_IRP_PREPROCESS    RkEvtShutdown;
EVT_WDF_OBJECT_CONTEXT_CLEANUP      RkEvtDeviceCleanup;

// ---------------------------------------------------------------------------
// Settings

static ULONG
RkRead (
  _In_ WDFKEY   Key,
  _In_ PCWSTR   Name,
  _In_ ULONG    Default
  )
{
  UNICODE_STRING  Value;
  ULONG           Data = 0;

  RtlInitUnicodeString (&Value, Name);
  return NT_SUCCESS (WdfRegistryQueryULong (Key, &Value, &Data)) ? Data : Default;
}

static NTSTATUS
RkWrite (
  _In_ WDFKEY   Key,
  _In_ PCWSTR   Name,
  _In_ ULONG    Data
  )
{
  UNICODE_STRING  Value;

  RtlInitUnicodeString (&Value, Name);
  return WdfRegistryAssignULong (Key, &Value, Data);
}

static NTSTATUS
RkOpenKey (
  _In_ ACCESS_MASK  Access,
  _Out_ WDFKEY      *Key
  )
{
  return WdfDriverOpenParametersRegistryKey (WdfGetDriver (), Access, WDF_NO_OBJECT_ATTRIBUTES, Key);
}

static NTSTATUS
RkSave (
  _In_ PRK_DEVICE  Dev
  )
{
  WDFKEY    Key;
  NTSTATUS  Status = RkOpenKey (KEY_SET_VALUE, &Key);

  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  // The marker first: it has to be on the disk before the speed is used.
  Status = RkWrite (Key, L"Trial", Dev->Trial != 0);
  if (NT_SUCCESS (Status)) {
    Status = RkWrite (Key, L"High", Dev->High);
  }

  if (NT_SUCCESS (Status)) {
    Status = RkWrite (Key, L"GpuMHz", Dev->Want[RKCLOCK_GPU]);
  }

  if (NT_SUCCESS (Status)) {
    Status = RkWrite (Key, L"NpuMHz", Dev->Want[RKCLOCK_NPU]);
  }

  if (NT_SUCCESS (Status)) {
    Status = RkWrite (Key, L"Profile", Dev->Profile);
  }

  if (NT_SUCCESS (Status)) {
    Status = RkWrite (Key, L"Hold", Dev->Hold);
  }

  if (NT_SUCCESS (Status)) {
    Status = RkWrite (Key, L"GpuGoal", Dev->Goal[RKCLOCK_GPU]);
  }

  if (NT_SUCCESS (Status) && (Dev->Trial != 0)) {
    ZwFlushKey (WdfRegistryWdmGetHandle (Key));
  }

  WdfRegistryClose (Key);
  return Status;
}

static VOID
RkEndTrial (
  _In_ PRK_DEVICE  Dev
  )
{
  WDFKEY  Key;

  if (Dev->Trial == 0) {
    return;
  }

  Dev->Trial = 0;
  Dev->Hold  = 0;
  if (NT_SUCCESS (RkOpenKey (KEY_SET_VALUE, &Key))) {
    RkWrite (Key, L"Trial", 0);
    RkWrite (Key, L"Hold", 0);
    WdfRegistryClose (Key);
  }
}

// Windows keeps its power mode as a GUID in text; none is balanced.
static ULONG
RkProfile (
  VOID
  )
{
  static const PCWSTR Names[] = { L"961cc777-2547-4f9d-8174-7d86181b8a7a", NULL, L"ded574b5-45a0-4f42-8737-46345c09c238" };
  DECLARE_CONST_UNICODE_STRING (Path, L"\\Registry\\Machine\\System\\CurrentControlSet\\Control\\Power\\User\\PowerSchemes");
  DECLARE_CONST_UNICODE_STRING (Name, L"ActiveOverlayAcPowerScheme");
  DECLARE_UNICODE_STRING_SIZE (Text, 64);
  UNICODE_STRING  One;
  WDFKEY          Key;
  ULONG           Profile = CP_BALANCED;
  ULONG           i;

  if (!NT_SUCCESS (WdfRegistryOpenKey (NULL, &Path, KEY_QUERY_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &Key))) {
    return Profile;
  }

  if (NT_SUCCESS (WdfRegistryQueryUnicodeString (Key, &Name, NULL, &Text))) {
    for (i = 0; i < ARRAYSIZE (Names); i++) {
      if (Names[i] != NULL) {
        RtlInitUnicodeString (&One, Names[i]);
        if (RtlEqualUnicodeString (&One, &Text, TRUE)) {
          Profile = i;
        }
      }
    }
  }

  WdfRegistryClose (Key);
  return Profile;
}

static VOID
RkGoals (
  _In_ PRK_DEVICE  Dev
  )
{
  Dev->Goal[RKCLOCK_GPU] = CpGpuGoal (Dev->Profile, Dev->Want[RKCLOCK_GPU], Dev->High, Dev->Held ? CP_PLL_MAX : Dev->Max[RKCLOCK_GPU]);
  Dev->Goal[RKCLOCK_NPU] = (Dev->Want[RKCLOCK_NPU] != 0) ? Dev->Want[RKCLOCK_NPU] : Dev->Load.Busy ? CP_NPU_BUSY : CP_NPU_IDLE;
}

// The speeds that need no proof, when a trial cannot be written down.
static VOID
RkSafeGoals (
  _In_ PRK_DEVICE  Dev
  )
{
  ULONG  Unit;

  for (Unit = 0; Unit < RKCLOCK_UNITS; Unit++) {
    Dev->Goal[Unit] = min (Dev->Goal[Unit], CP_PLL_MAX);
  }
}

// Works out the speeds after a change of a setting or of the power mode. A
// fast one that was not in use before is on trial, and that is on the disk
// before it is used; if it cannot be, the speed stays below.
static NTSTATUS
RkAim (
  _In_ PRK_DEVICE  Dev,
  _In_ BOOLEAN     Setting
  )
{
  ULONG     Old[RKCLOCK_UNITS];
  ULONG     Unit;
  BOOLEAN   Fast    = FALSE;
  BOOLEAN   New     = FALSE;
  ULONG     Profile = RkProfile ();
  BOOLEAN   Save    = Setting;
  NTSTATUS  Status  = STATUS_SUCCESS;

  if (Setting || (Profile != Dev->Profile)) {
    Dev->Profile = Profile;
    Dev->Hold    = 0;
    Dev->Held    = FALSE;
    Save         = TRUE;
  }

  RtlCopyMemory (Old, Dev->Goal, sizeof (Old));
  RkGoals (Dev);
  for (Unit = 0; Unit < RKCLOCK_UNITS; Unit++) {
    if (Dev->Goal[Unit] > CP_PLL_MAX) {
      Fast = TRUE;
      New  = New || (Dev->Goal[Unit] != Old[Unit]);
    }
  }

  if (!Fast) {
    Save       = Save || (Dev->Trial != 0);
    Dev->Trial = 0;
  } else if (New) {
    Save       = TRUE;
    Dev->Trial = PROVEN_TICKS;
  }

  if (Save) {
    Status = RkSave (Dev);
    if (!NT_SUCCESS (Status) && (Dev->Trial != 0)) {
      RkSafeGoals (Dev);
      Dev->Trial = 0;
    }
  }

  return Status;
}

static VOID
RkLoad (
  _In_ PRK_DEVICE  Dev
  )
{
  WDFKEY  Key;
  ULONG   Trial;
  ULONG   Before;
  ULONG   Npu = Dev->CanLook ? 0 : RKCLOCK_NPU_DEFAULT;

  Dev->Want[RKCLOCK_NPU] = Npu;
  Dev->Profile           = CP_BALANCED;
  Dev->Held              = TRUE;              // no trial can be written down
  RkGoals (Dev);
  if (!NT_SUCCESS (RkOpenKey (KEY_QUERY_VALUE, &Key))) {
    return;
  }

  Dev->High              = RkRead (Key, L"High", 0) & (RKCLOCK_HIGH_GPU | RKCLOCK_HIGH_NPU);
  Dev->Want[RKCLOCK_GPU] = RkRead (Key, L"GpuMHz", 0);
  Dev->Want[RKCLOCK_NPU] = RkRead (Key, L"NpuMHz", Npu);
  Trial                  = RkRead (Key, L"Trial", 0);
  Dev->Profile           = min (RkRead (Key, L"Profile", CP_BALANCED), CP_PERFORMANCE);
  Dev->Hold              = min (RkRead (Key, L"Hold", 0), HOLD_TRIES);
  Before                 = RkRead (Key, L"GpuGoal", CP_PLL_MAX);
  WdfRegistryClose (Key);

  if (!CpAllowed (TRUE, Dev->Want[RKCLOCK_GPU], Dev->High)) {
    Dev->Want[RKCLOCK_GPU] = 0;
  }

  if (!CpAllowed (FALSE, Dev->Want[RKCLOCK_NPU], Dev->High) || ((Dev->Want[RKCLOCK_NPU] == 0) && !Dev->CanLook)) {
    Dev->Want[RKCLOCK_NPU] = Npu;
  }

  Dev->Want[RKCLOCK_NPU] = min (Dev->Want[RKCLOCK_NPU], Dev->Max[RKCLOCK_NPU]);
  if (Trial != 0) {
    Dev->Want[RKCLOCK_GPU] = 0;
    Dev->Want[RKCLOCK_NPU] = Npu;
    Dev->FellBack          = 1;
    Dev->Hold              = min (Dev->Hold + 1, HOLD_TRIES);
  }

  Dev->Held = (Trial != 0) || (Dev->Hold == HOLD_TRIES);
  RkGoals (Dev);                              // as before the start: nothing new to prove
  if (Trial != 0) {
    RkSave (Dev);
  }

  // Except where the profile's own speed is a faster one than then: new
  // firmware, a new driver, or the second try.
  if ((Dev->Goal[RKCLOCK_GPU] > CP_PLL_MAX) && (Dev->Goal[RKCLOCK_GPU] > Before)) {
    Dev->Trial = PROVEN_TICKS;
    if (!NT_SUCCESS (RkSave (Dev))) {
      Dev->Trial = 0;
      Dev->Held  = TRUE;
      RkGoals (Dev);
    }
  }
}

// ---------------------------------------------------------------------------
// Hardware

static BOOLEAN
RkFirmware (
  _In_ ULONG64           Function,
  _In_ ULONG             Unit,
  _In_ ULONG             Mhz,
  _Out_writes_ (3) ULONG *Out       // last set, now, microvolts
  )
{
  ULONG64  Args[4];

  Args[0] = Function;
  Args[1] = Unit;
  Args[2] = Mhz;
  Args[3] = 0;
  RkSmc (Args);
  Out[0] = (ULONG)Args[1];
  Out[1] = (ULONG)Args[2];
  Out[2] = (ULONG)Args[3];
  return (ULONG)Args[0] == 0;
}

static BOOLEAN
RkTemperature (
  _In_ PRK_DEVICE  Dev,
  _In_ ULONG       Zone,
  _Out_ INT        *MilliC
  )
{
  *MilliC = RKCLOCK_NO_TEMP;
  if ((Dev->Tsadc == NULL) || (Dev->Cru == NULL) ||
      ((READ_REGISTER_ULONG ((volatile ULONG *)(Dev->Cru + CRU_GATE12)) & 3) != 0) ||
      ((READ_REGISTER_ULONG ((volatile ULONG *)(Dev->Cru + CRU_RST12)) & 3) != 0) ||
      ((READ_REGISTER_ULONG ((volatile ULONG *)(Dev->Tsadc + TSADC_AUTO)) & 1) == 0))
  {
    return FALSE;
  }

  return CpTsadc (READ_REGISTER_ULONG ((volatile ULONG *)(Dev->Tsadc + TSADC_DATA (Zone))), MilliC) != 0;
}

static ULONG64
RkNow (
  VOID
  )
{
  return KeQueryInterruptTime () / 10000;
}

// Runs a method of this device that returns a number, with one argument or none.
static NTSTATUS
RkEvaluate (
  _In_ PRK_DEVICE  Dev,
  _In_ ULONG       Method,
  _In_opt_ ULONG   *Argument,
  _Out_ ULONG      *Result
  )
{
  ACPI_EVAL_INPUT_BUFFER_SIMPLE_INTEGER  In;
  ACPI_EVAL_OUTPUT_BUFFER   Out;
  WDF_MEMORY_DESCRIPTOR     InMemory;
  WDF_MEMORY_DESCRIPTOR     OutMemory;
  WDF_REQUEST_SEND_OPTIONS  Options;
  ULONG_PTR                 Bytes = 0;
  NTSTATUS                  Status;

  *Result = MAXULONG;
  RtlZeroMemory (&In, sizeof (In));
  RtlZeroMemory (&Out, sizeof (Out));
  In.Signature         = (Argument != NULL) ? ACPI_EVAL_INPUT_BUFFER_SIMPLE_INTEGER_SIGNATURE : ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
  In.MethodNameAsUlong = Method;
  In.IntegerArgument   = (Argument != NULL) ? *Argument : 0;
  WDF_MEMORY_DESCRIPTOR_INIT_BUFFER (&InMemory, &In, (Argument != NULL) ? sizeof (In) : sizeof (ACPI_EVAL_INPUT_BUFFER));
  WDF_MEMORY_DESCRIPTOR_INIT_BUFFER (&OutMemory, &Out, sizeof (Out));
  WDF_REQUEST_SEND_OPTIONS_INIT (&Options, WDF_REQUEST_SEND_OPTION_IGNORE_TARGET_STATE);
  Status = WdfIoTargetSendIoctlSynchronously (WdfDeviceGetIoTarget (Dev->Device), NULL, IOCTL_ACPI_EVAL_METHOD, &InMemory, &OutMemory, &Options, &Bytes);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  if ((Bytes < sizeof (Out)) || (Out.Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE) || (Out.Count != 1) ||
      (Out.Argument[0].Type != ACPI_METHOD_ARGUMENT_INTEGER) || (Out.Argument[0].DataLength < sizeof (ULONG))) {
    return STATUS_ACPI_INVALID_DATA;
  }

  *Result = Out.Argument[0].Argument;         // of a 64-bit number the low half, which is enough for all ones
  return STATUS_SUCCESS;
}

static NTSTATUS
RkNpuWork (
  _In_ PRK_DEVICE  Dev,
  _Out_ ULONG      *Work
  )
{
  return RkEvaluate (Dev, NPU_LOAD, NULL, Work);
}

static NTSTATUS
RkFan (
  _In_ PRK_DEVICE    Dev,
  _Out_ RKCLOCK_FAN  *Fan
  )
{
  ULONG  Got;

  RtlZeroMemory (Fan, sizeof (*Fan));
  if (!NT_SUCCESS (RkEvaluate (Dev, FAN_GET, NULL, &Got)) || ((Got & 0xFF) >= RKCLOCK_FAN_MODES)) {
    return STATUS_NOT_SUPPORTED;              // older firmware has no such method, a board without a fan says all ones
  }

  Fan->Mode    = Got & 0xFF;
  Fan->Percent = (Got >> 8) & 0xFF;
  return STATUS_SUCCESS;
}

static NTSTATUS
RkSetFan (
  _In_ PRK_DEVICE  Dev,
  _In_ ULONG       Mode
  )
{
  RKCLOCK_FAN  Fan;
  ULONG        Got;
  NTSTATUS     Status;

  if (Mode >= RKCLOCK_FAN_MODES) {
    return STATUS_INVALID_PARAMETER;
  }

  Status = RkFan (Dev, &Fan);
  if (!NT_SUCCESS (Status) || (Fan.Mode == Mode)) {
    return Status;
  }

  Status = RkEvaluate (Dev, FAN_SET, &Mode, &Got);
  return (NT_SUCCESS (Status) && (Got != 0)) ? STATUS_UNSUCCESSFUL : Status;
}

static NTSTATUS
RkKeepFan (
  _In_ PRK_DEVICE  Dev,
  _In_ ULONG       Mode
  )
{
  WDFKEY    Key;
  NTSTATUS  Status = RkSetFan (Dev, Mode);

  if (NT_SUCCESS (Status)) {
    Status = RkOpenKey (KEY_SET_VALUE, &Key);
    if (NT_SUCCESS (Status)) {
      Status = RkWrite (Key, L"FanMode", Mode);
      WdfRegistryClose (Key);
    }
  }

  return Status;
}

// The mode chosen in Windows, once per start; without one the firmware's stays.
static VOID
RkRestoreFan (
  _In_ PRK_DEVICE  Dev
  )
{
  WDFKEY  Key;
  ULONG   Mode;

  if (NT_SUCCESS (RkOpenKey (KEY_QUERY_VALUE, &Key))) {
    Mode = RkRead (Key, L"FanMode", RKCLOCK_FAN_MODES);
    WdfRegistryClose (Key);
    if (Mode < RKCLOCK_FAN_MODES) {
      RkSetFan (Dev, Mode);
    }
  }
}

static VOID
RkLook (
  _In_ PRK_DEVICE  Dev
  )
{
  ULONG    Work;
  ULONG64  Now;

  if ((Dev->Want[RKCLOCK_NPU] == 0) && (Dev->Set[RKCLOCK_NPU] != 0)) {   // not set: without power
    RkNpuWork (Dev, &Work);
    Now = RkNow ();
    CpLoadStep (&Dev->Load, Work, (ULONG)min (Now - Dev->Looked, TICK_MS));
    Dev->Looked = Now;
  }
}

// One unit, once a second and after every change of a setting.
static VOID
RkApply (
  _In_ PRK_DEVICE  Dev,
  _In_ ULONG       Unit,
  _In_ BOOLEAN     Tick
  )
{
  ULONG    Out[3];
  ULONG    Target;
  INT      MilliC;
  BOOLEAN  Valid;

  if (!RkFirmware (SIP_PERF_GET, Unit, 0, Out)) {
    return;                                   // not offered
  }

  if (Tick) {
    Valid  = RkTemperature (Dev, (Unit == RKCLOCK_GPU) ? ZONE_GPU : ZONE_NPU, &MilliC);
    Target = CpHeatStep (&Dev->Heat[Unit], Dev->Goal[Unit], Valid, MilliC);
  } else {
    Target = min (Dev->Goal[Unit], Dev->Heat[Unit].Cap);
  }

  if ((Target != Dev->Set[Unit]) || CpMoved (Target, Out[1])) {
    if (RkFirmware (SIP_PERF_SET, Unit, Target, Out)) {
      Dev->Set[Unit] = Target;
    } else if (Target <= CP_PLL_MAX) {
      return;                                 // without power now: again in a second
    }

    if (Target > CP_PLL_MAX) {
      LARGE_INTEGER  Wait;

      Wait.QuadPart = -10 * 1000;             // 1 ms, for a measurement
      KeDelayExecutionThread (KernelMode, FALSE, &Wait);
      Valid = RkFirmware (SIP_PERF_GET, Unit, 0, Out);
      if (Valid && (Unit == RKCLOCK_NPU) && (Out[1] == 0)) {
        Dev->Set[Unit] = 0;                   // without power, which says nothing about the speed
        return;
      }

      if ((Dev->Set[Unit] != Target) || !Valid || !CpAsAsked (Target, Out[1])) {
        Dev->Max[Unit]  = CpRates[CpIndex (Target) - 1];
        Dev->Want[Unit] = min (Dev->Want[Unit], Dev->Max[Unit]);
        Dev->Goal[Unit] = min (Dev->Goal[Unit], Dev->Max[Unit]);
        Target          = CP_PLL_MAX;
        if (RkFirmware (SIP_PERF_SET, Unit, Target, Out)) {
          Dev->Set[Unit] = Target;
        }
      }
    }
  }
}

static VOID
RkApplyAll (
  _In_ PRK_DEVICE  Dev,
  _In_ BOOLEAN     Tick
  )
{
  ULONG  Unit;

  for (Unit = 0; Unit < RKCLOCK_UNITS; Unit++) {
    RkApply (Dev, Unit, Tick);
  }

  if (Dev->Running) {
    WdfTimerStart (
      Dev->Timer,
      ((Dev->Want[RKCLOCK_NPU] == 0) && (Dev->Set[RKCLOCK_NPU] != 0)) ? WDF_REL_TIMEOUT_IN_MS (LOAD_MS) : WDF_REL_TIMEOUT_IN_SEC (1)
      );
  }
}

VOID
RkEvtTimer (
  _In_ WDFTIMER  Timer
  )
{
  PRK_DEVICE  Dev = RkGetDevice (WdfTimerGetParentObject (Timer));

  WdfWaitLockAcquire (Dev->Lock, NULL);
  if (Dev->Running) {
    ULONG64  Now  = RkNow ();
    BOOLEAN  Tick = (Now - Dev->Ticked) >= TICK_MS - 50;   // the timer is not that exact

    RkLook (Dev);
    if (Tick) {
      Dev->Ticked = Now;
      if (Dev->Trial == 1) {
        RkEndTrial (Dev);
      } else if (Dev->Trial != 0) {
        Dev->Trial--;
      }

      RkAim (Dev, FALSE);
    } else {
      RkGoals (Dev);
    }

    RkApplyAll (Dev, Tick);
  }

  WdfWaitLockRelease (Dev->Lock);
}

// ---------------------------------------------------------------------------
// Requests

static VOID
RkStatus (
  _In_ PRK_DEVICE       Dev,
  _Out_ RKCLOCK_STATUS  *S
  )
{
  ULONG  Unit;
  ULONG  Zone;
  ULONG  Out[3];

  RtlZeroMemory (S, sizeof (*S));
  S->Size     = sizeof (*S);
  S->High     = Dev->High;
  S->FellBack = Dev->FellBack;
  for (Unit = 0; Unit < RKCLOCK_UNITS; Unit++) {
    S->Unit[Unit].Want = Dev->Want[Unit];
    S->Unit[Unit].Cap  = Dev->Heat[Unit].Cap;
    S->Unit[Unit].Set  = Dev->Set[Unit];
    if (RkFirmware (SIP_PERF_GET, Unit, 0, Out)) {
      S->Unit[Unit].Offered    = Dev->Max[Unit];
      S->Unit[Unit].Now        = Out[1];
      S->Unit[Unit].Microvolts = Out[2];
    }
  }

  for (Zone = 0; Zone < RKCLOCK_ZONES; Zone++) {
    RkTemperature (Dev, Zone, &S->MilliC[Zone]);
  }
}

static VOID
RkCpuNow (
  _In_ PRK_DEVICE    Dev,
  _Out_ RKCLOCK_CPU  *Cpu
  )
{
  ULONG  i;
  ULONG  Count;

  for (i = 0; i < RKCLOCK_CLUSTERS; i++) {
    PUCHAR  Clock = Dev->CpuClock[i];

    Cpu->Mhz[i] = 0;
    if ((Clock == NULL) || (Dev->CpuGrf[i] == NULL)) {
      continue;
    }

    Count = READ_REGISTER_ULONG ((volatile ULONG *)(Dev->CpuGrf[i] + RkCpu[i].Count));
    if (i == CPU_LITTLE) {
      Cpu->Mhz[i] = CpLittleMhz (READ_REGISTER_ULONG ((volatile ULONG *)(Clock + CPU_SEL (5))), READ_REGISTER_ULONG ((volatile ULONG *)(Clock + CPU_SEL (6))), Count);
    } else {
      Cpu->Mhz[i] = CpBigMhz (READ_REGISTER_ULONG ((volatile ULONG *)(Clock + CPU_SEL (0))), Count);
    }
  }
}

static NTSTATUS
RkSettings (
  _In_ PRK_DEVICE              Dev,
  _In_ const RKCLOCK_SETTINGS  *New
  )
{
  ULONG     OldWant[RKCLOCK_UNITS];
  ULONG     OldHigh = Dev->High;
  ULONG     Unit;
  NTSTATUS  Status;

  if ((New->Size != sizeof (*New)) || ((New->High & ~(RKCLOCK_HIGH_GPU | RKCLOCK_HIGH_NPU)) != 0) ||
      !CpAllowed (TRUE, New->Want[RKCLOCK_GPU], New->High) ||
      !CpAllowed (FALSE, New->Want[RKCLOCK_NPU], New->High) ||
      (New->Want[RKCLOCK_GPU] > Dev->Max[RKCLOCK_GPU]) || (New->Want[RKCLOCK_NPU] > Dev->Max[RKCLOCK_NPU]) ||
      ((New->Want[RKCLOCK_NPU] == 0) && !Dev->CanLook))
  {
    return STATUS_INVALID_PARAMETER;
  }

  for (Unit = 0; Unit < RKCLOCK_UNITS; Unit++) {
    OldWant[Unit]   = Dev->Want[Unit];
    Dev->Want[Unit] = New->Want[Unit];
  }

  if ((New->Want[RKCLOCK_NPU] == 0) && (OldWant[RKCLOCK_NPU] != 0)) {
    CpLoadReset (&Dev->Load);
    Dev->Looked = RkNow ();
  }

  Dev->High = New->High;
  Status    = RkAim (Dev, TRUE);
  if (!NT_SUCCESS (Status)) {
    // Not kept, so not used either.
    RtlCopyMemory (Dev->Want, OldWant, sizeof (OldWant));
    Dev->High = OldHigh;
    RkGoals (Dev);
    RkSafeGoals (Dev);
    RkApplyAll (Dev, FALSE);
    return Status;
  }

  Dev->FellBack = 0;
  RkApplyAll (Dev, FALSE);
  return STATUS_SUCCESS;
}

VOID
RkEvtIoDeviceControl (
  _In_ WDFQUEUE    Queue,
  _In_ WDFREQUEST  Request,
  _In_ size_t      OutputLength,
  _In_ size_t      InputLength,
  _In_ ULONG       Code
  )
{
  PRK_DEVICE        Dev   = RkGetDevice (WdfIoQueueGetDevice (Queue));
  size_t            Bytes = 0;
  RKCLOCK_STATUS    *Out;
  RKCLOCK_SETTINGS  *In;
  RKCLOCK_HEAT      *Heat;
  RKCLOCK_CPU       *Cpu;
  ULONG             *Trip;
  RKCLOCK_FAN       *Fan;
  ULONG             *Mode;
  WDFKEY            Key;
  ULONG             *Busy;
  ULONG             Got[3];
  NTSTATUS          Status;

  UNREFERENCED_PARAMETER (OutputLength);
  UNREFERENCED_PARAMETER (InputLength);

  WdfWaitLockAcquire (Dev->Lock, NULL);
  if (Code == IOCTL_RKCLOCK_STATUS) {
    Status = WdfRequestRetrieveOutputBuffer (Request, sizeof (*Out), (PVOID *)&Out, NULL);
    if (NT_SUCCESS (Status)) {
      RkStatus (Dev, Out);
      Bytes = sizeof (*Out);
    }
  } else if (Code == IOCTL_RKCLOCK_SET) {
    Status = WdfRequestRetrieveInputBuffer (Request, sizeof (*In), (PVOID *)&In, NULL);
    if (NT_SUCCESS (Status)) {
      Status = RkSettings (Dev, In);
    }
  } else if (Code == IOCTL_RKCLOCK_HEAT) {
    Status = WdfRequestRetrieveOutputBuffer (Request, sizeof (*Heat), (PVOID *)&Heat, NULL);
    if (NT_SUCCESS (Status)) {
      if (RkFirmware (SIP_PERF_GET, CPU_HEAT, 0, Got)) {
        Heat->Little = Got[0];
        Heat->Big    = Got[1];
        Heat->TripC  = Got[2];
        Bytes        = sizeof (*Heat);
      } else {
        Status = STATUS_NOT_SUPPORTED;
      }
    }
  } else if (Code == IOCTL_RKCLOCK_CPU) {
    Status = WdfRequestRetrieveOutputBuffer (Request, sizeof (*Cpu), (PVOID *)&Cpu, NULL);
    if (NT_SUCCESS (Status)) {
      RkCpuNow (Dev, Cpu);
      Bytes = sizeof (*Cpu);
    }
  } else if (Code == IOCTL_RKCLOCK_LOAD) {
    Status = WdfRequestRetrieveOutputBuffer (Request, sizeof (*Busy), (PVOID *)&Busy, NULL);
    if (NT_SUCCESS (Status)) {
      if (Dev->CanLook) {
        *Busy = (Dev->Want[RKCLOCK_NPU] != 0) ? MAXULONG : Dev->Load.Busy;
        Bytes = sizeof (*Busy);
      } else {
        Status = STATUS_NOT_SUPPORTED;
      }
    }
  } else if (Code == IOCTL_RKCLOCK_FAN) {
    Status = WdfRequestRetrieveOutputBuffer (Request, sizeof (*Fan), (PVOID *)&Fan, NULL);
    if (NT_SUCCESS (Status)) {
      Status = RkFan (Dev, Fan);
      Bytes  = NT_SUCCESS (Status) ? sizeof (*Fan) : 0;
    }
  } else if (Code == IOCTL_RKCLOCK_FAN_SET) {
    Status = WdfRequestRetrieveInputBuffer (Request, sizeof (*Mode), (PVOID *)&Mode, NULL);
    if (NT_SUCCESS (Status)) {
      Status = RkKeepFan (Dev, *Mode);
    }
  } else if (Code == IOCTL_RKCLOCK_TRIP) {
    // A test's request, and one that slows the processor until Windows
    // starts again: refused unless an administrator has set TestTrip.
    Status = STATUS_ACCESS_DENIED;
    if (NT_SUCCESS (RkOpenKey (KEY_QUERY_VALUE, &Key))) {
      if (RkRead (Key, L"TestTrip", 0) == 1) {
        Status = STATUS_SUCCESS;
      }

      WdfRegistryClose (Key);
    }

    if (NT_SUCCESS (Status)) {
      Status = WdfRequestRetrieveInputBuffer (Request, sizeof (*Trip), (PVOID *)&Trip, NULL);
    }

    if (NT_SUCCESS (Status) && !RkFirmware (SIP_PERF_SET, CPU_HEAT, *Trip, Got)) {
      Status = STATUS_INVALID_PARAMETER;
    }
  } else {
    Status = STATUS_INVALID_DEVICE_REQUEST;
  }

  WdfWaitLockRelease (Dev->Lock);
  WdfRequestCompleteWithInformation (Request, Status, Bytes);
}

// ---------------------------------------------------------------------------
// Start and stop

static PUCHAR
RkMap (
  _In_ ULONG64  Base,
  _In_ SIZE_T   Size
  )
{
  PHYSICAL_ADDRESS  Address;

  Address.QuadPart = (LONGLONG)Base;
  return MmMapIoSpaceEx (Address, Size, PAGE_READONLY | PAGE_NOCACHE);
}

NTSTATUS
RkEvtPrepareHardware (
  _In_ WDFDEVICE     Device,
  _In_ WDFCMRESLIST  Raw,
  _In_ WDFCMRESLIST  Translated
  )
{
  PRK_DEVICE  Dev = RkGetDevice (Device);
  ULONG       Out[3];
  ULONG       i;

  UNREFERENCED_PARAMETER (Raw);
  UNREFERENCED_PARAMETER (Translated);

  // Without the sensor the policy keeps to CP_BLIND_MHZ.
  Dev->Tsadc = RkMap (TSADC_BASE, TSADC_SIZE);
  Dev->Cru   = RkMap (CRU_BASE, CRU_SIZE);
  for (i = 0; i < RKCLOCK_CLUSTERS; i++) {
    Dev->CpuClock[i] = RkMap (RkCpu[i].Clock, CPU_SIZE);
    Dev->CpuGrf[i]   = RkMap (RkCpu[i].Grf, CPU_SIZE);
  }

  Dev->Max[RKCLOCK_GPU] = CpGpuMax (RkFirmware (SIP_PERF_GET, RKCLOCK_GPU | PERF_FASTEST, 0, Out) ? Out[0] : 0);
  Dev->Max[RKCLOCK_NPU] = CpNpuMax (RkFirmware (SIP_PERF_GET, RKCLOCK_NPU, 0, Out) ? Out[2] : 0);
  Dev->CanLook = NT_SUCCESS (RkNpuWork (Dev, &Out[0]));
  CpLoadReset (&Dev->Load);
  RkLoad (Dev);
  RkRestoreFan (Dev);
  return STATUS_SUCCESS;
}

NTSTATUS
RkEvtReleaseHardware (
  _In_ WDFDEVICE     Device,
  _In_ WDFCMRESLIST  Translated
  )
{
  PRK_DEVICE  Dev = RkGetDevice (Device);
  ULONG       i;

  UNREFERENCED_PARAMETER (Translated);

  if (Dev->Tsadc != NULL) {
    MmUnmapIoSpace (Dev->Tsadc, TSADC_SIZE);
    Dev->Tsadc = NULL;
  }

  if (Dev->Cru != NULL) {
    MmUnmapIoSpace (Dev->Cru, CRU_SIZE);
    Dev->Cru = NULL;
  }

  for (i = 0; i < RKCLOCK_CLUSTERS; i++) {
    if (Dev->CpuClock[i] != NULL) {
      MmUnmapIoSpace (Dev->CpuClock[i], CPU_SIZE);
      Dev->CpuClock[i] = NULL;
    }

    if (Dev->CpuGrf[i] != NULL) {
      MmUnmapIoSpace (Dev->CpuGrf[i], CPU_SIZE);
      Dev->CpuGrf[i] = NULL;
    }
  }

  return STATUS_SUCCESS;
}

// At passive level, once when registered and at every change. The mode may be
// written only after this: it is read a second later.
static NTSTATUS
RkSign (
  _In_ LPCGUID                      Setting,
  _In_reads_bytes_ (Length) PVOID   Value,
  _In_ ULONG                        Length,
  _Inout_opt_ PVOID                 Context
  )
{
  UNREFERENCED_PARAMETER (Setting);
  UNREFERENCED_PARAMETER (Value);
  UNREFERENCED_PARAMETER (Length);

  WdfTimerStart (((PRK_DEVICE)Context)->Timer, WDF_REL_TIMEOUT_IN_SEC (1));
  return STATUS_SUCCESS;
}

static VOID
RkSigns (
  _In_ PRK_DEVICE  Dev,
  _In_ BOOLEAN     On
  )
{
  static const GUID *const  Which[RK_SIGNS] = { &RK_PROC_MIN, &RK_PROC_MAX, &RK_PLAN_KIND };
  ULONG                     i;

  for (i = 0; i < RK_SIGNS; i++) {
    if (On) {
      if (!NT_SUCCESS (PoRegisterPowerSettingCallback (WdfDeviceWdmGetDeviceObject (Dev->Device), Which[i], RkSign, Dev, &Dev->Sign[i]))) {
        Dev->Sign[i] = NULL;
      }
    } else if (Dev->Sign[i] != NULL) {
      PoUnregisterPowerSettingCallback (Dev->Sign[i]);
      Dev->Sign[i] = NULL;
    }
  }
}

NTSTATUS
RkEvtD0Entry (
  _In_ WDFDEVICE               Device,
  _In_ WDF_POWER_DEVICE_STATE  Previous
  )
{
  PRK_DEVICE  Dev = RkGetDevice (Device);

  UNREFERENCED_PARAMETER (Previous);

  WdfWaitLockAcquire (Dev->Lock, NULL);
  Dev->Running = TRUE;
  CpHeatReset (&Dev->Heat[RKCLOCK_GPU]);
  CpHeatReset (&Dev->Heat[RKCLOCK_NPU]);
  CpLoadReset (&Dev->Load);
  Dev->Ticked = Dev->Looked = RkNow ();
  RkGoals (Dev);
  RkApplyAll (Dev, FALSE);
  WdfWaitLockRelease (Dev->Lock);
  RkSigns (Dev, TRUE);
  return STATUS_SUCCESS;
}

NTSTATUS
RkEvtD0Exit (
  _In_ WDFDEVICE               Device,
  _In_ WDF_POWER_DEVICE_STATE  Target
  )
{
  PRK_DEVICE  Dev = RkGetDevice (Device);
  ULONG       Out[3];
  ULONG       Unit;

  UNREFERENCED_PARAMETER (Target);

  RkSigns (Dev, FALSE);                       // without the lock: it waits for a call in progress
  WdfWaitLockAcquire (Dev->Lock, NULL);
  Dev->Running = FALSE;
  RkEndTrial (Dev);                           // an orderly stop is no crash
  for (Unit = 0; Unit < RKCLOCK_UNITS; Unit++) {
    if ((Dev->Set[Unit] != 0) && RkFirmware (SIP_PERF_SET, Unit, AUTO_MHZ, Out)) {
      Dev->Set[Unit] = 0;
    }
  }

  WdfWaitLockRelease (Dev->Lock);
  WdfTimerStop (Dev->Timer, TRUE);
  return STATUS_SUCCESS;
}

// Windows is shutting down in order, while the registry still takes writes;
// D0 exit comes too late for that.
NTSTATUS
RkEvtShutdown (
  _In_ WDFDEVICE  Device,
  _Inout_ PIRP    Irp
  )
{
  PRK_DEVICE  Dev = RkGetDevice (Device);

  WdfWaitLockAcquire (Dev->Lock, NULL);
  RkEndTrial (Dev);
  WdfWaitLockRelease (Dev->Lock);

  Irp->IoStatus.Status      = STATUS_SUCCESS;
  Irp->IoStatus.Information = 0;
  IoCompleteRequest (Irp, IO_NO_INCREMENT);
  return STATUS_SUCCESS;
}

VOID
RkEvtDeviceCleanup (
  _In_ WDFOBJECT  Object
  )
{
  IoUnregisterShutdownNotification (WdfDeviceWdmGetDeviceObject ((WDFDEVICE)Object));
}

NTSTATUS
RkEvtDeviceAdd (
  _In_ WDFDRIVER           Driver,
  _Inout_ PWDFDEVICE_INIT  Init
  )
{
  WDF_PNPPOWER_EVENT_CALLBACKS  Pnp;
  WDF_OBJECT_ATTRIBUTES         Attributes;
  WDF_IO_QUEUE_CONFIG           Queue;
  WDF_TIMER_CONFIG              Timer;
  WDFDEVICE                     Device;
  PRK_DEVICE                    Dev;
  NTSTATUS                      Status;

  UNREFERENCED_PARAMETER (Driver);

  WDF_PNPPOWER_EVENT_CALLBACKS_INIT (&Pnp);
  Pnp.EvtDevicePrepareHardware = RkEvtPrepareHardware;
  Pnp.EvtDeviceReleaseHardware = RkEvtReleaseHardware;
  Pnp.EvtDeviceD0Entry         = RkEvtD0Entry;
  Pnp.EvtDeviceD0Exit          = RkEvtD0Exit;
  WdfDeviceInitSetPnpPowerEventCallbacks (Init, &Pnp);
  WdfDeviceInitSetDeviceType (Init, FILE_DEVICE_UNKNOWN);
  WdfDeviceInitSetCharacteristics (Init, FILE_DEVICE_SECURE_OPEN, TRUE);

  Status = WdfDeviceInitAssignWdmIrpPreprocessCallback (Init, RkEvtShutdown, IRP_MJ_SHUTDOWN, NULL, 0);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE (&Attributes, RK_DEVICE);
  Attributes.EvtCleanupCallback = RkEvtDeviceCleanup;
  Attributes.ExecutionLevel = WdfExecutionLevelPassive;
  Status = WdfDeviceCreate (&Init, &Attributes, &Device);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  Dev         = RkGetDevice (Device);
  Dev->Device = Device;

  WDF_OBJECT_ATTRIBUTES_INIT (&Attributes);
  Attributes.ParentObject = Device;
  Status = WdfWaitLockCreate (&Attributes, &Dev->Lock);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  // One shot: a passive-level timer cannot be periodic.
  WDF_TIMER_CONFIG_INIT (&Timer, RkEvtTimer);
  Timer.AutomaticSerialization = FALSE;
  Timer.TolerableDelay         = 200;
  WDF_OBJECT_ATTRIBUTES_INIT (&Attributes);
  Attributes.ParentObject   = Device;
  Attributes.ExecutionLevel = WdfExecutionLevelPassive;
  Status = WdfTimerCreate (&Timer, &Attributes, &Dev->Timer);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE (&Queue, WdfIoQueueDispatchSequential);
  Queue.EvtIoDeviceControl = RkEvtIoDeviceControl;
  Status = WdfIoQueueCreate (Device, &Queue, WDF_NO_OBJECT_ATTRIBUTES, NULL);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  Status = IoRegisterShutdownNotification (WdfDeviceWdmGetDeviceObject (Device));
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  return WdfDeviceCreateDeviceInterface (Device, &GUID_DEVINTERFACE_RKCLOCK, NULL);
}

NTSTATUS
DriverEntry (
  _In_ PDRIVER_OBJECT   Driver,
  _In_ PUNICODE_STRING  Registry
  )
{
  WDF_DRIVER_CONFIG  Config;

  WDF_DRIVER_CONFIG_INIT (&Config, RkEvtDeviceAdd);
  return WdfDriverCreate (Driver, Registry, WDF_NO_OBJECT_ATTRIBUTES, &Config, WDF_NO_HANDLE);
}
