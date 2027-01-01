/*
 * mshcbusytest - how dwcmshc ends a write while the SD card still signals
 * busy, and a request whose interrupts come in several calls, with the
 * driver's own functions (extract.sh takes them out of dwcmshc.cpp) and a
 * card and a port driver made of a clock.
 *
 *   mshcbusytest     exit 0 if every check passes
 *
 * The port driver ends a request itself after 10 s for data and 1 s for a
 * command (sdport.sys 10.0.22621, SdhostIssueRequest), resets the host and
 * takes the request back.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <stdint.h>
#include <stdio.h>

typedef void VOID, *PVOID;
typedef uint32_t ULONG;
typedef int32_t LONG, NTSTATUS;
typedef uint64_t ULONGLONG;
typedef int64_t LONGLONG;
typedef uint8_t BOOLEAN;
typedef union { LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct { ULONG Flags; } DEVICE_OBJECT, *PDEVICE_OBJECT;
typedef struct { ULONG Id; } GUID;
typedef struct {
    ULONG MinorFunction;
    struct { struct { const GUID *InterfaceType; } QueryInterface; } Parameters;
} IO_STACK_LOCATION, *PIO_STACK_LOCATION;
typedef struct { struct { NTSTATUS Status; } IoStatus; IO_STACK_LOCATION Stack; int Completed; } IRP, *PIRP;

#define TRUE 1
#define FALSE 0
#define _In_
#define _In_opt_
#define _Inout_
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_MORE_PROCESSING_REQUIRED ((NTSTATUS)0xC0000016)
#define STATUS_IO_TIMEOUT ((NTSTATUS)0xC00000B5)
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BB)
#define DO_BUS_ENUMERATED_DEVICE 0x1000u
#define IO_NO_INCREMENT 0
#define IRP_MN_START_DEVICE 0x00
#define IRP_MN_QUERY_REMOVE_DEVICE 0x01
#define IRP_MN_REMOVE_DEVICE 0x02
#define IRP_MN_CANCEL_REMOVE_DEVICE 0x03
#define IRP_MN_QUERY_STOP_DEVICE 0x05
#define IRP_MN_QUERY_INTERFACE 0x08
#define IRP_MN_SURPRISE_REMOVAL 0x17
#define PASSIVE_LEVEL 0
#define DISPATCH_LEVEL 2
#define KernelMode 0
#define MSHC_STATUS 0x48
#define MSHC_STATUS_DATA_BUSY (1u << 9)
#define MSHC_LOG_ERROR(...) ((void)0)
#define MSHC_LOG_WARN(...) ((void)0)
#define MSHC_LOG_INFO(...) ((void)0)
#define MSHC_LOG_ENTER(...) ((void)0)
#define MSHC_LOG_EXIT(...) ((void)0)

/* sdport.h */
#define SDPORT_EVENT_CARD_RESPONSE 0x00000001u
#define SDPORT_EVENT_CARD_RW_END 0x00000002u
#define SDPORT_EVENT_DMA_COMPLETE 0x00000008u
#define SDPORT_EVENT_ERROR 0x00008000u
#define SDPORT_ERROR_CMD_TIMEOUT 0x00000001u
#define SDPORT_ERROR_DATA_TIMEOUT 0x00000010u
#define SDPORT_ERROR_DATA_CRC_ERROR 0x00000020u

typedef enum { SdTransferTypeUndefined, SdTransferTypeNone, SdTransferTypeSingleBlock, SdTransferTypeMultiBlock } SD_TT;
typedef struct { struct { SD_TT TransferType; } Command; ULONG RequiredEvents; NTSTATUS Status; } SDPORT_REQUEST, *PSDPORT_REQUEST;
typedef LONG *PLONG;
typedef struct {
    volatile LONG Shutdown, BusyWorkerActive;
    PSDPORT_REQUEST volatile SdportRequest, BusyRequest, BusyWaitRequest, LocalRequest, OutstandingRequest;
    BOOLEAN Initialized, TuningPerformed;
    ULONG CurrentEvents, CurrentErrors, DataCrcErrorsSinceLastTuning;
} MSHC_EXTENSION, *PMSHC_EXTENSION;

