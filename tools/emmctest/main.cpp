/*
 * emmctest - how dwcsdhc takes an eMMC to HS200 and HS400 and back, with the driver's
 * own functions (run.sh takes them out of dwcsdhc.cpp), an RK3588 controller
 * and a card made of registers and a clock, and the calls sdport makes.
 *
 *   emmctest     exit 0 if every check passes
 *
 * After any failure the controller must have the same register values as
 * after a start that never tried HS200. The card counts every command that
 * could change what it stores.
 *
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <initializer_list>

typedef void VOID, *PVOID, *HANDLE;
typedef uint8_t UCHAR, BOOLEAN, *PUCHAR;
typedef uint16_t USHORT;
typedef uint32_t ULONG, *PULONG;
typedef int32_t LONG, NTSTATUS, *PLONG;
typedef int64_t LONGLONG;
typedef uint64_t ULONGLONG;
typedef size_t SIZE_T;
typedef wchar_t WCHAR;
typedef const WCHAR *PCWSTR;
typedef union { LONGLONG QuadPart; } PHYSICAL_ADDRESS;

#define TRUE 1
#define FALSE 0
#define MAXULONG 0xffffffffu
#define _In_
#define _In_opt_
#define _In_z_
#define _In_opt_z_
#define _Out_
#define _Out_opt_
#define _Inout_
#define _Out_writes_(x)
#define _IRQL_requires_max_(x)
#define ARRAYSIZE(a) (sizeof(a) / sizeof((a)[0]))
#define CONTAINING_RECORD(p, t, f) ((t *)((char *)(p) - offsetof(t, f)))
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define NT_SUCCESS(s) ((s) >= 0)
#define NT_ASSERT(x) ((void)0)
#define NT_ASSERTMSG(m, x) ((void)0)
#define ST(x) ((NTSTATUS)(x))
#define STATUS_SUCCESS ST(0)
#define STATUS_PENDING ST(0x103)
#define STATUS_MORE_PROCESSING_REQUIRED ST(0xC0000016)
#define STATUS_INVALID_PARAMETER ST(0xC000000D)
#define STATUS_DATA_ERROR ST(0xC000003E)
#define STATUS_CRC_ERROR ST(0xC000003F)
#define STATUS_IO_TIMEOUT ST(0xC00000B5)
#define STATUS_NOT_SUPPORTED ST(0xC00000BB)
#define STATUS_IO_DEVICE_ERROR ST(0xC0000185)
#define STATUS_DEVICE_DATA_ERROR ST(0xC000009C)
#define STATUS_DEVICE_PROTOCOL_ERROR ST(0xC0000186)
#define STATUS_DEVICE_POWER_FAILURE ST(0xC000009E)
#define PASSIVE_LEVEL 0

/* the part of sdport.h these functions use */
typedef enum { SdResetTypeUndefined, SdResetTypeAll, SdResetTypeCmd, SdResetTypeDat } SDPORT_RESET_TYPE;
typedef enum { SdBusSpeedNormal, SdBusSpeedHigh, SdBusSpeedSDR12, SdBusSpeedSDR25, SdBusSpeedSDR50,
               SdBusSpeedDDR50, SdBusSpeedSDR104, SdBusSpeedHS200, SdBusSpeedHS400 } SDPORT_BUS_SPEED;
enum { SdCommandClassStandard, SdCommandClassApp };
enum { SdCommandTypeUndefined, SdCommandTypeSuspend, SdCommandTypeResume, SdCommandTypeAbort };
enum { SdTransferTypeUndefined, SdTransferTypeNone, SdTransferTypeSingleBlock, SdTransferTypeMultiBlock };
enum { SdTransferDirectionUndefined, SdTransferDirectionRead, SdTransferDirectionWrite };
enum { SdTransferMethodUndefined, SdTransferMethodPio, SdTransferMethodSgDma };
enum { SdResponseTypeNone, SdResponseTypeR1, SdResponseTypeR1B, SdResponseTypeR2, SdResponseTypeR3,
       SdResponseTypeR4, SdResponseTypeR5, SdResponseTypeR5B, SdResponseTypeR6 };
typedef struct {
    ULONG Index, Argument, Class, Type, TransferType, TransferDirection, TransferMethod, ResponseType;
    ULONG BlockSize, BlockCount;
} SDPORT_COMMAND, *PSDPORT_COMMAND;
typedef struct { SDPORT_COMMAND Command; ULONG RequiredEvents; NTSTATUS Status; } SDPORT_REQUEST, *PSDPORT_REQUEST;
typedef struct { struct { ULONG ScatterGatherDma, Address64Bit; } Supported; } SDPORT_CAPABILITIES;
typedef int SDHC_SPEED_MODE;
enum { SdhcSpeedModeSDR104 = 7 };
typedef struct { int unused; } SD_HOST_CONTROLLER_REGISTERS, *PSD_HOST_CONTROLLER_REGISTERS;

