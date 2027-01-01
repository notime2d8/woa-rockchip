// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// vitacpufreq: CPU frequency and voltage scaling for the RG Vita Pro
// (RK3576) on Windows 11 ARM64. Binds ACPI\RKCP0CF1 (CpuFreq.asl).
//
// Every period (40 ms) it reads each CPU's busy time, picks an operating
// point per cluster (policy.c), and applies it:
//   going up:   raise the rail (RK806 BUCK1/BUCK3 over I2C1), read the
//               selector back, wait out the ramp, then set the clock (SCMI);
//   going down: set the clock first, then lower the rail.
// A rail write that does not read back, or an SCMI call that fails, leaves
// the cluster where it was, with its rail at or above what that rate needs.
// Five faults in a row stop the governor at the 1200 MHz safe point. On
// D0 exit (shutdown, restart, disable) it returns both clusters to
// 1200 MHz with rails at or above that point's voltage, which is also the
// firmware's boot rate.
//
// Standby (1.0.0.3): the kernels fix each cluster at its opp-suspend rate
// before sleep and change nothing until wake. Modern standby leaves this
// device in D0, so while the console display is off ("StandbyPark", default
// 1) the governor holds both clusters at "ParkMhzLittle"/"ParkMhzBig"
// (1800/1800) and makes no clock or rail change; it only reads the
// temperature once a second and governs again if the SoC gets warm.
// The previous start's log is kept as VitaCpuFreq.prev.log.
#include <stdarg.h>
#include <ntddk.h>
#include <wdf.h>
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>
#include <spb.h>
#include <acpiioct.h>
#include <ntstrsafe.h>
#include <intrin.h>
#include "policy.h"
#include "locks.h"
#include <initguid.h>
#include "vitacpufreqctl.h"

#define CF_TAG 'FCtV'
#define CF_MAX_CPUS 16
#define CF_FAULT_LIMIT 5
#define CF_I2C_TIMEOUT_MS 50
#define CF_LOG_SECONDS 30
#define CF_TEMP_EVERY_MS 1000
#define CF_PARK_PERIOD_MS 1000
#define CF_GPU_RETRY_MS 1000
#define CF_GPU_NORMAL_MAX_MHZ 700   // the GPU top without GpuHighSpeeds (1.0.0.19)

#ifndef ARM64_SYSREG
#define ARM64_SYSREG(op0, op1, crn, crm, op2) \
    ((((op0) & 1) << 14) | (((op1) & 7) << 11) | (((crn) & 15) << 7) | (((crm) & 15) << 3) | ((op2) & 7))
#endif
#define CF_MIDR_EL1 ARM64_SYSREG(3, 0, 0, 0, 0)
#define CF_PART_A53 0xD03
#define CF_PART_A72 0xD08

ULONG64 VitaCfSmc(ULONG64 FunctionId, ULONG64 Arg1, ULONG64 Arg2, ULONG64 Arg3);

// Not in the public WDK headers; exported by ntoskrnl.
NTSYSAPI NTSTATUS NTAPI ZwQuerySystemInformation(ULONG SystemInformationClass, PVOID SystemInformation,
                                                ULONG SystemInformationLength, PULONG ReturnLength);
#define CF_SystemProcessorPerformanceInformation 8
typedef struct {
    LARGE_INTEGER IdleTime;
    LARGE_INTEGER KernelTime;   // includes idle
    LARGE_INTEGER UserTime;
    LARGE_INTEGER DpcTime;
    LARGE_INTEGER InterruptTime;
    ULONG InterruptCount;
} CF_PROC_PERF;

// GUID_CONSOLE_DISPLAY_STATE
static const GUID CfDisplayGuid = { 0x6fe69556, 0x704a, 0x47a0, { 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47 } };
static const GUID CfVarGuid = { 0x7d3c1a52, 0x6b0e, 0x4c71, { 0x9e, 0x2a, 0x5f, 0x81, 0x3d, 0x40, 0xc6, 0x19 } };

typedef struct {
    WDFDEVICE Device;
    WDFIOTARGET I2c;
    WDFTIMER Timer;
    WDFWAITLOCK Lock;
    volatile ULONG *Mailbox;
    SIZE_T MailboxLength;
    ULONG SmcFid;
    ULONG ClockId[CF_CLUSTERS];
    ULONG Token;

    cf_config Cfg;
    cf_state St;
    ULONG PeriodMs;
    BOOLEAN Disabled;
    BOOLEAN Running;
    BOOLEAN CpuStopped;                // too many CPU faults: the clusters stay at 1200 MHz, the GPU and its heat cap go on
    BOOLEAN TopAllowed;
    BOOLEAN HighSpeeds;                // the HighSpeeds parameter: points above 1800 MHz may be used
    ULONG Faults;                       // the worse cluster's faults in a row
    ULONG ClusterFaults[CF_CLUSTERS];   // faults in a row, each cluster
    ULONG TotalFaults;

    ULONG Cpus;
    UCHAR Cluster[CF_MAX_CPUS];     // CF_LITTLE / CF_BIG / 0xFF unknown
    CF_PROC_PERF Last[CF_MAX_CPUS];
    BOOLEAN HaveLast;

    ULONG RailUv[CF_CLUSTERS];
    ULONG TempDk;                 // hottest trusted zone
    ULONG Zone[CF_ZONES];         // every zone TEMP returned, tenths of a kelvin (1.0.0.13)
    ULONG ZoneCount;
    ULONG GpuSensor;              // the zone the GPU follows (GpuSensor, 0-5; 6 = the hottest)
    uint32_t BlindReads;          // reads in a row without a zone to trust (cf_blind); Cfg.blind is the result
    ULONG TicksSinceTemp;
    ULONG TicksSinceLog;
    ULONG Residency[CF_CLUSTERS][12];  // ticks per operating point since the last log
    ULONG Transitions[CF_CLUSTERS];
    ULONG LastLoad[CF_CLUSTERS];

    // The GPU (1.0.0.6): left alone unless GpuMaxMhz is set.
    ULONG GpuWantIdx;      // from GpuMaxMhz; CF_GPU_NONE = not set
    ULONG GpuIdx;          // what was last set; CF_GPU_NONE = nothing yet
    ULONG GpuCapIdx;       // the heat cap, at most GpuWantIdx
    ULONG GpuCapSecs;
    ULONG GpuFaults;       // failed changes in a row
    ULONG GpuWaitMs;       // until the next try after one
    // Scaling with load (1.0.0.8): busy time asked of the Mali driver.
    BOOLEAN GpuScale;
    BOOLEAN GpuPin;                    // 1.0.0.18: Best performance power mode: GPU held at its max
    ULONG GpuMinIdx;
    ULONG GpuFlatMhz;                  // 1.0.0.23: work that takes the GPU to its fastest lowest-voltage speed; 0 off
    PCALLBACK_OBJECT GpuBusyObject;   // \Callback\VitaGpuBusy
    BOOLEAN GpuBusyHave;
    ULONGLONG GpuBusyLast;            // 100 ns
    LONGLONG GpuBusyStamp;            // performance counter
    ULONG GpuTicksMs;
    cf_gpu_scale_state GpuScaleState;
    ULONG GpuResidency[8];            // ticks per point since the last log
    // For IOCTL_VITACPUFREQ_STATUS: means of the last second.
    ULONG StatLoadSum[CF_CLUSTERS], StatLoadCount, StatLoad[CF_CLUSTERS];
    ULONG StatBusySum, StatBusyCount, StatBusy;
    ULONG GpuBusySum, GpuBusyCount, GpuChanges;
    ULONG VoltageCpu, VoltageGpu;     // 1.0.0.26: the levels asked for (CF_UV_*)
    ULONG GpuUvLevel;                 // the GPU's level now; the CPU's is Cfg.uv_level
    ULONG GpuRailUv;
    ULONG GpuBootRailUv;
    ULONG GpuBootMhz;

    BOOLEAN CpuPin;                    // 1.0.0.20: the CPU clusters are held too (Parameters\CpuPin, default 1)
    BOOLEAN Eco;                       // 1.0.0.21: Best efficiency power mode (Parameters\Eco, IOCTL_VITACPUFREQ_SET_ECO)
    BOOLEAN ParkEnabled;
    BOOLEAN Parked;        // display off: clusters held at ParkIdx, no changes
    BOOLEAN ParkHot;       // parked but warm: governing until the display returns
    ULONG ParkIdx[CF_CLUSTERS];
    PVOID DisplayNotify;
} CF_CONTEXT, *PCF_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(CF_CONTEXT, CfGetContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD CfDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE CfPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE CfReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY CfD0Entry;
EVT_WDF_DEVICE_D0_EXIT CfD0Exit;
EVT_WDF_TIMER CfTick;
POWER_SETTING_CALLBACK CfDisplayState;

static UCHAR g_CpuCluster[CF_MAX_CPUS];

// ---- small helpers ---------------------------------------------------------

static VOID CfTrace(PCF_CONTEXT Ctx, PCWSTR Name, ULONG Value)
{
    WDFKEY key;
    UNICODE_STRING name;
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        RtlInitUnicodeString(&name, Name);
        WdfRegistryAssignULong(key, &name, Value);
        WdfRegistryClose(key);
    }
}

static VOID CfStage(PCF_CONTEXT Ctx, PCWSTR Stage, NTSTATUS Status)
{
    WDFKEY key;
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"CpuFreqStage");
    UNICODE_STRING value;
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE,
                                            WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        RtlInitUnicodeString(&value, Stage);
        WdfRegistryAssignUnicodeString(key, &name, &value);
        WdfRegistryClose(key);
    }
    CfTrace(Ctx, L"CpuFreqStatus", (ULONG)Status);
}