static MSHC_EXTENSION ext;
static SDPORT_REQUEST req;
static ULONGLONG now, busyUntil, timerAt, spun;     /* microseconds */
static int irql, ended, gone, bad;
static NTSTATUS result;

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL %s:%d: ", __func__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

static void pass(ULONGLONG us)
{
    now += us;
    if (now >= timerAt && !ended && !gone) {
        /* sdport's timer: the host is reset and the request is sdport's again */
        ext.SdportRequest = NULL;
        gone = 1;
    }
}

static ULONG MshcReadRegister(PMSHC_EXTENSION e, ULONG reg)
{
    (void)e; (void)reg;
    return now < busyUntil ? MSHC_STATUS_DATA_BUSY : 0;
}
static VOID SdPortWait(ULONG us) { spun += us; pass(us); }
static int KeGetCurrentIrql(void) { return irql; }
static ULONGLONG KeQueryInterruptTime(void) { return now * 10; }
static NTSTATUS KeDelayExecutionThread(int mode, BOOLEAN alertable, LARGE_INTEGER *t)
{
    (void)mode; (void)alertable;
    CHECK(irql == PASSIVE_LEVEL, "a sleep at IRQL %d", irql);
    pass((ULONGLONG)-t->QuadPart / 10 < 15600 ? 15600 : (ULONGLONG)-t->QuadPart / 10);
    return STATUS_SUCCESS;
}
static PVOID InterlockedExchangePointer(PVOID volatile *p, PVOID v) { PVOID o = *p; *p = v; return o; }
static PVOID InterlockedCompareExchangePointer(PVOID volatile *p, PVOID v, PVOID c)
{
    PVOID o = *p;
    if (o == c) *p = v;
    return o;
}
static LONG InterlockedDecrement(volatile LONG *p) { return --*p; }
static LONG InterlockedOr(PLONG p, LONG v) { LONG o = *p; *p |= v; return o; }
static LONG InterlockedAnd(PLONG p, LONG v) { LONG o = *p; *p &= v; return o; }
static LONG InterlockedCompareExchange(volatile LONG *p, LONG v, LONG c) { LONG o = *p; if (o == c) *p = v; return o; }
static NTSTATUS MshcConvertStandardErrorToStatus(ULONG e) { (void)e; return STATUS_IO_TIMEOUT; }

static VOID MshcCompleteRequest(PMSHC_EXTENSION e, PSDPORT_REQUEST r, NTSTATUS s)
{
    (void)e;
    if (r != &req || gone)
        bad++;              /* sdport may have given the memory to another request */
    ended++;
    result = s;
}
static VOID MshcCompleteRequestAfterBusy(PMSHC_EXTENSION, PSDPORT_REQUEST);

/* the port driver's plug and play routine */
static int passed;
static NTSTATUS portPnp(PDEVICE_OBJECT d, PIRP i) { (void)d; passed++; return i->IoStatus.Status = STATUS_SUCCESS; }
static NTSTATUS (*gSdportDispatchPnp)(PDEVICE_OBJECT, PIRP) = portPnp;
static volatile LONG gSdioController;
static const GUID MshcGuidReenumerateSelf = { 1 }, MshcGuidDeviceReset = { 2 }, otherGuid = { 3 };
static PIO_STACK_LOCATION IoGetCurrentIrpStackLocation(PIRP i) { return &i->Stack; }
static VOID IoCompleteRequest(PIRP i, int boost) { (void)boost; i->Completed++; }
#define IsEqualGUID(a, b) ((a).Id == (b).Id)

#include "functions.inc"