/* registry and work items: what the driver writes to Parameters\State */
typedef struct { PCWSTR Buffer; } UNICODE_STRING;
typedef struct { int unused; } OBJECT_ATTRIBUTES;
struct IO_WORKITEM_ { int used; };
typedef struct IO_WORKITEM_ *PIO_WORKITEM;
typedef void IO_WORKITEM_ROUTINE_EX(PVOID, PVOID, PIO_WORKITEM);
typedef struct { int unused; } *PDEVICE_OBJECT;
enum { REG_SZ = 1, REG_DWORD = 4, OBJ_CASE_INSENSITIVE = 0, OBJ_KERNEL_HANDLE = 0, KEY_CREATE_SUB_KEY,
       KEY_SET_VALUE, REG_OPTION_VOLATILE, DelayedWorkQueue };
#define RtlInitUnicodeString(u, s) ((u)->Buffer = (s))
#define InitializeObjectAttributes(...) ((void)0)
#define ZwOpenKey(k, ...) (*(k) = (HANDLE)1, STATUS_SUCCESS)
#define ZwCreateKey(k, ...) (*(k) = (HANDLE)2, STATUS_SUCCESS)
#define ZwClose(k) ((void)0)

static struct { WCHAR name[24]; WCHAR text[64]; ULONG value; } reg[16];
static int regs;
static NTSTATUS ZwSetValueKey(HANDLE, UNICODE_STRING *name, int, int type, PVOID data, ULONG)
{
    int i;

    for (i = 0; i < regs && wcscmp(reg[i].name, name->Buffer); i++) { }
    regs = i == regs ? regs + 1 : regs;
    wcscpy(reg[i].name, name->Buffer);
    if (type == REG_SZ) wcscpy(reg[i].text, (PCWSTR)data);
    else memcpy(&reg[i].value, data, 4);
    return STATUS_SUCCESS;
}
static int stateIs(PCWSTR name, PCWSTR text)
{
    for (int i = 0; i < regs; i++) if (!wcscmp(reg[i].name, name)) return !wcscmp(reg[i].text, text);
    return 0;
}
static ULONG state(PCWSTR name)
{
    for (int i = 0; i < regs; i++) if (!wcscmp(reg[i].name, name)) return reg[i].value;
    return MAXULONG;
}

static struct IO_WORKITEM_ item;
static IO_WORKITEM_ROUTINE_EX *queued;
static PIO_WORKITEM IoAllocateWorkItem(PDEVICE_OBJECT) { return &item; }
static void IoFreeWorkItem(PIO_WORKITEM) { }
static void IoQueueWorkItemEx(PIO_WORKITEM, IO_WORKITEM_ROUTINE_EX *f, int, PVOID) { queued = f; }

#define InterlockedExchange(p, v) __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST)
#define InterlockedAnd(p, v) __atomic_fetch_and(p, v, __ATOMIC_SEQ_CST)
#define InterlockedCompareExchange(p, v, c) __sync_val_compare_and_swap(p, c, v)
#define InterlockedExchangePointer(p, v) __atomic_exchange_n(p, (void *)(v), __ATOMIC_SEQ_CST)
#define RtlZeroMemory(p, n) memset(p, 0, n)
static SIZE_T RtlCompareMemory(const void *a, const void *b, SIZE_T n)
{
    SIZE_T i;
    for (i = 0; i < n && ((PUCHAR)a)[i] == ((PUCHAR)b)[i]; i++) { }
    return i;
}
static NTSTATUS RtlStringCchPrintfW(WCHAR *out, SIZE_T n, PCWSTR f, ...)
{
    WCHAR g[128];
    va_list v;
    int i = 0;

    for (; *f; f++) if (!(f[0] == L'w' && f[1] == L's' && f[-1] == L'%')) g[i++] = *f; else { g[i++] = L'l'; }
    g[i] = 0;
    va_start(v, f);
    i = vswprintf(out, n, g, v);
    va_end(v);
    return i < 0 ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS;
}

#include "header.inc"
#include "rk_emmc_soc.h"

static struct { struct { PDEVICE_OBJECT DeviceObject; } ConfigurationInfo; } miniport = { { (PDEVICE_OBJECT)&item } };
typedef struct { __typeof__(miniport) *Miniport; SDHC_EXTENSION PrivateExtension; } SDPORT_SLOT_EXTENSION,
    *PSDPORT_SLOT_EXTENSION;

static WCHAR logged[8][128];
static int logs;
static void RkSocLogRefusal(PVOID, NTSTATUS, PCWSTR text) { wcscpy(logged[logs++ % 8], text); }