// The log starts afresh at every start: keep the last one, so a hang leaves its final lines behind.
static VOID CfKeepPreviousLog(VOID)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\SystemRoot\\VitaCpuFreq.log");
    static const WCHAR newName[] = L"VitaCpuFreq.prev.log";
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE file;
    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&file, DELETE | SYNCHRONIZE, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                                 FILE_SHARE_READ | FILE_SHARE_DELETE, FILE_OPEN,
                                 FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
        return;
    }
    // FILE_RENAME_INFORMATION (ntifs.h) with room for the name.
    struct {
        BOOLEAN ReplaceIfExists;
        HANDLE RootDirectory;
        ULONG FileNameLength;
        WCHAR FileName[RTL_NUMBER_OF(newName)];
    } info;
    RtlZeroMemory(&info, sizeof(info));
    info.ReplaceIfExists = TRUE;
    info.FileNameLength = sizeof(newName) - sizeof(WCHAR);
    RtlCopyMemory(info.FileName, newName, sizeof(newName));
    (void)ZwSetInformationFile(file, &iosb, &info, sizeof(info), FileRenameInformation);
    ZwClose(file);
}

static VOID CfLog(PCF_CONTEXT Ctx, BOOLEAN Truncate, PCSTR Format, ...)
{
    UNREFERENCED_PARAMETER(Ctx);
    CHAR line[512];
    va_list args;
    va_start(args, Format);
    NTSTATUS status = RtlStringCbVPrintfA(line, sizeof(line), Format, args);
    va_end(args);
    if (!NT_SUCCESS(status) && status != STATUS_BUFFER_OVERFLOW) {
        return;
    }
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\SystemRoot\\VitaCpuFreq.log");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE file;
    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    status = ZwCreateFile(&file, Truncate ? GENERIC_WRITE : FILE_APPEND_DATA, &oa, &iosb, NULL,
                          FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, Truncate ? FILE_OVERWRITE_IF : FILE_OPEN_IF,
                          FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(status)) {
        return;
    }
    size_t len = 0;
    (void)RtlStringCbLengthA(line, sizeof(line), &len);
    LARGE_INTEGER end;
    end.HighPart = -1;
    end.LowPart = FILE_WRITE_TO_END_OF_FILE;
    (void)ZwWriteFile(file, NULL, NULL, NULL, &iosb, line, (ULONG)len, &end, NULL);
    ZwClose(file);
}

static ULONG CfParam(WDFKEY Key, PCWSTR Name, ULONG Default, ULONG Min, ULONG Max)
{
    ULONG v = Default;
    UNICODE_STRING name;
    if (Key == NULL) {
        return Default;
    }
    RtlInitUnicodeString(&name, Name);
    if (!NT_SUCCESS(WdfRegistryQueryULong(Key, &name, &v))) {
        return Default;
    }
    return (v < Min || v > Max) ? Default : v;
}

// ---- RK806 over I2C1 --------------------------------------------------------

static NTSTATUS Rk806Read(PCF_CONTEXT Ctx, UCHAR Reg, UCHAR *Value)
{
    SPB_TRANSFER_LIST_AND_ENTRIES(2) seq;
    WDF_MEMORY_DESCRIPTOR input;
    WDF_REQUEST_SEND_OPTIONS options;
    ULONG_PTR count = 0;
    SPB_TRANSFER_LIST_INIT(&seq.List, 2);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionToDevice, 0, &Reg, 1);
    seq.List.Transfers[1] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionFromDevice, 0, Value, 1);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&input, &seq, sizeof(seq));
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, WDF_REL_TIMEOUT_IN_MS(CF_I2C_TIMEOUT_MS));
    NTSTATUS status = WdfIoTargetSendIoctlSynchronously(Ctx->I2c, NULL, IOCTL_SPB_EXECUTE_SEQUENCE,
                                                        &input, NULL, &options, &count);
    if (NT_SUCCESS(status) && count != 2) {
        status = STATUS_DEVICE_PROTOCOL_ERROR;
    }
    return status;
}

static NTSTATUS Rk806Write(PCF_CONTEXT Ctx, UCHAR Reg, UCHAR Value)
{
    UCHAR buffer[2] = { Reg, Value };
    WDF_MEMORY_DESCRIPTOR memory;
    WDF_REQUEST_SEND_OPTIONS options;
    ULONG_PTR written = 0;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&memory, buffer, sizeof(buffer));
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, WDF_REL_TIMEOUT_IN_MS(CF_I2C_TIMEOUT_MS));
    NTSTATUS status = WdfIoTargetSendWriteSynchronously(Ctx->I2c, NULL, &memory, NULL, &options, &written);
    if (NT_SUCCESS(status) && written != sizeof(buffer)) {
        status = STATUS_DEVICE_PROTOCOL_ERROR;
    }
    return status;
}

static UCHAR RailReg(int Cluster)
{
    return Cluster == CF_BIG ? CF_RK806_BUCK1_ON_VSEL : CF_RK806_BUCK3_ON_VSEL;
}

static NTSTATUS RailRead(PCF_CONTEXT Ctx, int Cluster, ULONG *Uv)
{
    UCHAR sel = 0;
    NTSTATUS status = Rk806Read(Ctx, RailReg(Cluster), &sel);
    if (NT_SUCCESS(status)) {
        *Uv = cf_uv_for_vsel(sel);
    }
    return status;
}

// Write the selector, read it back, and wait out the ramp when rising.
static NTSTATUS RailSetReg(PCF_CONTEXT Ctx, UCHAR Reg, ULONG *Recorded, ULONG Uv)
{
    UCHAR sel = (UCHAR)cf_vsel_for_uv(Uv);
    UCHAR back = 0;
    NTSTATUS status = Rk806Write(Ctx, Reg, sel);
    if (NT_SUCCESS(status)) {
        status = Rk806Read(Ctx, Reg, &back);
    }
    if (NT_SUCCESS(status) && back != sel) {
        status = STATUS_DEVICE_DATA_ERROR;
    }
    if (!NT_SUCCESS(status)) {
        // Re-read so the recorded rail is what the PMIC really has. Without an answer it has the old
        // voltage or the new one: count on the lower, so the next raise writes it again.
        if (NT_SUCCESS(Rk806Read(Ctx, Reg, &back))) {
            *Recorded = cf_uv_for_vsel(back);
        } else if (*Recorded > cf_uv_for_vsel(sel)) {
            *Recorded = cf_uv_for_vsel(sel);
        }
        return status;
    }
    ULONG target = cf_uv_for_vsel(sel);
    ULONG wait = cf_ramp_us(*Recorded, target);
    *Recorded = target;
    while (wait > 0) {
        ULONG chunk = wait > 500 ? 500 : wait;
        KeStallExecutionProcessor(chunk);
        wait -= chunk;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS RailSet(PCF_CONTEXT Ctx, int Cluster, ULONG Uv)
{
    if (Uv > CF_RAIL_MAX_UV) {
        return STATUS_INVALID_PARAMETER;
    }
    return RailSetReg(Ctx, RailReg(Cluster), &Ctx->RailUv[Cluster], Uv);
}

// ---- SCMI clock protocol over SMT + SMC -------------------------------------

static NTSTATUS ScmiWaitFree(PCF_CONTEXT Ctx)
{
    for (ULONG i = 0; i < 2000; ++i) {
        if (READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Mailbox + CF_SMT_STATUS)) & CF_SMT_STATUS_FREE) {
            return STATUS_SUCCESS;
        }
        KeStallExecutionProcessor(1);
    }
    return STATUS_DEVICE_BUSY;
}