/* busyMs of busy after the transfer, which took dataMs of sdport's time. */
static void run(SD_TT type, ULONG dataMs, ULONG busyMs)
{
    ext = (MSHC_EXTENSION){ 0 };
    req.Command.TransferType = type;
    now = 1000000;
    timerAt = now + (type == SdTransferTypeNone ? 1000000u : 10000000u);
    now += dataMs * 1000ull;
    busyUntil = now + busyMs * 1000ull;
    spun = 0;
    ended = gone = bad = 0;
    irql = PASSIVE_LEVEL;
    ext.SdportRequest = ext.BusyRequest = &req;
    ext.BusyWorkerActive = 1;
    MshcCompleteRequestBusyWorker(NULL, &ext);
    CHECK(ext.BusyWorkerActive == 0, "the worker is still counted");
    CHECK(ext.BusyWaitRequest == NULL, "the watchdog still sees a request in the busy wait");
    CHECK(bad == 0, "a request sdport had taken back was completed (%u ms of busy)", busyMs);
    CHECK(ended + gone == 1, "ended %d times, taken back %d", ended, gone);
    CHECK(spun <= 200000, "%llu ms of spinning", (unsigned long long)spun / 1000);
}

/*
 * A read's interrupts, in the order the controller raises them, in every way
 * they can be shared out over the calls: the request ends, once, with the
 * last of them at the latest.
 */
static void interrupts(const char *what, const ULONG (*seq)[2], unsigned n, int fails)
{
    unsigned split, i;

    for (split = 0; split < 1u << (n - 1); split++) {
        ULONG events = 0, errors = 0;

        ext = (MSHC_EXTENSION){ 0 };
        ext.Initialized = TRUE;
        ext.SdportRequest = ext.OutstandingRequest = &req;
        req.RequiredEvents = SDPORT_EVENT_CARD_RESPONSE | SDPORT_EVENT_CARD_RW_END;
        req.Status = 0;
        ended = gone = bad = 0;
        for (i = 0; i < n; i++) {
            events |= seq[i][0];
            errors |= seq[i][1];
            if (i == n - 1 || (split >> i & 1)) {
                MshcRequestDpc(&ext, &req, events, errors);
                events = errors = 0;
            }
        }
        CHECK(ended == 1, "%s, split %u: ended %d times", what, split, ended);
        CHECK((result != STATUS_SUCCESS) == fails, "%s, split %u: status 0x%08X", what, split, (unsigned)result);
    }
}

static void testInterrupts(void)
{
#define CMD { SDPORT_EVENT_CARD_RESPONSE, 0 }
#define DTO { SDPORT_EVENT_CARD_RW_END, 0 }
#define DMA { SDPORT_EVENT_DMA_COMPLETE, 0 }
#define RTO { SDPORT_EVENT_ERROR, SDPORT_ERROR_CMD_TIMEOUT }
#define DRTO { SDPORT_EVENT_ERROR, SDPORT_ERROR_DATA_TIMEOUT }
#define DCRC { SDPORT_EVENT_ERROR, SDPORT_ERROR_DATA_CRC_ERROR }
    static const ULONG good[][2] = { CMD, DMA, DTO };
    static const ULONG crc[][2] = { CMD, DCRC, DTO };
    static const ULONG crcStop[][2] = { CMD, DCRC, DTO, RTO };
    static const ULONG stopCrc[][2] = { CMD, RTO, DCRC, DTO };      /* automatic CMD12 without an answer */
    static const ULONG stop[][2] = { CMD, RTO, DTO, DMA };
    static const ULONG noAnswer[][2] = { RTO, CMD };
    static const ULONG noData[][2] = { CMD, DRTO, DTO };

#define RUN(s, fails) interrupts(#s, s, sizeof(s) / sizeof(s[0]), fails)
    RUN(good, 0);
    RUN(crc, 1);
    RUN(crcStop, 1);
    RUN(stopCrc, 1);
    RUN(stop, 1);
    RUN(noAnswer, 1);
    RUN(noData, 1);
}

/*
 * sdport cannot remove a running controller without a bug check: only the
 * controller itself refuses, never the card in it, and nothing else changes.
 */