static int failures;
static const char *name;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL %s, line %d: ", name, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- the controller and the card ---- */
static struct {
    int noDll, unstable, noWindow, noTuneData, switchError, refuseBack, noStrobe, hs200Reads, badSector, deadLines;
    int noHs200;
    int crcAfter;       /* data reads that go well in HS200 before all fail; -1: all of them */
    int once;           /* this many reads fail in HS200, then no more */
    int noDll400, unstable400, refuse400, refuseStrobe, crcAfter400, hs400Reads, once400, badSector400;     /* in HS400 only */
} fault;
static UCHAR r[0x1000];
static ULONG cru;
static ULONGLONG now;           /* microseconds */
static struct { int timing, width, dirty, state, switchBit; } card;
static ULONG tuneSteps, port, forbidden, sent[64];

static ULONG rd(ULONG a, int n) { ULONG v = 0; memcpy(&v, r + a, n); return v; }
static void wr(ULONG a, ULONG v, int n) { memcpy(r + a, &v, n); }
static ULONG hz(void) { return RkEmmcClockHz(&RkEmmcSocTable[2], cru); }
static int hostMode(void) { return rd(SDHC_HOST_CONTROL2, 2) & 7; }

/* whether an answer or a block gets through as the controller and the card are set */
static int signal(int data)
{
    ULONG f = hz();
    int dll = (rd(DWCMSHC_EMMC_DLL_CTRL, 4) & 1) && (rd(DWCMSHC_EMMC_DLL_TXCLK, 4) >> 24);

    if (!(rd(SDHC_CLOCK_CONTROL, 2) & SDHC_CC_CLOCK_ENABLE) || fault.deadLines) return 0;
    if (f <= 400000) return hostMode() == 0 && (!data || card.width == 2);
    if (card.timing < 2) return f <= 52000000 && hostMode() == 0 && !dll && (!data || card.width == 2);
    if (card.timing == 2) return f > 190000000 && f <= 200000000 && hostMode() == SDHC_HC2_SDR104 && dll &&
        (rd(DWCMSHC_EMMC_DLL_TXCLK, 4) & 0x1f) == 0x10 && !(rd(DWCMSHC_EMMC_CONTROL, 4) & DWCMSHC_ENHANCED_STROBE) &&
        (!data || (rd(SDHC_HOST_CONTROL2, 2) & SDHC_HC2_SELECT_SAMPLING_CLOCK));
    return !fault.noStrobe && f > 190000000 && hostMode() == SDHC_HC2_DWC_HS400 && dll && card.width == 6 &&
        (rd(DWCMSHC_EMMC_CONTROL, 4) & DWCMSHC_ENHANCED_STROBE) && rd(DWCMSHC_EMMC_DLL_CMDOUT, 4);
}

static UCHAR ext[512];
static void raise(ULONG events, ULONG errors)
{
    wr(SDHC_ERROR_STATUS, rd(SDHC_ERROR_STATUS, 2) | errors, 2);
    wr(SDHC_INTERRUPT_STATUS, rd(SDHC_INTERRUPT_STATUS, 2) | events | (errors ? SDHC_IS_ERROR_INTERRUPT : 0), 2);
}

static void command(USHORT c)
{
    int index = c >> 8;
    ULONG arg = rd(SDHC_ARGUMENT, 4), status;

    sent[index & 63]++;
    if (index == 24 || index == 25 || index == 26 || index == 27 || index == 28 || index == 29 || index == 30 ||
        index == 35 || index == 36 || index == 38 || index == 42 || index == 56) forbidden++;
    if (index == 6 && (arg >> 24) != 3) forbidden++;
    if (index == 6 && ((arg >> 16) & 0xff) != 183 && ((arg >> 16) & 0xff) != 185) forbidden++;

    if (index == 21) {
        ULONG h = rd(SDHC_HOST_CONTROL2, 2);

        if (fault.noTuneData || card.timing != 2 || !(h & SDHC_HC2_EXECUTE_TUNING)) return;
        raise(SDHC_IS_BUFFER_READ_READY, 0);
        if (++tuneSteps == 40) {
            tuneSteps = 0;
            h &= ~SDHC_HC2_EXECUTE_TUNING;
            if (!fault.noWindow) { h |= SDHC_HC2_SELECT_SAMPLING_CLOCK; wr(DWCMSHC_EMMC_AT_STAT, 0x00482038, 4); }
            wr(SDHC_HOST_CONTROL2, h, 2);
        }
        return;
    }
    if (!signal(0)) { raise(0, SDHC_ES_CMD_TIMEOUT); return; }

    status = (4u << 9) | 0x100 | (card.switchBit ? 0x80 : 0);
    switch (index) {
    case 13:
        card.switchBit = 0;
        break;
    case 6: {
        int byte = (arg >> 16) & 0xff, v = (arg >> 8) & 0xff;

        if (byte == 185 && v == 2 && (fault.switchError || fault.noHs200)) card.switchBit = 1;
        else if (byte == 185 && v == 1 && card.timing > 1 && fault.refuseBack) { fault.refuseBack--; card.switchBit = 1; }
        else if (byte == 185 && v == 3 && fault.refuse400) card.switchBit = 1;
        else if (byte == 183 && v == 0x86 && fault.refuseStrobe) card.switchBit = 1;
        else if (byte == 185) card.timing = v;
        else card.width = v & 0x86 ? ((v & 0x80) ? 6 : 2) : v;
        break;
    }
    case 8: case 17: case 18: {
        int bad = !signal(1);

        if (card.timing == 2 && hz() > 100000000) {
            fault.hs200Reads++;
            if (fault.crcAfter >= 0 && fault.hs200Reads > fault.crcAfter) bad = 1;
            if (fault.once > 0) { fault.once--; bad = 1; }
            if (index != 8 && fault.badSector && arg == (ULONG)fault.badSector) bad = 1;
        }
        if (card.timing == 3) {
            fault.hs400Reads++;
            if (fault.crcAfter400 >= 0 && fault.hs400Reads > fault.crcAfter400) bad = 1;
            if (fault.once400 > 0) { fault.once400--; bad = 1; }
            if (index != 8 && fault.badSector400 && arg == (ULONG)fault.badSector400) bad = 1;
        }
        wr(SDHC_RESPONSE, status, 4);
        if (bad) { raise(SDHC_IS_CMD_COMPLETE, SDHC_ES_DATA_CRC_ERROR); return; }
        ext[185] = (UCHAR)card.timing;
        port = 0;
        raise(SDHC_IS_CMD_COMPLETE | SDHC_IS_BUFFER_READ_READY | SDHC_IS_TRANSFER_COMPLETE, 0);
        return;
    }
    }
    wr(SDHC_RESPONSE, status, 4);
    raise(SDHC_IS_CMD_COMPLETE | SDHC_IS_TRANSFER_COMPLETE, 0);
}