static NTSTATUS ScmiCall(PCF_CONTEXT Ctx, ULONG Message, const ULONG *Payload, ULONG PayloadWords,
                         ULONG *Response, ULONG ResponseWords)
{
    PUCHAR base = (PUCHAR)Ctx->Mailbox;
    ULONG words[8];
    NTSTATUS status = ScmiWaitFree(Ctx);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    ULONG n = cf_smt_compose((uint32_t *)words, cf_scmi_header(CF_SCMI_PROTO_CLOCK, Message, Ctx->Token++),
                             (const uint32_t *)Payload, PayloadWords);
    WRITE_REGISTER_ULONG((volatile ULONG *)(base + CF_SMT_STATUS), 0);   // busy, no error
    for (ULONG i = 0; i < n; ++i) {
        WRITE_REGISTER_ULONG((volatile ULONG *)(base + CF_SMT_FLAGS + 4 * i), words[i]);
    }
    KeMemoryBarrier();
    ULONG64 smc = VitaCfSmc(Ctx->SmcFid, 0, 0, 0);
    KeMemoryBarrier();
    status = ScmiWaitFree(Ctx);
    ULONG chan = READ_REGISTER_ULONG((volatile ULONG *)(base + CF_SMT_STATUS));
    if (!NT_SUCCESS(status) || (chan & CF_SMT_STATUS_ERROR)) {
        CfTrace(Ctx, L"ScmiLastSmc", (ULONG)smc);
        CfTrace(Ctx, L"ScmiLastChannel", chan);
        return NT_SUCCESS(status) ? STATUS_IO_DEVICE_ERROR : status;
    }
    for (ULONG i = 0; i < ResponseWords; ++i) {
        Response[i] = READ_REGISTER_ULONG((volatile ULONG *)(base + CF_SMT_PAYLOAD + 4 * i));
    }
    if (ResponseWords > 0 && Response[0] != 0) {
        CfTrace(Ctx, L"ScmiLastError", Response[0]);
        return STATUS_UNSUCCESSFUL;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS ClockGetIdMhz(PCF_CONTEXT Ctx, ULONG Id, ULONG *Mhz)
{
    ULONG payload[1] = { Id };
    ULONG resp[3] = { 0 };
    NTSTATUS status = ScmiCall(Ctx, CF_SCMI_CLOCK_RATE_GET, payload, 1, resp, 3);
    if (NT_SUCCESS(status)) {
        ULONG64 hz = ((ULONG64)resp[2] << 32) | resp[1];
        *Mhz = (ULONG)(hz / 1000000);
    }
    return status;
}

static NTSTATUS ClockSetIdMhz(PCF_CONTEXT Ctx, ULONG Id, ULONG Mhz)
{
    ULONG64 hz = (ULONG64)Mhz * 1000000;
    ULONG payload[4] = { 0, Id, (ULONG)hz, (ULONG)(hz >> 32) };   // flags 0: synchronous
    ULONG resp[1] = { 0 };
    return ScmiCall(Ctx, CF_SCMI_CLOCK_RATE_SET, payload, 4, resp, 1);
}

static NTSTATUS ClockGetMhz(PCF_CONTEXT Ctx, int Cluster, ULONG *Mhz)
{
    return ClockGetIdMhz(Ctx, Ctx->ClockId[Cluster], Mhz);
}

static NTSTATUS ClockSetMhz(PCF_CONTEXT Ctx, int Cluster, ULONG Mhz)
{
    return ClockSetIdMhz(Ctx, Ctx->ClockId[Cluster], Mhz);
}

// ---- the GPU -----------------------------------------------------------------

// One GPU point: the rail up first, then the clock, then the rail down to the
// point's voltage. A failure leaves the rail at or above what the clock needs.
static NTSTATUS GpuSet(PCF_CONTEXT Ctx, ULONG Idx)
{
    if (Idx >= cf_gpu_table.count) {
        return STATUS_INVALID_PARAMETER;
    }
    ULONG need = cf_gpu_uv(Ctx->GpuUvLevel, Idx), mhz = cf_gpu_table.opp[Idx].mhz;
    NTSTATUS status;
    if (need > CF_GPU_RAIL_MAX_UV) {
        return STATUS_INVALID_PARAMETER;
    }
    if (Ctx->GpuRailUv < need) {
        status = RailSetReg(Ctx, CF_RK806_BUCK5_ON_VSEL, &Ctx->GpuRailUv, need);
        if (!NT_SUCCESS(status)) {
            return status;    // clock untouched
        }
    }
    status = ClockSetIdMhz(Ctx, CF_SCMI_CLK_GPU, mhz);
    if (!NT_SUCCESS(status)) {
        return status;        // rail at or above the old point's: safe
    }
    Ctx->GpuIdx = Idx;
    if (Ctx->GpuRailUv > need) {
        (void)RailSetReg(Ctx, CF_RK806_BUCK5_ON_VSEL, &Ctx->GpuRailUv, need);   // a failure leaves it high: safe
    }
    Ctx->GpuChanges++;
    return STATUS_SUCCESS;
}

// What the Mali driver fills in when asked through \Callback\VitaGpuBusy
// (its pcw.c has the same structure).
typedef struct _VITA_GPU_BUSY {
    ULONG Version;          // in: 1
    ULONG Valid;            // out: 1 once filled in
    ULONGLONG Busy100ns;    // out: job chains on the GPU since its adapter started
} VITA_GPU_BUSY;

// The share of the time since the last call the GPU spent on jobs. FALSE: no
// answer (no Mali driver, or one without the callback) or the first sample.
static BOOLEAN GpuBusyPct(PCF_CONTEXT Ctx, ULONG *Pct)
{
    VITA_GPU_BUSY q = { 1, 0, 0 };
    LARGE_INTEGER hz, now;
    if (Ctx->GpuBusyObject == NULL) {
        return FALSE;
    }
    ExNotifyCallback(Ctx->GpuBusyObject, &q, NULL);
    now = KeQueryPerformanceCounter(&hz);
    if (!q.Valid || hz.QuadPart == 0) {
        Ctx->GpuBusyHave = FALSE;
        return FALSE;
    }
    BOOLEAN have = Ctx->GpuBusyHave && q.Busy100ns >= Ctx->GpuBusyLast && now.QuadPart > Ctx->GpuBusyStamp;
    if (have) {
        ULONGLONG wall = (ULONGLONG)(now.QuadPart - Ctx->GpuBusyStamp) * 10000000ull / (ULONGLONG)hz.QuadPart;
        ULONGLONG pct = wall ? (q.Busy100ns - Ctx->GpuBusyLast) * 100 / wall : 0;
        *Pct = pct > 100 ? 100 : (ULONG)pct;
    }
    Ctx->GpuBusyHave = TRUE;
    Ctx->GpuBusyLast = q.Busy100ns;
    Ctx->GpuBusyStamp = now.QuadPart;
    return have;
}

// The highest point the GPU may use now: GpuMaxMhz, the heat cap, and 400 MHz without a temperature.
static ULONG GpuCap(PCF_CONTEXT Ctx)
{
    ULONG cap = Ctx->GpuCapIdx < Ctx->GpuWantIdx ? Ctx->GpuCapIdx : Ctx->GpuWantIdx;
    return Ctx->Cfg.blind && cap > CF_GPU_BLIND_IDX ? CF_GPU_BLIND_IDX : cap;
}

// The GPU to a point, never above the heat cap; called with the lock held.
// Only the first change and a failure are logged: scaling changes often.
static VOID GpuGo(PCF_CONTEXT Ctx, ULONG idx)
{
    if (Ctx->GpuWantIdx == CF_GPU_NONE) {
        return;
    }
    ULONG cap = GpuCap(Ctx);
    if (idx > cap) {
        idx = cap;
    }
    if (Ctx->GpuWaitMs > Ctx->PeriodMs) {
        Ctx->GpuWaitMs -= Ctx->PeriodMs;
        return;
    }
    Ctx->GpuWaitMs = 0;
    if (idx != Ctx->GpuIdx) {
        BOOLEAN first = Ctx->GpuIdx == CF_GPU_NONE;
        NTSTATUS status = GpuSet(Ctx, idx);
        BOOLEAN ok = NT_SUCCESS(status);
        // A failed change is tried again once a second for as long as it takes: giving up would
        // also give up the heat cap. Logged at the first failure, every minute and at the end.
        if (ok ? first || Ctx->GpuFaults != 0 : Ctx->GpuFaults % 60 == 0)
        CfLog(Ctx, FALSE, "GPU to %u MHz, rail %u mV (status 0x%08x, %d C)\r\n", cf_gpu_table.opp[idx].mhz,
              Ctx->GpuRailUv / 1000, status, Ctx->TempDk ? ((LONG)Ctx->TempDk - 2732) / 10 : -273);
        if (!ok) {
            if (Ctx->GpuFaults++ % 60 == 0) {
                CfTrace(Ctx, L"GpuLastFault", (ULONG)status);
            }
            Ctx->GpuWaitMs = CF_GPU_RETRY_MS;
        } else {
            Ctx->GpuFaults = 0;
        }
    }
}

// ---- transitions -------------------------------------------------------------

static NTSTATUS SetCluster(PCF_CONTEXT Ctx, int Cluster, ULONG NewIdx)
{
    ULONG cur = Ctx->St.idx[Cluster];
    if (NewIdx == cur) {
        return STATUS_SUCCESS;
    }
    ULONG need = cf_rail_uv(&Ctx->Cfg, Cluster, NewIdx);
    ULONG mhz = cf_tables[Cluster].opp[NewIdx].mhz;
    NTSTATUS status;
    if (NewIdx > cur) {
        if (Ctx->RailUv[Cluster] < need) {
            status = RailSet(Ctx, Cluster, need);
            if (!NT_SUCCESS(status)) {
                return status;    // clock untouched
            }
        }
        status = ClockSetMhz(Ctx, Cluster, mhz);
        if (!NT_SUCCESS(status)) {
            return status;        // rail raised, clock unchanged: safe
        }
    } else {
        status = ClockSetMhz(Ctx, Cluster, mhz);
        if (!NT_SUCCESS(status)) {
            return status;        // nothing lowered
        }
        Ctx->St.idx[Cluster] = NewIdx;
        if (Ctx->RailUv[Cluster] > need) {
            status = RailSet(Ctx, Cluster, need);   // a failure leaves the rail high: safe
        }
    }
    Ctx->St.idx[Cluster] = NewIdx;
    Ctx->Transitions[Cluster]++;
    return status;
}

// 1.0.0.26: the voltage levels in force now (cf_uv_level_now). Called with the lock held; when
// Undervolt 2's time comes the rails go down to it at the speeds they are at (a failure leaves
// a rail high: safe).
static VOID VoltageLevels(PCF_CONTEXT Ctx)
{
    ULONGLONG up = KeQueryInterruptTime() / 10000;
    ULONG cpu = cf_uv_level_now(Ctx->VoltageCpu, up), gpu = cf_uv_level_now(Ctx->VoltageGpu, up);
    if (cpu != Ctx->Cfg.uv_level) {
        Ctx->Cfg.uv_level = cpu;
        for (int c = 0; c < CF_CLUSTERS; ++c) {
            ULONG need = cf_rail_uv(&Ctx->Cfg, c, Ctx->St.idx[c]);
            if (Ctx->RailUv[c] > need) {
                (void)RailSet(Ctx, c, need);
            }
        }
        CfLog(Ctx, FALSE, "CPU voltage level %u: rails %u/%u mV\r\n", cpu, Ctx->RailUv[0] / 1000, Ctx->RailUv[1] / 1000);
    }
    if (gpu != Ctx->GpuUvLevel) {
        Ctx->GpuUvLevel = gpu;
        if (Ctx->GpuWantIdx != CF_GPU_NONE && Ctx->GpuIdx != CF_GPU_NONE && Ctx->GpuRailUv > cf_gpu_uv(gpu, Ctx->GpuIdx)) {
            (void)RailSetReg(Ctx, CF_RK806_BUCK5_ON_VSEL, &Ctx->GpuRailUv, cf_gpu_uv(gpu, Ctx->GpuIdx));
        }
        CfLog(Ctx, FALSE, "GPU voltage level %u: rail %u mV\r\n", gpu, Ctx->GpuRailUv / 1000);
    }
}

// Both clusters to the 1200 MHz boot rate with rails at or above its voltage.
static VOID GoSafe(PCF_CONTEXT Ctx)
{
    for (int c = 0; c < CF_CLUSTERS; ++c) {
        ULONG need = cf_rail_uv(&Ctx->Cfg, c, CF_SAFE_IDX);
        if (Ctx->RailUv[c] < need) {
            if (!NT_SUCCESS(RailSet(Ctx, c, need))) {
                continue;   // cannot raise: leave the clock where it is
            }
        }
        if (NT_SUCCESS(ClockSetMhz(Ctx, c, cf_tables[c].opp[CF_SAFE_IDX].mhz))) {
            Ctx->St.idx[c] = CF_SAFE_IDX;
        }
    }
}

// ---- inputs -------------------------------------------------------------------

static ULONG_PTR MapCpu(ULONG_PTR Context)
{
    UNREFERENCED_PARAMETER(Context);
    ULONG index = KeGetCurrentProcessorIndex();
    ULONG64 midr = _ReadStatusReg(CF_MIDR_EL1);
    ULONG part = (ULONG)((midr >> 4) & 0xFFF);
    if (index < CF_MAX_CPUS) {
        g_CpuCluster[index] = part == CF_PART_A53 ? CF_LITTLE : part == CF_PART_A72 ? CF_BIG : 0xFF;
    }
    return 0;
}

static NTSTATUS SampleLoads(PCF_CONTEXT Ctx, ULONG Load[CF_CLUSTERS])
{
    CF_PROC_PERF now[CF_MAX_CPUS];
    ULONG got = 0;
    NTSTATUS status = ZwQuerySystemInformation(CF_SystemProcessorPerformanceInformation, now,
                                               Ctx->Cpus * sizeof(CF_PROC_PERF), &got);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    Load[CF_LITTLE] = Load[CF_BIG] = 0;
    if (Ctx->HaveLast) {
        for (ULONG i = 0; i < Ctx->Cpus; ++i) {
            LONGLONG idle = now[i].IdleTime.QuadPart - Ctx->Last[i].IdleTime.QuadPart;
            LONGLONG total = (now[i].KernelTime.QuadPart - Ctx->Last[i].KernelTime.QuadPart) +
                             (now[i].UserTime.QuadPart - Ctx->Last[i].UserTime.QuadPart);
            ULONG busy = 0;
            if (total > 0) {
                LONGLONG b = total - idle;
                busy = b <= 0 ? 0 : (ULONG)((b * 100) / total);
            }
            UCHAR c = Ctx->Cluster[i];
            if (c < CF_CLUSTERS && busy > Load[c]) {
                Load[c] = busy;
            }
        }
    }
    RtlCopyMemory(Ctx->Last, now, Ctx->Cpus * sizeof(CF_PROC_PERF));
    Ctx->HaveLast = TRUE;
    return STATUS_SUCCESS;
}

// Evaluate a method on our own ACPI device; returns up to MaxInts integers.
static NTSTATUS AcpiInts(PCF_CONTEXT Ctx, ULONG MethodName, ULONG *Out, ULONG MaxInts, ULONG *Count)
{
    ACPI_EVAL_INPUT_BUFFER in;
    UCHAR outBuffer[256];
    PACPI_EVAL_OUTPUT_BUFFER out = (PACPI_EVAL_OUTPUT_BUFFER)outBuffer;
    WDF_MEMORY_DESCRIPTOR inDesc, outDesc;
    ULONG_PTR bytes = 0;
    RtlZeroMemory(&in, sizeof(in));
    in.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    in.MethodNameAsUlong = MethodName;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, &in, sizeof(in));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&outDesc, outBuffer, sizeof(outBuffer));
    NTSTATUS status = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(Ctx->Device), NULL,
                                                        IOCTL_ACPI_EVAL_METHOD, &inDesc, &outDesc, NULL, &bytes);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (out->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE) {
        return STATUS_ACPI_INVALID_DATA;
    }
    PACPI_METHOD_ARGUMENT arg = out->Argument;
    ULONG n = 0;
    for (ULONG i = 0; i < out->Count && n < MaxInts; ++i) {
        if (arg->Type == ACPI_METHOD_ARGUMENT_INTEGER) {
            Out[n++] = arg->Argument;
        }
        arg = ACPI_METHOD_NEXT_ARGUMENT(arg);
    }
    *Count = n;
    return STATUS_SUCCESS;
}