static void plugAndPlay(void)
{
    static const ULONG minors[] = {
        IRP_MN_START_DEVICE, IRP_MN_QUERY_REMOVE_DEVICE, IRP_MN_REMOVE_DEVICE, IRP_MN_CANCEL_REMOVE_DEVICE,
        IRP_MN_QUERY_STOP_DEVICE, IRP_MN_QUERY_INTERFACE, IRP_MN_SURPRISE_REMOVAL };
    static const GUID *const guids[] = { &MshcGuidReenumerateSelf, &MshcGuidDeviceReset, &otherGuid, NULL };

    for (int sdio = 0; sdio < 2; sdio++)
    for (int card = 0; card < 2; card++)
    for (unsigned m = 0; m < sizeof(minors) / sizeof(minors[0]); m++)
    for (unsigned g = 0; g < sizeof(guids) / sizeof(guids[0]); g++) {
        DEVICE_OBJECT device = { card ? DO_BUS_ENUMERATED_DEVICE : 0 };
        IRP irp = { { STATUS_NOT_SUPPORTED }, { minors[m], { { guids[g] } } }, 0 };
        int refused = !card && (minors[m] == IRP_MN_QUERY_REMOVE_DEVICE || minors[m] == IRP_MN_QUERY_STOP_DEVICE);
        int unanswered = card && sdio && minors[m] == IRP_MN_QUERY_INTERFACE && g < 2;
        NTSTATUS status;

        gSdioController = sdio;
        passed = 0;
        status = MshcDispatchPnp(&device, &irp);
        CHECK(passed == !(refused || unanswered), "minor 0x%x, card %d, sdio %d, guid %u: passed on %d times",
              minors[m], card, sdio, g, passed);
        CHECK(irp.Completed == (refused || unanswered), "minor 0x%x: completed %d times", minors[m], irp.Completed);
        CHECK(status == irp.IoStatus.Status &&
              status == (refused ? STATUS_UNSUCCESSFUL : unanswered ? STATUS_NOT_SUPPORTED : STATUS_SUCCESS),
              "minor 0x%x, card %d: status 0x%x", minors[m], card, (unsigned)status);
    }
}

int main(void)
{
    static const ULONG spec[] = { 0, 1, 90, 110, 250, 500, 3000 };
    unsigned i;

    /* SD: up to 250 ms of busy for a write, 500 ms on SDXC; cards have been seen to take 3 s */
    for (i = 0; i < sizeof(spec) / sizeof(spec[0]); i++) {
        run(SdTransferTypeMultiBlock, 20, spec[i]);
        CHECK(ended && result == STATUS_SUCCESS, "a write with %u ms of busy failed: 0x%08X", spec[i], (unsigned)result);
    }
    run(SdTransferTypeNone, 1, 400);
    CHECK(ended && result == STATUS_SUCCESS, "a command with 400 ms of busy");

    /* a card that never lets go: an error, before sdport's own timer */
    run(SdTransferTypeMultiBlock, 20, 60000);
    CHECK(ended && result == STATUS_IO_TIMEOUT && now < timerAt, "a dead card, data");
    run(SdTransferTypeNone, 1, 60000);
    CHECK(ended && result == STATUS_IO_TIMEOUT && now < timerAt, "a dead card, command");

    /* the data took long: sdport's timer first, and the request is not touched */
    run(SdTransferTypeMultiBlock, 3000, 60000);
    CHECK(gone && !ended, "sdport had ended it");

    /* a local request waits in the DPC: short, and no sleep there */
    ext = (MSHC_EXTENSION){ 0 };
    ext.LocalRequest = &req;
    req.Command.TransferType = SdTransferTypeNone;
    timerAt = ~0ull;
    busyUntil = now + 60000000u;
    ended = gone = bad = 0;
    spun = 0;
    irql = DISPATCH_LEVEL;
    MshcCompleteRequestAfterBusy(&ext, &req);
    CHECK(ended == 1 && result == STATUS_IO_TIMEOUT && spun <= 200000, "local request");

    testInterrupts();
    plugAndPlay();

    printf("mshcbusytest: %d failed\n", failures);
    return failures != 0;
}