static void write(ULONG a, ULONG v, int n)
{
    if (a == SDHC_INTERRUPT_STATUS || a == SDHC_ERROR_STATUS) {
        wr(a, rd(a, n) & ~v, n);
        if (a == SDHC_ERROR_STATUS && !rd(a, 2)) r[SDHC_INTERRUPT_STATUS + 1] &= 0x7f;
        return;
    }
    if (a == SDHC_RESET) {
        if (v & SDHC_RESET_ALL) {
            UCHAR keep[4];

            memcpy(keep, r + SDHC_CAPABILITIES, 4);
            memset(r, 0, 0x100);
            memcpy(r + SDHC_CAPABILITIES, keep, 4);
            r[DWCMSHC_EMMC_CONTROL] &= ~DWCMSHC_CARD_IS_EMMC;
        }
        wr(DWCMSHC_EMMC_MISC_CON, 0, 4);
        return;
    }
    wr(a, v, n);
    if (a == SDHC_CLOCK_CONTROL && (v & SDHC_CC_INTERNAL_CLOCK_ENABLE) && !(fault.unstable && hz() > 100000000) &&
        !(fault.unstable400 && card.timing == 3 && hz() > 100000000))
        r[a] |= SDHC_CC_CLOCK_STABLE;
    else if (a == SDHC_CLOCK_CONTROL) r[a] &= ~SDHC_CC_CLOCK_STABLE;
    if (a == DWCMSHC_EMMC_DLL_CTRL) wr(DWCMSHC_EMMC_DLL_STATUS0, (v & 1) ? (fault.noDll || (fault.noDll400 && card.timing == 3) ? 0x200 : 0x128) : 0, 4);
    if (a == SDHC_COMMAND) command((USHORT)v);
}

static ULONG read(ULONG a, int n)
{
    if (a == SDHC_DATA_PORT) { ULONG v; memcpy(&v, ext + port, 4); port = (port + 4) % 512; return v; }
    return rd(a, n);
}

#define SdhcReadRegisterUlong(e, a) read(a, 4)
#define SdhcReadRegisterUshort(e, a) ((USHORT)read(a, 2))
#define SdhcReadRegisterUchar(e, a) ((UCHAR)read(a, 1))
#define SdhcWriteRegisterUlong(e, a, v) write(a, v, 4)
#define SdhcWriteRegisterUshort(e, a, v) write(a, v, 2)
#define SdhcWriteRegisterUchar(e, a, v) write(a, v, 1)
static void WRITE_REGISTER_ULONG(volatile ULONG *p, ULONG v)
{
    CHECK(!(rd(SDHC_CLOCK_CONTROL, 2) & SDHC_CC_CLOCK_ENABLE), "the clock changed while the card got it");
    *p = (*p & ~(v >> 16)) | (v & 0xffff);
}
#define READ_REGISTER_ULONG(p) (*(p))
#define KeStallExecutionProcessor(us) (now += (us))
#define SdPortWait(us) (now += (us))
#define KeQueryInterruptTime() (now += 1, now * 10)
#define KeGetCurrentIrql() PASSIVE_LEVEL