static VOID ReadTemp(PCF_CONTEXT Ctx)
{
    ULONG t[CF_ZONES] = { 0 }, n = 0;
    BOOLEAN was = Ctx->Cfg.blind;
    if (NT_SUCCESS(AcpiInts(Ctx, (ULONG)'PMET', t, CF_ZONES, &n)) && n > 0) {   // "TEMP": 6 zones, 3 on older firmware
        ULONG hottest = 0;
        RtlCopyMemory(Ctx->Zone, t, sizeof(t));
        Ctx->ZoneCount = n;
        for (ULONG i = 0; i < n; ++i) {
            // 3732 (100.0 C) is Thermal.asl's "untrusted reading": ignore it.
            if (t[i] != 3732 && t[i] > hottest) {
                hottest = t[i];
            }
        }
        Ctx->TempDk = hottest;
    } else {
        n = 0;
    }
    Ctx->Cfg.blind = cf_blind(&Ctx->BlindReads, (const uint32_t *)t, n);
    if (Ctx->Cfg.blind) {
        // What was read last is old by now.
        RtlZeroMemory(Ctx->Zone, sizeof(Ctx->Zone));
        Ctx->TempDk = 0;
    }
    if (Ctx->Cfg.blind != was) {
        CfLog(Ctx, FALSE, was ? "temperatures are read again\r\n" : "no temperature can be read: the hot limits until one can\r\n");
    }
}

// Both clusters to their display-off rates. Returns the first failure.
static NTSTATUS ParkClusters(PCF_CONTEXT Ctx)
{
    NTSTATUS first = STATUS_SUCCESS;
    for (int c = 0; c < CF_CLUSTERS && !Ctx->CpuStopped; ++c) {
        ULONG idx = Ctx->ParkIdx[c];
        if (Ctx->Cfg.blind && idx > Ctx->Cfg.hot_cap_idx[c]) {
            idx = Ctx->Cfg.hot_cap_idx[c];
        }
        NTSTATUS status = SetCluster(Ctx, c, idx);
        if (!NT_SUCCESS(status) && NT_SUCCESS(first)) {
            first = status;
        }
    }
    return first;
}

// ---- governor ------------------------------------------------------------------

static VOID LogResidency(PCF_CONTEXT Ctx)
{
    CHAR text[2][200];
    for (int c = 0; c < CF_CLUSTERS; ++c) {
        ULONG total = 0, used = 0;
        for (ULONG i = 0; i < cf_tables[c].count; ++i) {
            total += Ctx->Residency[c][i];
        }
        text[c][0] = 0;
        for (ULONG i = 0; i < cf_tables[c].count && total; ++i) {
            if (Ctx->Residency[c][i]) {
                CHAR part[24];
                (void)RtlStringCbPrintfA(part, sizeof(part), " %u:%u%%", cf_tables[c].opp[i].mhz,
                                         Ctx->Residency[c][i] * 100 / total);
                (void)RtlStringCbCatA(text[c], sizeof(text[c]), part);
                used++;
            }
            Ctx->Residency[c][i] = 0;
        }
    }
    LONG tc = Ctx->TempDk ? ((LONG)Ctx->TempDk - 2732) / 10 : -273;
    CHAR zones[64] = "";
    for (ULONG i = 0; i < Ctx->ZoneCount && i < CF_ZONES; ++i) {
        CHAR part[12];
        (void)RtlStringCbPrintfA(part, sizeof(part), "%s%d", i ? "/" : " zones ",
                                 Ctx->Zone[i] ? ((LONG)Ctx->Zone[i] - 2732) / 10 : -273);
        (void)RtlStringCbCatA(zones, sizeof(zones), part);
    }
    CfLog(Ctx, FALSE, "A53%s | A72%s | now %u/%u MHz, rails %u/%u mV, %d C%s, levels %u/%u gpu %u, %u/%u changes, faults %u\r\n",
          text[0], text[1], cf_tables[0].opp[Ctx->St.idx[0]].mhz, cf_tables[1].opp[Ctx->St.idx[1]].mhz,
          Ctx->RailUv[0] / 1000, Ctx->RailUv[1] / 1000, tc, zones, Ctx->St.thermal_level[0], Ctx->St.thermal_level[1],
          Ctx->St.gpu_level, Ctx->Transitions[0], Ctx->Transitions[1], Ctx->TotalFaults);
    Ctx->Transitions[0] = Ctx->Transitions[1] = 0;
    if (Ctx->GpuWantIdx != CF_GPU_NONE && Ctx->GpuIdx != CF_GPU_NONE) {
        ULONG total = 0;
        CHAR gpu[160];
        gpu[0] = 0;
        for (ULONG i = 0; i < cf_gpu_table.count; ++i) {
            total += Ctx->GpuResidency[i];
        }
        for (ULONG i = 0; i < cf_gpu_table.count && total; ++i) {
            if (Ctx->GpuResidency[i]) {
                CHAR part[24];
                (void)RtlStringCbPrintfA(part, sizeof(part), " %u:%u%%", cf_gpu_table.opp[i].mhz,
                                         Ctx->GpuResidency[i] * 100 / total);
                (void)RtlStringCbCatA(gpu, sizeof(gpu), part);
            }
            Ctx->GpuResidency[i] = 0;
        }
        CfLog(Ctx, FALSE, "GPU%s | now %u MHz (cap %u), rail %u mV, busy %d%%, %u changes\r\n", gpu,
              cf_gpu_table.opp[Ctx->GpuIdx].mhz, cf_gpu_table.opp[GpuCap(Ctx)].mhz,
              Ctx->GpuRailUv / 1000, Ctx->GpuBusyCount ? (LONG)(Ctx->GpuBusySum / Ctx->GpuBusyCount) : -1, Ctx->GpuChanges);
        Ctx->GpuBusySum = Ctx->GpuBusyCount = Ctx->GpuChanges = 0;
    }
}

VOID CfTick(WDFTIMER Timer)
{
    PCF_CONTEXT ctx = CfGetContext(WdfTimerGetParentObject(Timer));
    WdfWaitLockAcquire(ctx->Lock, NULL);
    if (!ctx->Running) {
        WdfWaitLockRelease(ctx->Lock);
        return;
    }
    if (ctx->Parked && !ctx->ParkHot) {
        // Display off: hold the park rates and touch nothing; only watch the temperature.
        BOOLEAN wasBlind = ctx->Cfg.blind;
        ReadTemp(ctx);
        if (ctx->Cfg.blind != wasBlind) {
            (void)ParkClusters(ctx);
        }
        if (ctx->Cfg.blind) {
            GpuGo(ctx, ctx->GpuIdx);   // down to its cap
        }
        if (ctx->TempDk != 0 && ctx->TempDk >= ctx->Cfg.warm_dk) {
            ctx->ParkHot = TRUE;
            ctx->HaveLast = FALSE;
            CfLog(ctx, FALSE, "parked but %u C: governing until the display returns\r\n", ctx->TempDk / 10 - 273);
            WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_MS(ctx->PeriodMs));
        } else {
            WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_MS(CF_PARK_PERIOD_MS));
        }
        WdfWaitLockRelease(ctx->Lock);
        return;
    }
    VoltageLevels(ctx);
    ULONG load[CF_CLUSTERS] = { 0, 0 };
    if (NT_SUCCESS(SampleLoads(ctx, load))) {
        ctx->LastLoad[0] = load[0];
        ctx->LastLoad[1] = load[1];
        ctx->StatLoadSum[0] += load[0];
        ctx->StatLoadSum[1] += load[1];
        ctx->StatLoadCount++;
        BOOLEAN gpuTick = FALSE;
        ctx->TicksSinceTemp += ctx->PeriodMs;
        if (ctx->TicksSinceTemp >= CF_TEMP_EVERY_MS) {
            ctx->TicksSinceTemp = 0;
            ReadTemp(ctx);
            gpuTick = TRUE;
            ctx->StatLoad[0] = ctx->StatLoadSum[0] / ctx->StatLoadCount;
            ctx->StatLoad[1] = ctx->StatLoadSum[1] / ctx->StatLoadCount;
            ctx->StatLoadSum[0] = ctx->StatLoadSum[1] = ctx->StatLoadCount = 0;
            ctx->StatBusy = ctx->StatBusyCount ? ctx->StatBusySum / ctx->StatBusyCount : VITACPUFREQ_UNKNOWN;
            ctx->StatBusySum = ctx->StatBusyCount = 0;
        }
        uint32_t want[CF_CLUSTERS], temps[CF_CLUSTERS];
        // 1.0.0.13: each cluster on its own zone (the hottest is the fallback and the 95 C backstop).
        temps[CF_LITTLE] = cf_part_temp((const uint32_t *)ctx->Zone, ctx->ZoneCount, CF_ZONE_LITTLE, ctx->Cfg.hot_dk);
        temps[CF_BIG] = cf_part_temp((const uint32_t *)ctx->Zone, ctx->ZoneCount, CF_ZONE_BIG, ctx->Cfg.hot_dk);
        cf_step(&ctx->Cfg, &ctx->St, (const uint32_t *)load, temps, want);
        // The GPU's busy time, every CF_GPU_SAMPLE_MS, also when the GPU is not ours to set (for the status).
        BOOLEAN gpuSample = FALSE, gpuHave = FALSE;
        ULONG busy = 0;
        ctx->GpuTicksMs += ctx->PeriodMs;
        if (ctx->GpuTicksMs >= CF_GPU_SAMPLE_MS) {
            ctx->GpuTicksMs = 0;
            gpuSample = TRUE;
            gpuHave = GpuBusyPct(ctx, &busy);
            if (gpuHave) {
                ctx->StatBusySum += busy;
                ctx->StatBusyCount++;
            }
        }
        if (ctx->GpuWantIdx != CF_GPU_NONE) {
            if (gpuTick) {
                // 1.0.0.13: the GPU on the GPU's zone (before: the hottest zone and the CPU's level).
                uint32_t gt = cf_part_temp((const uint32_t *)ctx->Zone, ctx->ZoneCount, ctx->GpuSensor, ctx->Cfg.hot_dk);
                cf_thermal_update(&ctx->Cfg, &ctx->St.gpu_level, gt);
                ctx->GpuCapIdx = cf_gpu_next_cap(&ctx->Cfg, ctx->GpuCapIdx, ctx->GpuWantIdx, ctx->St.gpu_level,
                                                 gt, &ctx->GpuCapSecs);
            }
            ULONG cap = GpuCap(ctx);
            BOOLEAN scale = ctx->GpuScale && !ctx->GpuPin;
            ULONG idx = !scale || ctx->GpuIdx == CF_GPU_NONE ? cap : ctx->GpuIdx;
            if (scale && gpuSample) {
                if (gpuHave) {
                    idx = cf_gpu_scale(idx, cap, cf_gpu_floor(idx, ctx->GpuMinIdx, busy, ctx->Eco ? 0 : ctx->GpuFlatMhz),
                                       busy, &ctx->GpuScaleState);
                    ctx->GpuBusySum += busy;
                    ctx->GpuBusyCount++;
                } else if (!ctx->GpuBusyHave) {
                    idx = cap;   // nobody answers: no scaling
                }
            }
            GpuGo(ctx, idx);
            if (ctx->GpuWantIdx != CF_GPU_NONE && ctx->GpuIdx < ARRAYSIZE(ctx->GpuResidency)) {
                ctx->GpuResidency[ctx->GpuIdx]++;
            }
        }
        if (ctx->CpuStopped && gpuTick &&
            (ctx->St.idx[CF_LITTLE] != CF_SAFE_IDX || ctx->St.idx[CF_BIG] != CF_SAFE_IDX)) {
            GoSafe(ctx);   // one of them did not get there yet
        }
        for (int c = 0; c < CF_CLUSTERS && !ctx->CpuStopped; ++c) {
            NTSTATUS status = SetCluster(ctx, c, want[c]);
            // Counted for each cluster: one that fails every time must reach the limit
            // even while the other one succeeds.
            if (NT_SUCCESS(status)) {
                ctx->ClusterFaults[c] = 0;
            } else {
                ctx->ClusterFaults[c]++;
                ctx->TotalFaults++;
                CfTrace(ctx, L"CpuFreqLastFault", (ULONG)status);
                CfLog(ctx, FALSE, "fault 0x%08x cluster %d to %u MHz\r\n", status, c, cf_tables[c].opp[want[c]].mhz);
            }
        }
        ctx->Faults = 0;
        for (int c = 0; c < CF_CLUSTERS; ++c) {
            ctx->Residency[c][ctx->St.idx[c]]++;
            if (ctx->ClusterFaults[c] > ctx->Faults) {
                ctx->Faults = ctx->ClusterFaults[c];
            }
        }
        if (ctx->Faults >= CF_FAULT_LIMIT && !ctx->CpuStopped) {
            // The timer goes on: the GPU still needs its heat cap.
            ctx->CpuStopped = TRUE;
            GoSafe(ctx);
            CfStage(ctx, L"Stopped after repeated faults; at 1200 MHz", STATUS_IO_DEVICE_ERROR);
            CfLog(ctx, FALSE, "stopped after %u faults in a row; both clusters at 1200 MHz\r\n", ctx->Faults);
        }
    }
    ctx->TicksSinceLog += ctx->PeriodMs;
    if (ctx->TicksSinceLog >= CF_LOG_SECONDS * 1000) {
        ctx->TicksSinceLog = 0;
        LogResidency(ctx);
    }
    WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_MS(ctx->PeriodMs));
    WdfWaitLockRelease(ctx->Lock);
}

// ---- standby ------------------------------------------------------------------

// GUID_CONSOLE_DISPLAY_STATE: 0 off, 1 on, 2 dimmed. Off is how modern standby begins.
NTSTATUS CfDisplayState(LPCGUID SettingGuid, PVOID Value, ULONG ValueLength, PVOID Context)
{
    PCF_CONTEXT ctx = Context;
    if (RtlCompareMemory(SettingGuid, &CfDisplayGuid, sizeof(GUID)) != sizeof(GUID) || Value == NULL ||
        ValueLength < sizeof(ULONG)) {
        return STATUS_SUCCESS;
    }
    BOOLEAN off = *(ULONG *)Value == 0;
    WdfWaitLockAcquire(ctx->Lock, NULL);
    if (ctx->Running && ctx->ParkEnabled && off != ctx->Parked) {
        if (off) {
            NTSTATUS first = ParkClusters(ctx);
            ctx->Parked = TRUE;
            ctx->ParkHot = FALSE;
            CfLog(ctx, FALSE, "display off: parked at %u/%u MHz, rails %u/%u mV (status 0x%08x)\r\n",
                  cf_tables[0].opp[ctx->St.idx[0]].mhz, cf_tables[1].opp[ctx->St.idx[1]].mhz,
                  ctx->RailUv[0] / 1000, ctx->RailUv[1] / 1000, first);
        } else {
            ctx->Parked = FALSE;
            ctx->ParkHot = FALSE;
            ctx->HaveLast = FALSE;
            CfLog(ctx, FALSE, "display on: governing again\r\n");
            WdfTimerStart(ctx->Timer, WDF_REL_TIMEOUT_IN_MS(ctx->PeriodMs));
        }
    }
    WdfWaitLockRelease(ctx->Lock);
    return STATUS_SUCCESS;
}

// ---- PnP / power -----------------------------------------------------------------