static NTSTATUS SdhcBuildTransfer(PSDHC_EXTENSION, PSDPORT_REQUEST) { return STATUS_SUCCESS; }
static USHORT SdhcGetHwUhsMode(SDPORT_BUS_SPEED) { return 0; }
static NTSTATUS SdhcSetUhsMode(PSDHC_EXTENSION, USHORT) { return STATUS_SUCCESS; }
static NTSTATUS SdhcSetHighSpeed(PSDHC_EXTENSION, BOOLEAN);
static NTSTATUS SdhcSetClock(PSDHC_EXTENSION, ULONG);
static NTSTATUS SdhcHs200Fallback(PSDHC_EXTENSION, PCWSTR);
static NTSTATUS SdhcHs200Start(PSDHC_EXTENSION, ULONG);
static NTSTATUS SdhcHs200Tune(PSDHC_EXTENSION);
static NTSTATUS SdhcHs400Enter(PSDHC_EXTENSION);
static BOOLEAN SdhcHs200Retune(PSDHC_EXTENSION);
static void SdhcHs200Leave(PSDHC_EXTENSION);
static int completed;
static NTSTATUS result;
static void SdhcCompleteRequest(PSDHC_EXTENSION e, PSDPORT_REQUEST, NTSTATUS s)
{
    e->OutstandingRequest = NULL;
    completed = 1;
    result = s;
}
#define static
#include "functions.inc"
#undef static

/* ---- sdport ---- */
static SDPORT_SLOT_EXTENSION slot;
#define E (&slot.PrivateExtension)

static NTSTATUS request(ULONG index, ULONG arg, int data, int busy)
{
    SDPORT_REQUEST q = {};

    q.Command.Index = index;
    q.Command.Argument = arg;
    q.Command.ResponseType = busy ? SdResponseTypeR1B : SdResponseTypeR1;
    q.Command.TransferType = data ? SdTransferTypeMultiBlock : SdTransferTypeNone;
    q.Command.TransferDirection = SdTransferDirectionRead;
    q.Command.TransferMethod = data ? SdTransferMethodSgDma : SdTransferMethodUndefined;
    write(SDHC_ERROR_STATUS, 0xffff, 2);
    write(SDHC_INTERRUPT_STATUS, 0x7fff, 2);
    completed = 0;
    E->OutstandingRequest = &q;
    SdhcSendCommand(E, &q);
    E->CurrentEvents = rd(SDHC_INTERRUPT_STATUS, 2) & 0x7fff;
    E->CurrentEvents |= rd(SDHC_ERROR_STATUS, 2) << 16;
    SdhcProcessRecordedEvents(E, &q);
    CHECK(completed, "CMD%u does not end", index);
    if (!completed || !NT_SUCCESS(result)) {
        SdhcResetHost(E, SdResetTypeCmd);
        SdhcResetHost(E, SdResetTypeDat);
        return completed ? result : STATUS_IO_TIMEOUT;
    }
    return result;
}

/* the disk driver: a request is sent up to five times */
static int disk(ULONG sector)
{
    for (int i = 0; i < 5; i++) if (NT_SUCCESS(request(18, sector, 1, 0))) return i;
    return -1;
}

static void fresh(const char *test, int hs400 = 0)
{
    name = test;
    s_Hs200Parameter = s_Hs200Failed = s_Hs200Retuning = s_NoFastEmmc = FALSE;
    s_NoHs400 = !hs400;
    s_Hs400Failed = s_Hs400Error = s_Hs400Again = s_Hs200Again = FALSE;
    s_Hs200Retunes = s_Hs400Errors = s_TuningBlocks = 0;
    s_Hs200LastSector = MAXULONG;
    s_StateQueued = 0;
    s_BoardMode = RkEmmcBoardHs400OrHs200;
    memset(&fault, 0, sizeof(fault));
    fault.crcAfter = fault.crcAfter400 = -1;
    memset(r, 0, sizeof(r));
    wr(DWCMSHC_EMMC_CONTROL, DWCMSHC_EMMC_RST_N | DWCMSHC_CARD_IS_EMMC, 4);
    memset(sent, 0, sizeof(sent));
    memset(ext, 0, sizeof(ext));
    for (int i = 192; i < 256; i++) ext[i] = (UCHAR)(i * 7);
    ext[184] = 1;
    ext[196] = 0x57;
    cru = 0x8000;
    now = tuneSteps = forbidden = 0;
    regs = logs = 0;
    queued = NULL;
    memset(&slot, 0, sizeof(slot));
    slot.Miniport = &miniport;
    E->RkEmmc = &RkEmmcSocTable[2];
    E->CruClkSel = &cru;
    E->Capabilities.Supported.ScatterGatherDma = E->Capabilities.Supported.Address64Bit = 1;
}