NTSTATUS CfPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    PCF_CONTEXT ctx = CfGetContext(Device);
    PCM_PARTIAL_RESOURCE_DESCRIPTOR i2c = NULL, mem = NULL;
    UNREFERENCED_PARAMETER(Raw);
    for (ULONG i = 0; i < WdfCmResourceListGetCount(Translated); ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        if (d == NULL) {
            continue;
        }
        if (d->Type == CmResourceTypeConnection && d->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
            d->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C && i2c == NULL) {
            i2c = d;
        } else if (d->Type == CmResourceTypeMemory && mem == NULL) {
            mem = d;
        }
    }
    if (i2c == NULL || mem == NULL) {
        CfStage(ctx, L"Missing I2C or mailbox resource", STATUS_DEVICE_CONFIGURATION_ERROR);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    ctx->MailboxLength = mem->u.Memory.Length;
    ctx->Mailbox = (volatile ULONG *)MmMapIoSpaceEx(mem->u.Memory.Start, ctx->MailboxLength,
                                                    PAGE_READWRITE | PAGE_NOCACHE);
    if (ctx->Mailbox == NULL) {
        CfStage(ctx, L"Mailbox map failed", STATUS_INSUFFICIENT_RESOURCES);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    DECLARE_UNICODE_STRING_SIZE(path, RESOURCE_HUB_PATH_SIZE);
    NTSTATUS status = RESOURCE_HUB_CREATE_PATH_FROM_ID(&path, i2c->u.Connection.IdLowPart,
                                                       i2c->u.Connection.IdHighPart);
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_IO_TARGET_OPEN_PARAMS open;
    if (NT_SUCCESS(status)) {
        WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
        attributes.ParentObject = Device;
        status = WdfIoTargetCreate(Device, &attributes, &ctx->I2c);
    }
    if (NT_SUCCESS(status)) {
        WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&open, &path, GENERIC_READ | GENERIC_WRITE);
        status = WdfIoTargetOpen(ctx->I2c, &open);
    }
    if (!NT_SUCCESS(status)) {
        CfStage(ctx, L"I2C open failed", status);
    }
    return status;
}

NTSTATUS CfReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    PCF_CONTEXT ctx = CfGetContext(Device);
    UNREFERENCED_PARAMETER(Translated);
    if (ctx->I2c != NULL) {
        WdfIoTargetClose(ctx->I2c);
        WdfObjectDelete(ctx->I2c);
        ctx->I2c = NULL;
    }
    if (ctx->Mailbox != NULL) {
        MmUnmapIoSpace((PVOID)ctx->Mailbox, ctx->MailboxLength);
        ctx->Mailbox = NULL;
    }
    return STATUS_SUCCESS;
}

static VOID ReadConfig(PCF_CONTEXT Ctx)
{
    WDFKEY key = NULL;
    (void)WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key);
    cf_default_config(&Ctx->Cfg, Ctx->TopAllowed != FALSE);
    Ctx->Disabled = CfParam(key, L"Disable", 0, 0, 1) != 0;
    Ctx->PeriodMs = CfParam(key, L"PeriodMs", 40, 20, 500);
    Ctx->Cfg.target_load_pct = CfParam(key, L"TargetLoad", 70, 30, 95);
    Ctx->Cfg.jump_load_pct = CfParam(key, L"JumpLoad", 85, 50, 100);
    Ctx->Cfg.down_ticks = CfParam(key, L"DownTicks", 3, 1, 50);
    Ctx->Cfg.margin_uv = CfParam(key, L"MarginMv", 0, 0, 50) * 1000;
    // 1.0.0.26: 0 Standard (the default), 1 Undervolt 1, 2 Undervolt 2.
    Ctx->VoltageCpu = CfParam(key, L"VoltageCpu", CF_UV_DEFAULT, 0, CF_UV_LEVELS - 1);
    Ctx->VoltageGpu = CfParam(key, L"VoltageGpu", CF_UV_DEFAULT, 0, CF_UV_LEVELS - 1);
    {
        ULONGLONG up = KeQueryInterruptTime() / 10000;
        Ctx->Cfg.uv_level = cf_uv_level_now(Ctx->VoltageCpu, up);
        Ctx->GpuUvLevel = cf_uv_level_now(Ctx->VoltageGpu, up);
    }
    ULONG minMhz = CfParam(key, L"MinMhz", 408, 408, 1800);
    // 1.0.0.5: with HighSpeeds = 1 the two values may go above 1800 MHz (2016 A53, 2016 / 2208 A72).
    Ctx->HighSpeeds = CfParam(key, L"HighSpeeds", 0, 0, 1) != 0;
    ULONG maxL = CfParam(key, L"MaxMhzLittle", 0, 0, 2016);
    ULONG maxB = CfParam(key, L"MaxMhzBig", 0, 0, 2208);
    for (int c = 0; c < CF_CLUSTERS; ++c) {
        ULONG maxMhz = c == CF_LITTLE ? maxL : maxB;
        Ctx->Cfg.min_idx[c] = cf_idx_for_mhz(c, minMhz);
        Ctx->Cfg.max_idx[c] = cf_max_idx(c, maxMhz, Ctx->HighSpeeds != FALSE);
        if (Ctx->Cfg.min_idx[c] > Ctx->Cfg.max_idx[c]) {
            Ctx->Cfg.min_idx[c] = Ctx->Cfg.max_idx[c];
        }
    }
    // 1.0.0.19: no GpuMaxMhz means 700 MHz with load scaling (before: the GPU was left at the
    // firmware's fixed clock). 800 and 900 MHz need GpuHighSpeeds (VitaControl's "Higher GPU speeds").
    ULONG gpuMax = CfParam(key, L"GpuMaxMhz", 0, 0, 900);
    if (gpuMax < 300 || (gpuMax > CF_GPU_NORMAL_MAX_MHZ && CfParam(key, L"GpuHighSpeeds", 0, 0, 1) == 0)) {
        gpuMax = CF_GPU_NORMAL_MAX_MHZ;
    }
    Ctx->GpuWantIdx = cf_gpu_idx_for_mhz(gpuMax);
    Ctx->GpuScale = CfParam(key, L"GpuScale", 1, 0, 1) != 0;
    Ctx->GpuPin = CfParam(key, L"GpuPin", 0, 0, 1) != 0;
    // 1.0.0.20: the same switch holds both CPU clusters at their top allowed speed; CpuPin = 0 leaves the CPU on its load.
    Ctx->CpuPin = CfParam(key, L"CpuPin", 1, 0, 1) != 0;
    Ctx->Cfg.pin_max = Ctx->GpuPin && Ctx->CpuPin;
    // 1.0.0.21: Best efficiency: 1416 MHz unless the load asks for more for EcoHoldMs (500).
    Ctx->Eco = CfParam(key, L"Eco", 0, 0, 1) != 0;
    Ctx->Cfg.eco = Ctx->Eco;
    {
        ULONG ecoMhz = CfParam(key, L"EcoMhz", 1416, 408, 1800);
        ULONG holdMs = CfParam(key, L"EcoHoldMs", 500, 0, 5000);
        Ctx->Cfg.eco_idx[CF_LITTLE] = cf_idx_for_mhz(CF_LITTLE, ecoMhz);
        Ctx->Cfg.eco_idx[CF_BIG] = cf_idx_for_mhz(CF_BIG, ecoMhz);
        Ctx->Cfg.eco_up_ticks = Ctx->PeriodMs ? (holdMs + Ctx->PeriodMs - 1) / Ctx->PeriodMs : 13;
    }
    // 1.0.0.23: with real work to do, no slower than the lowest voltage allows (1416 MHz CPU, 700 MHz GPU).
    Ctx->Cfg.flat_mhz = CfParam(key, L"FlatMhz", 200, 0, 1800);
    Ctx->GpuFlatMhz = CfParam(key, L"GpuFlatMhz", CF_GPU_FLAT_MHZ, 0, 900);
    Ctx->GpuMinIdx = cf_gpu_idx_for_mhz(CfParam(key, L"GpuMinMhz", 300, 300, 900));
    Ctx->GpuSensor = CfParam(key, L"GpuSensor", CF_ZONE_GPU_DEF, 0, CF_ZONE_HOTTEST);
    Ctx->ParkEnabled = CfParam(key, L"StandbyPark", 1, 0, 1) != 0;
    ULONG parkL = CfParam(key, L"ParkMhzLittle", 1800, 408, 1800);
    ULONG parkB = CfParam(key, L"ParkMhzBig", 1800, 408, 1800);
    for (int c = 0; c < CF_CLUSTERS; ++c) {
        ULONG idx = cf_idx_for_mhz(c, c == CF_LITTLE ? parkL : parkB);
        Ctx->ParkIdx[c] = idx > Ctx->Cfg.max_idx[c] ? Ctx->Cfg.max_idx[c] : idx;
    }
    Ctx->Cfg.warm_dk = cf_dk_from_c((int32_t)CfParam(key, L"ThermalWarmC", 85, 60, 110));
    Ctx->Cfg.hot_dk = cf_dk_from_c((int32_t)CfParam(key, L"ThermalHotC", 95, 65, 115));
    Ctx->Cfg.release_dk = cf_dk_from_c((int32_t)CfParam(key, L"ThermalReleaseC", 80, 50, 105));
    // 1.0.0.15: warm steps the cap one point a second above ThermalWarmC and back up one point
    // every 3 s below ThermalRaiseC, so the clusters settle at the fastest rate they can hold.
    Ctx->Cfg.raise_dk = cf_dk_from_c((int32_t)CfParam(key, L"ThermalRaiseC", 83, 50, 105));
    Ctx->Cfg.down_step_ticks = 1000 / Ctx->PeriodMs;
    Ctx->Cfg.up_step_ticks = 3000 / Ctx->PeriodMs;
    // 1.0.0.14: the GPU's own warm and release, 5 C above the CPU's.
    Ctx->Cfg.gpu_warm_dk = cf_dk_from_c((int32_t)CfParam(key, L"GpuWarmC", 90, 70, 94));
    Ctx->Cfg.gpu_release_dk = cf_dk_from_c((int32_t)CfParam(key, L"GpuReleaseC", 85, 60, 93));
    if (Ctx->Cfg.gpu_release_dk >= Ctx->Cfg.gpu_warm_dk) {
        Ctx->Cfg.gpu_release_dk = Ctx->Cfg.gpu_warm_dk - 50;   // release always below warm
    }
    if (key != NULL) {
        WdfRegistryClose(key);
    }
}

NTSTATUS CfD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Previous)
{
    PCF_CONTEXT ctx = CfGetContext(Device);
    UNREFERENCED_PARAMETER(Previous);
    NTSTATUS status;

    // Firmware facts: SMC function and clock IDs, and the top-OPP verdict.
    ULONG ids[3] = { 0 }, n = 0;
    status = AcpiInts(ctx, (ULONG)'DIPC', ids, 3, &n);   // "CPID"
    if (!NT_SUCCESS(status) || n != 3) {
        CfStage(ctx, L"CPID method missing", NT_SUCCESS(status) ? STATUS_ACPI_INVALID_DATA : status);
        return STATUS_SUCCESS;   // stay loaded, do nothing
    }
    ctx->SmcFid = ids[0];
    ctx->ClockId[CF_LITTLE] = ids[1];
    ctx->ClockId[CF_BIG] = ids[2];
    UCHAR top = 0;
    ULONG topLen = sizeof(top);
    UNICODE_STRING var = RTL_CONSTANT_STRING(L"VitaCpuTopOpp");
    if (NT_SUCCESS(ExGetFirmwareEnvironmentVariable(&var, (LPGUID)&CfVarGuid, &top, &topLen, NULL))) {
        ctx->TopAllowed = top == 1;
    }
    ReadConfig(ctx);
    CfTrace(ctx, L"TopOpp", ctx->TopAllowed);
    CfTrace(ctx, L"HighSpeeds", ctx->HighSpeeds);
    CfTrace(ctx, L"MaxMhzLittle", cf_tables[CF_LITTLE].opp[ctx->Cfg.max_idx[CF_LITTLE]].mhz);
    CfTrace(ctx, L"MaxMhzBig", cf_tables[CF_BIG].opp[ctx->Cfg.max_idx[CF_BIG]].mhz);
    if (ctx->Disabled) {
        CfStage(ctx, L"Disabled by the Disable parameter", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }

    // Which CPU is in which cluster, from each core's MIDR.
    ctx->Cpus = KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS);
    if (ctx->Cpus > CF_MAX_CPUS) {
        ctx->Cpus = CF_MAX_CPUS;
    }
    RtlFillMemory(g_CpuCluster, sizeof(g_CpuCluster), 0xFF);
    KeIpiGenericCall(MapCpu, 0);
    ULONG little = 0, big = 0, littleMask = 0, bigMask = 0;
    for (ULONG i = 0; i < ctx->Cpus; ++i) {
        ctx->Cluster[i] = g_CpuCluster[i];
        if (g_CpuCluster[i] == CF_LITTLE) { little++; littleMask |= 1u << i; }
        if (g_CpuCluster[i] == CF_BIG) { big++; bigMask |= 1u << i; }
    }
    CfTrace(ctx, L"LittleCpuMask", littleMask);
    CfTrace(ctx, L"BigCpuMask", bigMask);
    if (little == 0 || big == 0 || little + big != ctx->Cpus) {
        CfStage(ctx, L"Unexpected CPU layout (need A53 + A72 only)", STATUS_NOT_SUPPORTED);
        return STATUS_SUCCESS;
    }

    // The PMIC must be the RK806 the rails belong to.
    UCHAR name = 0, ver = 0;
    status = Rk806Read(ctx, CF_RK806_CHIP_NAME, &name);
    if (NT_SUCCESS(status)) {
        status = Rk806Read(ctx, CF_RK806_CHIP_VER, &ver);
    }
    CfTrace(ctx, L"PmicId", ((ULONG)name << 8) | ver);
    if (!NT_SUCCESS(status) || ((((ULONG)name << 8) | ver) & 0xFFF0) != 0x8060) {
        CfStage(ctx, L"RK806 not found on I2C1 0x23", NT_SUCCESS(status) ? STATUS_DEVICE_DOES_NOT_EXIST : status);
        return STATUS_SUCCESS;
    }
    for (int c = 0; c < CF_CLUSTERS; ++c) {
        ULONG mhz = 0;
        status = RailRead(ctx, c, &ctx->RailUv[c]);
        if (NT_SUCCESS(status)) {
            status = ClockGetMhz(ctx, c, &mhz);
        }
        if (!NT_SUCCESS(status)) {
            CfStage(ctx, c == CF_LITTLE ? L"Reading the A53 rail or clock failed" : L"Reading the A72 rail or clock failed", status);
            return STATUS_SUCCESS;
        }
        ctx->St.idx[c] = cf_idx_for_mhz(c, mhz);
        CfTrace(ctx, c == CF_LITTLE ? L"StartMhzLittle" : L"StartMhzBig", mhz);
        CfTrace(ctx, c == CF_LITTLE ? L"StartRailLittleUv" : L"StartRailBigUv", ctx->RailUv[c]);
        // Never run below the voltage the current rate needs.
        ULONG need = cf_rail_uv(&ctx->Cfg, c, ctx->St.idx[c]);
        if (ctx->RailUv[c] < need && !NT_SUCCESS(RailSet(ctx, c, need))) {
            CfStage(ctx, L"Raising a rail to the current rate's voltage failed", STATUS_IO_DEVICE_ERROR);
            return STATUS_SUCCESS;
        }
    }

    // The GPU: read its clock and rail (never written unless GpuMaxMhz is set).
    UCHAR gsel = 0;
    NTSTATUS gstatus = STATUS_UNSUCCESSFUL;
    for (int i = 0; i < 3 && !NT_SUCCESS(gstatus); ++i) {   // without it the GPU has no heat cap until the next start
        gstatus = Rk806Read(ctx, CF_RK806_BUCK5_ON_VSEL, &gsel);
    }
    ctx->GpuIdx = CF_GPU_NONE;
    ctx->GpuBootMhz = 0;
    if (NT_SUCCESS(gstatus)) {
        ctx->GpuRailUv = ctx->GpuBootRailUv = cf_uv_for_vsel(gsel);
        gstatus = ClockGetIdMhz(ctx, CF_SCMI_CLK_GPU, &ctx->GpuBootMhz);
    }
    CfTrace(ctx, L"GpuStartStatus", (ULONG)gstatus);
    CfTrace(ctx, L"GpuStartMhz", ctx->GpuBootMhz);
    CfTrace(ctx, L"GpuStartRailUv", NT_SUCCESS(gstatus) ? ctx->GpuBootRailUv : 0);
    ULONG gpuAsked = ctx->GpuWantIdx;
    if (!NT_SUCCESS(gstatus) || ctx->GpuBootMhz == 0) {
        ctx->GpuWantIdx = CF_GPU_NONE;   // cannot read it: do not write it
    }

    CfKeepPreviousLog();
    CfLog(ctx, TRUE, "vitacpufreq: A53 %u MHz %u mV, A72 %u MHz %u mV, PMIC %02x%02x, high speeds %u, max %u/%u MHz, period %u ms\r\n",
          cf_tables[0].opp[ctx->St.idx[0]].mhz, ctx->RailUv[0] / 1000, cf_tables[1].opp[ctx->St.idx[1]].mhz,
          ctx->RailUv[1] / 1000, name, ver, ctx->HighSpeeds, cf_tables[0].opp[ctx->Cfg.max_idx[0]].mhz,
          cf_tables[1].opp[ctx->Cfg.max_idx[1]].mhz, ctx->PeriodMs);
    CfLog(ctx, FALSE, "GPU at start: %u MHz, rail %u mV (status 0x%08x); GpuMaxMhz %u, scaling %u from %u MHz; work floors %u / %u MHz\r\n", ctx->GpuBootMhz,
          ctx->GpuRailUv / 1000, gstatus, gpuAsked == CF_GPU_NONE ? 0 : cf_gpu_table.opp[gpuAsked].mhz, ctx->GpuScale,
          cf_gpu_table.opp[ctx->GpuMinIdx].mhz, ctx->Cfg.flat_mhz, ctx->GpuFlatMhz);
    {
        UCHAR ddrSel = 0;
        NTSTATUS dstatus = Rk806Read(ctx, CF_RK806_BUCK10_ON_VSEL, &ddrSel);
        CfLog(ctx, FALSE, "RAM controller rail (BUCK10): %u uV (selector 0x%02x, status 0x%08x)\r\n",
              NT_SUCCESS(dstatus) ? cf_uv_for_vsel(ddrSel) : 0, ddrSel, dstatus);
    }
    CfLog(ctx, FALSE, "voltage levels: CPU %u (now %u), GPU %u (now %u)\r\n", ctx->VoltageCpu, ctx->Cfg.uv_level,
          ctx->VoltageGpu, ctx->GpuUvLevel);
    if (ctx->GpuBusyObject == NULL) {
        UNICODE_STRING cbName = RTL_CONSTANT_STRING(L"\\Callback\\VitaGpuBusy");
        OBJECT_ATTRIBUTES oa;
        // OBJ_PERMANENT: without it the name goes with ExCreateCallback's own handle and the
        // Mali driver makes a second object (1.0.0.8 never got an answer).
        InitializeObjectAttributes(&oa, &cbName, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
        NTSTATUS cb = ExCreateCallback(&ctx->GpuBusyObject, &oa, TRUE, TRUE);
        if (!NT_SUCCESS(cb)) {
            ctx->GpuBusyObject = NULL;
        }
        CfTrace(ctx, L"GpuBusyCallback", (ULONG)cb);
    }
    WdfWaitLockAcquire(ctx->Lock, NULL);
    ctx->Faults = 0;
    RtlZeroMemory(ctx->ClusterFaults, sizeof(ctx->ClusterFaults));
    ctx->HaveLast = FALSE;
    ctx->Running = TRUE;
    ctx->CpuStopped = FALSE;
    ctx->GpuFaults = ctx->GpuWaitMs = 0;
    ctx->Parked = FALSE;
    ctx->ParkHot = FALSE;
    ctx->BlindReads = 0;
    ctx->Cfg.blind = false;
    ctx->GpuCapIdx = ctx->GpuWantIdx;
    ctx->GpuCapSecs = 0;
    ctx->GpuBusyHave = FALSE;
    ctx->GpuTicksMs = 0;
    ctx->GpuScaleState.down_count = 0;
    GpuGo(ctx, ctx->GpuWantIdx);
    WdfTimerStart(ctx->Timer, WDF_REL_TIMEOUT_IN_MS(ctx->PeriodMs));
    WdfWaitLockRelease(ctx->Lock);
    if (ctx->ParkEnabled && ctx->DisplayNotify == NULL) {
        (void)PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(Device), &CfDisplayGuid,
                                             CfDisplayState, ctx, &ctx->DisplayNotify);
    }
    CfStage(ctx, L"Running", STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

NTSTATUS CfD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Target)
{
    PCF_CONTEXT ctx = CfGetContext(Device);
    UNREFERENCED_PARAMETER(Target);
    if (ctx->DisplayNotify != NULL) {
        (void)PoUnregisterPowerSettingCallback(ctx->DisplayNotify);   // waits for a running callback
        ctx->DisplayNotify = NULL;
    }
    WdfWaitLockAcquire(ctx->Lock, NULL);
    BOOLEAN was = ctx->Running;
    ctx->Running = FALSE;
    WdfWaitLockRelease(ctx->Lock);
    WdfTimerStop(ctx->Timer, TRUE);
    if (was && ctx->GpuIdx != CF_GPU_NONE) {
        // The GPU back to how it was found: rail up first, then the clock, then the rail down.
        // The firmware's nearest rate to what was found, and never under the Mali driver's usual 700.
        ULONG back = cf_gpu_handback_mhz(ctx->GpuBootMhz);
        NTSTATUS gs = STATUS_SUCCESS;
        if (ctx->GpuRailUv < ctx->GpuBootRailUv) {
            gs = RailSetReg(ctx, CF_RK806_BUCK5_ON_VSEL, &ctx->GpuRailUv, ctx->GpuBootRailUv);
        }
        if (NT_SUCCESS(gs)) {
            gs = ClockSetIdMhz(ctx, CF_SCMI_CLK_GPU, back);
        }
        if (NT_SUCCESS(gs) && ctx->GpuRailUv > ctx->GpuBootRailUv) {
            gs = RailSetReg(ctx, CF_RK806_BUCK5_ON_VSEL, &ctx->GpuRailUv, ctx->GpuBootRailUv);
        }
        ctx->GpuIdx = CF_GPU_NONE;
        CfLog(ctx, FALSE, "stopping: GPU back to %u MHz, rail %u mV (status 0x%08x)\r\n", back,
              ctx->GpuRailUv / 1000, gs);
    }
    if (ctx->GpuBusyObject != NULL) {
        ObDereferenceObject(ctx->GpuBusyObject);
        ctx->GpuBusyObject = NULL;
    }
    if (was) {
        GoSafe(ctx);
        LogResidency(ctx);
        CfLog(ctx, FALSE, "stopping: both clusters to 1200 MHz, rails %u/%u mV\r\n",
              ctx->RailUv[0] / 1000, ctx->RailUv[1] / 1000);
        CfStage(ctx, L"Stopped (D0 exit); at 1200 MHz", STATUS_SUCCESS);
    }
    return STATUS_SUCCESS;
}

// IOCTL_VITACPUFREQ_STATUS: what the governor is doing now. IOCTL_VITACPUFREQ_SET_GPU_PIN (1.0.0.18): hold the GPU at its max.
static VOID CfIoControl(WDFQUEUE Queue, WDFREQUEST Request, size_t OutLength, size_t InLength, ULONG Code)
{
    PCF_CONTEXT ctx = CfGetContext(WdfIoQueueGetDevice(Queue));
    struct vitacpufreq_status *s;
    UNREFERENCED_PARAMETER(OutLength);
    UNREFERENCED_PARAMETER(InLength);
    if (Code == IOCTL_VITACPUFREQ_SET_GPU_PIN) {
        ULONG *pin = NULL;
        NTSTATUS pstatus = WdfRequestRetrieveInputBuffer(Request, sizeof(ULONG), (PVOID *)&pin, NULL);
        if (NT_SUCCESS(pstatus)) {
            WdfWaitLockAcquire(ctx->Lock, NULL);
            BOOLEAN was = ctx->GpuPin;
            ctx->GpuPin = *pin != 0;
            ctx->Cfg.pin_max = ctx->GpuPin && ctx->CpuPin;
            ctx->GpuScaleState.down_count = 0;
            WdfWaitLockRelease(ctx->Lock);
            if (was != ctx->GpuPin) {
                CfLog(ctx, FALSE, "%s %s\r\n", ctx->CpuPin ? "CPU and GPU" : "GPU",
                      ctx->GpuPin ? "held at the max (Best performance)" : "follow the load again");
            }
        }
        WdfRequestComplete(Request, pstatus);
        return;
    }
    if (Code == IOCTL_VITACPUFREQ_SET_ECO) {
        ULONG *eco = NULL;
        NTSTATUS estatus = WdfRequestRetrieveInputBuffer(Request, sizeof(ULONG), (PVOID *)&eco, NULL);
        if (NT_SUCCESS(estatus)) {
            WdfWaitLockAcquire(ctx->Lock, NULL);
            BOOLEAN was = ctx->Eco;
            ctx->Eco = *eco != 0;
            ctx->Cfg.eco = ctx->Eco;
            WdfWaitLockRelease(ctx->Lock);
            if (was != ctx->Eco) {
                CfLog(ctx, FALSE, "CPU %s\r\n", ctx->Eco ? "at the efficient speed unless the load lasts (Best efficiency)" : "back to the usual scaling");
            }
        }
        WdfRequestComplete(Request, estatus);
        return;
    }
    if (Code != IOCTL_VITACPUFREQ_STATUS) {
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }
    size_t room = 0;
    NTSTATUS status = WdfRequestRetrieveOutputBuffer(Request, VITACPUFREQ_STATUS_V1_SIZE, (PVOID *)&s, &room);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }
    size_t size = room < sizeof(*s) ? VITACPUFREQ_STATUS_V1_SIZE : sizeof(*s);   // 1.0.0.11 callers ask for the first part only
    RtlZeroMemory(s, size);
    s->size = (unsigned int)size;
    WdfWaitLockAcquire(ctx->Lock, NULL);
    s->running = ctx->Running && !ctx->CpuStopped;
    for (int c = 0; c < CF_CLUSTERS; ++c) {
        s->cpu_mhz[c] = cf_tables[c].opp[ctx->St.idx[c]].mhz;
        s->cpu_load[c] = ctx->StatLoad[c];
        s->cpu_rail_mv[c] = ctx->RailUv[c] / 1000;
    }
    s->temp_c = ctx->TempDk ? ((LONG)ctx->TempDk - 2732) / 10 : -273;
    if (ctx->GpuWantIdx != CF_GPU_NONE && ctx->GpuIdx != CF_GPU_NONE) {
        s->gpu_mhz = cf_gpu_table.opp[ctx->GpuIdx].mhz;
        s->gpu_cap_mhz = cf_gpu_table.opp[GpuCap(ctx)].mhz;
    }
    s->gpu_rail_mv = ctx->GpuRailUv / 1000;
    s->gpu_busy = ctx->StatBusy;
    if (size == sizeof(*s)) {
        s->zone_count = ctx->ZoneCount;
        for (ULONG i = 0; i < CF_ZONES; ++i) {
            s->zone_c[i] = i < ctx->ZoneCount && ctx->Zone[i] ? ((LONG)ctx->Zone[i] - 2732) / 10 : -273;
        }
        s->gpu_sensor = ctx->GpuSensor;
        s->level[0] = ctx->St.thermal_level[0];
        s->level[1] = ctx->St.thermal_level[1];
        s->level[2] = ctx->St.gpu_level;
    }
    WdfWaitLockRelease(ctx->Lock);
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, size);
}