/* sdport's power up; hs200 is what the capabilities offer */
static NTSTATUS powerUp(int hs200)
{
    NTSTATUS s;

    memset(&card, 0, sizeof(card));
    card.width = 2;
    if (fault.noHs200) ext[196] = 0x07;
    E->Hs200Allowed = (BOOLEAN)hs200;
    SdhcResetHost(E, SdResetTypeAll);
    s = SdhcSetClock(E, 400);
    CHECK(NT_SUCCESS(s) && hz() <= 400000, "identification clock %u", hz());
    request(7, 1u << 16, 0, 0);
    r[SDHC_HOST_CONTROL] |= SDHC_HC_DATA_WIDTH_8BIT;
    if (hs200 && (ext[196] & 0x10)) {
        request(6, 0x03B90200, 0, 1);
        SdhcSetSpeed(E, SdBusSpeedHS200);
        s = SdhcSetClock(E, 200000);
        if (NT_SUCCESS(s)) s = SdhcExecuteTuning(E);
    } else {
        request(6, 0x03B90100, 0, 1);
        SdhcSetSpeed(E, SdBusSpeedHigh);
        s = SdhcSetClock(E, 52000);
    }
    if (NT_SUCCESS(s)) s = request(16, 512, 0, 0);
    return s;
}

static void work(void) { if (queued) { IO_WORKITEM_ROUTINE_EX *f = queued; queued = NULL; f(&item, NULL, &item); } }

/* the controller as after a start that never tried HS200 */
static UCHAR today[0x1000];
static void isToday(void)
{
    static const struct { ULONG a; int n; } regsToCompare[] = {
        { SDHC_HOST_CONTROL, 1 }, { SDHC_CLOCK_CONTROL, 2 }, { SDHC_TIMEOUT_CONTROL, 1 }, { SDHC_HOST_CONTROL2, 2 },
        { DWCMSHC_HOST_CTRL3, 4 }, { DWCMSHC_EMMC_CONTROL, 4 }, { DWCMSHC_EMMC_ATCTRL, 4 },
        { DWCMSHC_EMMC_DLL_CTRL, 4 }, { DWCMSHC_EMMC_DLL_RXCLK, 4 }, { DWCMSHC_EMMC_DLL_TXCLK, 4 },
        { DWCMSHC_EMMC_DLL_STRBIN, 4 }, { DWCMSHC_EMMC_DLL_CMDOUT, 4 }, { DWCMSHC_EMMC_MISC_CON, 4 },
        { SDHC_INTERRUPT_SIGNAL_ENABLE, 2 }, { SDHC_ERROR_SIGNAL_ENABLE, 2 },
        { SDHC_INTERRUPT_STATUS_ENABLE, 2 }, { SDHC_ERROR_STATUS_ENABLE, 2 } };

    CHECK(hz() == 51724137, "clock %u", hz());
    CHECK(card.timing == 1 && card.width == 2, "card timing %d, width %d", card.timing, card.width);
    for (auto &x : regsToCompare)
        CHECK(!memcmp(r + x.a, today + x.a, x.n), "register 0x%x is 0x%x", x.a, rd(x.a, x.n));
    CHECK(disk(1000) == 0 && disk(2000) == 0, "reads at 52 MHz");
}

static void fellBack(PCWSTR reason)
{
    ULONG tuned = sent[21];

    isToday();
    work();
    CHECK(stateIs(L"Mode", L"52 MHz") && stateIs(L"Reason", reason), "Parameters\\State");
    CHECK(logs > 0 && wcsstr(logged[logs - 1], reason), "%d event log entries", logs);
    CHECK(powerUp(1) == STATUS_SUCCESS, "the next power up");
    isToday();
    CHECK(sent[21] == tuned, "tuned again in the same start");
    CHECK(now < 10000000, "took %u ms", (unsigned)(now / 1000));
}

/* in HS200 because HS400 failed, and for the rest of this start */
static void isHs200(void)
{
    ULONG switches;

    CHECK(card.timing == 2 && card.width == 2 && hz() == 198000000 && !s_Hs200Failed, "timing %d, width %d, %u Hz",
          card.timing, card.width, hz());
    CHECK(rd(DWCMSHC_EMMC_DLL_CMDOUT, 4) == 0, "delay lines of HS400");
    CHECK(disk(1000) == 0 && disk(2000) == 0, "reads in HS200");
    work();
    CHECK(stateIs(L"Mode", L"HS200") && stateIs(L"Reason", L"HS400 failed"), "Parameters\\State");
    CHECK(logs > 0, "nothing in the event log");
    switches = sent[6];
    CHECK(powerUp(1) == STATUS_SUCCESS && card.timing == 2 && sent[6] == switches + 1 && disk(5) == 0,
          "the next power up");
    CHECK(forbidden == 0, "a command that changes the card");
    CHECK(now < 10000000, "took %u ms", (unsigned)(now / 1000));
}

int main(void)
{
    fresh("no HS200 asked for");
    s_BoardMode = RkEmmcBoardPlain;
    CHECK(powerUp(0) == STATUS_SUCCESS, "power up");
    memcpy(today, r, sizeof(r));
    isToday();
    CHECK(!sent[8] && !sent[21] && sent[6] == 1, "commands of its own");

    fresh("HS200");
    CHECK(powerUp(1) == STATUS_SUCCESS, "power up");
    CHECK(card.timing == 2 && hz() == 198000000 && s_Hs200Failed == 0, "timing %d, %u Hz", card.timing, hz());
    CHECK(sent[21] == 40 && sent[8] == 33 && sent[6] == 1, "CMD21 %u, CMD8 %u, CMD6 %u", sent[21], sent[8], sent[6]);
    CHECK(rd(DWCMSHC_EMMC_DLL_TXCLK, 4) == 0x29000010 && rd(DWCMSHC_EMMC_DLL_RXCLK, 4) == 0x08000000 &&
          rd(DWCMSHC_EMMC_DLL_STRBIN, 4) == 0x09000004 && rd(DWCMSHC_EMMC_DLL_CMDOUT, 4) == 0 &&
          rd(DWCMSHC_EMMC_DLL_CTRL, 4) == 0x00050201 && rd(DWCMSHC_EMMC_ATCTRL, 4) == 0x001f0000,
          "delay lines of sdhci-of-dwcmshc.c");
    CHECK(disk(5) == 0 && logs == 0, "reads");
    work();
    CHECK(stateIs(L"Mode", L"HS200") && stateIs(L"Reason", L"") && state(L"ClockHz") == 198000000 &&
          state(L"TuningStatus") == 0x00482038 && state(L"TuningBlocks") == 40, "Parameters\\State");
    CHECK(powerUp(1) == STATUS_SUCCESS && card.timing == 2 && disk(5) == 0, "power up again");
    CHECK(forbidden == 0, "a command that changes the card");

    fresh("HS400 by default", 1);
    CHECK(powerUp(1) == STATUS_SUCCESS && card.timing == 3 && card.width == 6 && disk(5) == 0, "HS400");
    work();
    CHECK(stateIs(L"Mode", L"HS400") && stateIs(L"Reason", L"") && logs == 0, "Parameters\\State");
    CHECK(rd(DWCMSHC_EMMC_DLL_TXCLK, 4) == 0x29000009 && rd(DWCMSHC_EMMC_DLL_CMDOUT, 4) == 0x39000008 &&
          rd(DWCMSHC_EMMC_DLL_STRBIN, 4) == 0x09000004, "delay lines of sdhci-of-dwcmshc.c");
    CHECK(powerUp(1) == STATUS_SUCCESS && card.timing == 3 && disk(5) == 0, "power up again");
    CHECK(forbidden == 0, "a command that changes the card");

    fresh("another board stops at 52 MHz when HS400 fails for good", 1);
    s_BoardMode = RkEmmcBoardPlain;
    s_Hs200Parameter = TRUE;
    CHECK(powerUp(1) == STATUS_SUCCESS && card.timing == 3, "HS400");
    fault.crcAfter400 = fault.hs400Reads;
    CHECK(disk(5) > 0 && card.timing == 1 && s_Hs200Failed, "as before");

    fresh("a card without enhanced strobe", 1);
    ext[184] = 0;
    CHECK(powerUp(1) == STATUS_SUCCESS && card.timing == 2 && logs == 0 && disk(5) == 0, "HS200");
    work();
    CHECK(stateIs(L"Mode", L"HS200") && stateIs(L"Reason", L""), "Parameters\\State");

    struct { const char *name; int *flag; } no400[] = {
        { "HS400 without a strobe", &fault.noStrobe },
        { "the card refuses HS400", &fault.refuse400 },
        { "the card refuses the strobe bus", &fault.refuseStrobe },
        { "the delay line does not lock in HS400", &fault.noDll400 },
        { "the clock is not stable in HS400", &fault.unstable400 },
    };
    for (auto &c : no400) {
        fresh(c.name, 1);
        *c.flag = 1;
        CHECK(powerUp(1) == STATUS_SUCCESS, "power up");
        isHs200();
    }
    for (int n : { 0, 1, 7 }) {
        fresh("CRC errors in the first HS400 reads", 1);
        fault.crcAfter400 = n;
        CHECK(powerUp(1) == STATUS_SUCCESS, "power up");
        isHs200();
    }

    fresh("one HS400 error later on", 1);
    CHECK(powerUp(1) == STATUS_SUCCESS, "power up");
    fault.once400 = 1;
    CHECK(disk(7) == 1 && card.timing == 3 && s_Hs200Retunes == 1 && disk(8) == 0, "still HS400");

    fresh("more than five HS400 errors", 1);
    CHECK(powerUp(1) == STATUS_SUCCESS, "power up");
    for (int i = 0; i < 6; i++) { fault.once400 = 1; CHECK(disk(100 + i) == 1, "read %d", i); }
    isHs200();

    fresh("one sector that fails in HS400 only", 1);
    CHECK(powerUp(1) == STATUS_SUCCESS, "power up");
    fault.badSector400 = 77;
    CHECK(disk(77) == 2, "read before the disk driver gives up");
    isHs200();

    fresh("all HS400 reads fail later on", 1);
    CHECK(powerUp(1) == STATUS_SUCCESS, "power up");
    fault.crcAfter400 = fault.hs400Reads;
    CHECK(disk(5) == 1, "HS200 at the first error");
    isHs200();

    fresh("HS400 and then HS200 fail later on", 1);
    CHECK(powerUp(1) == STATUS_SUCCESS, "power up");
    fault.crcAfter400 = fault.hs400Reads;
    fault.crcAfter = fault.hs200Reads;
    CHECK(disk(5) > 0, "read before the disk driver gives up");
    fellBack(L"bus error");
    CHECK(forbidden == 0, "a command that changes the card");

    fresh("HS400 fails, then no tuning window", 1);
    CHECK(powerUp(1) == STATUS_SUCCESS, "power up");
    fault.crcAfter400 = fault.hs400Reads;
    fault.noWindow = 1;
    CHECK(disk(5) > 0, "read");
    fellBack(L"HS400 and HS200 failed");

    fresh("TaishanPi 3M: HS400 or 52 MHz");
    s_BoardMode = RkEmmcBoardHs400;
    E->RkEmmc = &RkEmmcSocTable[0];
    CHECK(SdhcFastByDefault(E), "by default");
    s_Hs200Parameter = TRUE;
    CHECK(!SdhcFastByDefault(E), "asked for");

    fresh("a card without HS200");
    fault.noHs200 = 1;
    CHECK(powerUp(1) == STATUS_SUCCESS && sent[21] == 0 && !s_Hs200Failed && logs == 0, "power up");
    isToday();

    struct { const char *name; int *flag; PCWSTR reason; } cases[] = {
        { "the card refuses HS200", &fault.switchError, L"tuning failed" },
        { "the delay line does not lock", &fault.noDll, L"delay line did not lock" },
        { "the clock is not stable", &fault.unstable, L"clock not stable" },
        { "tuning without a window", &fault.noWindow, L"tuning failed" },
        { "tuning without data", &fault.noTuneData, L"tuning failed" },
    };
    for (int hs400 = 0; hs400 < 2; hs400++) for (auto &c : cases) {
        fresh(c.name, hs400);
        *c.flag = 1;
        CHECK(powerUp(1) == STATUS_SUCCESS, "power up");
        fellBack(c.reason);
        CHECK(forbidden == 0, "a command that changes the card");
    }

    for (int n : { 0, 1, 20, 32 }) {
        char text[64];

        snprintf(text, sizeof(text), "CRC errors after %d reads", n);
        fresh(text);
        fault.crcAfter = n;
        CHECK(powerUp(1) == STATUS_SUCCESS, "power up");
        fellBack(L"first reads failed");
    }

    fresh("the switch back fails twice");
    fault.noWindow = 1;
    fault.refuseBack = 2;
    CHECK(powerUp(1) == STATUS_SUCCESS, "power up");
    fellBack(L"tuning failed");

    fresh("one error later on");
    CHECK(powerUp(1) == STATUS_SUCCESS, "power up");
    fault.once = 1;
    CHECK(disk(7) == 1 && card.timing == 2 && s_Hs200Retunes == 1 && disk(8) == 0, "tuned again");
    fault.once = 1;
    CHECK(disk(9) == 1 && card.timing == 2 && s_Hs200Retunes == 2, "another sector: still HS200");
    work();
    CHECK(stateIs(L"Mode", L"HS200") && state(L"BusErrors") == 2, "Parameters\\State");

    fresh("one sector that fails in HS200 only");
    CHECK(powerUp(1) == STATUS_SUCCESS, "power up");
    fault.badSector = 77;
    CHECK(disk(77) == 2, "read before the disk driver gives up");
    fellBack(L"bus error");

    fresh("all reads fail later on");
    CHECK(powerUp(1) == STATUS_SUCCESS, "power up");
    fault.crcAfter = fault.hs200Reads;
    CHECK(disk(5) == 2, "read before the disk driver gives up");
    fellBack(L"bus error");
    CHECK(forbidden == 0, "a command that changes the card");

    fresh("a card that stops answering");
    CHECK(powerUp(1) == STATUS_SUCCESS, "power up");
    fault.deadLines = 1;
    CHECK(disk(5) < 0 && s_Hs200Failed && now < 60000000, "gave up after %u ms", (unsigned)(now / 1000));

    printf(failures ? "%d checks failed\n" : "emmctest: all checks passed\n", failures);
    return failures != 0;
}