NTSTATUS CfDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = CfPrepareHardware;
    pnp.EvtDeviceReleaseHardware = CfReleaseHardware;
    pnp.EvtDeviceD0Entry = CfD0Entry;
    pnp.EvtDeviceD0Exit = CfD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, CF_CONTEXT);
    WDFDEVICE device;
    NTSTATUS status = WdfDeviceCreate(&DeviceInit, &attributes, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    PCF_CONTEXT ctx = CfGetContext(device);
    ctx->Device = device;

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    status = WdfWaitLockCreate(&attributes, &ctx->Lock);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    // The status for VitaControl. A failure here only loses the read-out.
    WDF_IO_QUEUE_CONFIG queue;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchParallel);
    queue.EvtIoDeviceControl = CfIoControl;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    if (NT_SUCCESS(WdfIoQueueCreate(device, &queue, &attributes, WDF_NO_HANDLE))) {
        (void)WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_VITACPUFREQ, NULL);
    }
    ctx->StatBusy = VITACPUFREQ_UNKNOWN;
    WDF_TIMER_CONFIG timer;
    WDF_TIMER_CONFIG_INIT(&timer, CfTick);
    timer.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    return WdfTimerCreate(&timer, &attributes, &ctx->Timer);
}

static VOID CfDriverUnload(WDFDRIVER Driver)
{
    UNREFERENCED_PARAMETER(Driver);
    LocksStop();
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, CfDeviceAdd);
    config.EvtDriverUnload = CfDriverUnload;
    NTSTATUS status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
    if (NT_SUCCESS(status)) {
        WDFKEY key = NULL;
        (void)WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key);
        if (CfParam(key, L"EventLocks", 1, 0, 1)) {
            LocksStart();
        }
        if (key) {
            WdfRegistryClose(key);
        }
    }
    return status;
}
