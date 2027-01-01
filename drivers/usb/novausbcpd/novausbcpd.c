/*
 * novausbcpd.c - the Indiedroid Nova's USB-C port under Windows.
 *
 * woa-rockchip's rkusbcpd (the TaishanPi 4M's port, d7f0106) for this
 * board. A KMDF function driver for ACPI\RKCP302D (\_SB.PDC0: the
 * FUSB302's INT_N, the VBUS switch and the two SBU bias pins). One worker
 * thread runs the port (fusb302.c): it watches CC, sets the USBDP PHY0 to
 * the plug's orientation (udphy.c) before it powers a device, makes the PD
 * contract and enters DisplayPort Alt Mode, follows Attentions and notices
 * a detach. It tells a display driver (maliwddm) about all of it through
 * \Callback\RkUsbcPort0 (rk_usbc_port.h).
 *
 * What is different from rkusbcpd: the FUSB302 is on I2C6 with the clock
 * chip the firmware reads for Windows, so no I2C driver of Windows' has
 * that bus. Each register transfer is a read of a UEFI variable whose name
 * is the request (NovaUsbcI2c.h; the firmware's NovaUsbcRuntimeDxe).
 *
 * A PD session the firmware left running at ExitBootServices (the alt mode
 * entered at boot) is adopted with Soft_Reset, so the picture stays.
 *
 * Settings, REG_DWORD under Services\novausbcpd\Parameters:
 *   Level      0  read the chip and the PHY once, write nothing
 *              1  the port runs, the PHY is only read (no orientation, no
 *                 DisplayPort lanes)
 *              2  everything
 *   Disable    1  nothing is opened, mapped, read or written
 *   Guard      0  no automatic stop (see Attempts)
 *   Usb3 1, VbusMilliAmps 1500, Vconn 1, UseIrq 1, SinkRole 1 (take power
 *   from a monitor or dock), FourLanes 0 (1: DisplayPort on four lanes
 *   before two lanes and USB 3), PhyWithoutAck 0.
 *
 * It stops itself:
 *   Attempts   +1 on disk before a start touches anything, 0 again after a
 *              minute or a clean stop. Not 0 at a start: the last one ended
 *              in a crash, a hang or a power cut. At 2 this start touches
 *              nothing (as Disable) and the next one tries once more.
 *   PhyBusy    1 on disk while the PHY is set up. Found at a start: that
 *              was cut short; Level is held at 1 for this start.
 *   Stops      starts stopped or held in these two ways, 0 again after a
 *              good minute. From 3 on it stays so until Attempts or PhyBusy
 *              is set to 0.
 *
 * How far it got, in the same place, on disk at each step: Stage, Status
 * (its NTSTATUS), Loads, Prepares. Stages:
 *    1 DriverEntry                  10 DeviceAdd
 *   20 PrepareHardware entered      21 disabled, nothing touched
 *   22 resources parsed             23 the firmware answers  24 GPIOs open
 *   25+n PHY block n mapped         30 PrepareHardware done (Status
 *      0x8000000F: PD_VO0 is off or its clock gated, not started)
 *   40 D0Entry entered              41 disabled, no worker
 *   42 callback registered          43 worker created
 *   50 worker running               51 PHY mapping read
 *   52 port started (adoption)      53 first events handled
 *   54 Level 0: read once, done
 *   60 PHY set-up begins            61 PHY set-up done
 *   62 PHY set-up put off (no ack from the display driver)
 * The port's state: Pd_* under the device's Device Parameters.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * Copyright (c) 2026 Notime2d8 (the Nova's transport, order and guards)
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <ntddk.h>
#include <wdf.h>
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>
#include <gpio.h>
#include <stdarg.h>

#include "fusb302.h"
#include "udphy.h"
#include "rk_usbc_port.h"
#include "NovaUsbcI2c.h"

#define PD_GPIO_TIMEOUT_MS      200
#define PD_SETTLED_MS           60000

/* RK3588 blocks (udphy.h order) */
static const ULONG64 PhyPa[UDPHY_BLOCKS] = {
    0xFED88000ull,      /* USBDP PHY0 PMA */
    0xFD5C8000ull,      /* USBDPPHY0_GRF */
    0xFD5AC000ull,      /* USB_GRF */
    0xFD5A6000ull,      /* VO0_GRF */
    0xFD7C0000ull,      /* CRU */
};
static const ULONG PhyLen[UDPHY_BLOCKS] = { 0x3000, 0x1000, 0x1000, 0x1000, 0x1000 };

enum { PIN_VBUS = 0, PIN_SBU1, PIN_SBU2, PIN_COUNT };

typedef struct _PD_CONTEXT {
    WDFDEVICE       Device;
    BOOLEAN         Disabled;       /* kill switch: nothing touched */
    BOOLEAN         PhyWithoutAck;  /* PhyWithoutAck setting */
    ULONG           Level;
    BOOLEAN         NoPhy;          /* Level below 2: PHY blocks read only */
    ULONG           PhySkips;       /* PHY steps left out for NoPhy */
    WDFIOTARGET     Pin[PIN_COUNT];
    LARGE_INTEGER   PinId[PIN_COUNT];
    ULONG           Pins;
    WDFINTERRUPT    Interrupt;
    PUCHAR          Va[UDPHY_BLOCKS];
    PUCHAR          Xhci;           /* the port's USB controller, read only */
    ULONG           UsbPorts;       /* its port registers last read (trace) */
    WDFKEY          Key;

    /* worker */
    KEVENT          Wake;
    PKTHREAD        Thread;
    volatile LONG   Stop;

    FUSB_OPS        Ops;
    UDPHY_OPS       PhyOps;
    RK_PORT         Port;
    BOOLEAN         Usb3Allowed;
    BOOLEAN         PhyDpOn;
    BOOLEAN         Starting;       /* RkPortStart is running */
    BOOLEAN         LateMap;        /* a device got VBUS before its lanes */
    ULONG           VbusCycles;     /* for such a device, after the lanes */
    BOOLEAN         PhyDpUnheard;   /* ... with no display driver listening */
    BOOLEAN         SbuOn;
    BOOLEAN         PhyWaiting;     /* a PHY set-up put off (a mode set) */
    ULONG           PhyPostponed;
    int             Hpd;            /* UDPHY_HPD_* last written, -1 none */
    ULONG           PhyGeneration;
    ULONG           PhyApplies, PhyFails, PhyAcks;
    ULONG           I2cErrors, Irqs;
    ULONG           I2cBusy;        /* transfers asked for again */
    NTSTATUS        I2cStatus;      /* the last failure's */
    ULONG           PreMaps, PreMapsLate;
    ULONG           Notifies;       /* ExNotifyCallback calls made */
    ULONG           Listeners;      /* display drivers that heard the last PHY_PREPARE */
    volatile LONG   Queries;        /* QUERYs answered */

    /* the display driver's side */
    PCALLBACK_OBJECT Callback;
    PVOID           CallbackReg;
    KSPIN_LOCK      StateLock;
    RK_USBC_PORT_STATE State;
} PD_CONTEXT, *PPD_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(PD_CONTEXT, PdGetContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_UNLOAD PdEvtDriverUnload;
EVT_WDF_DRIVER_DEVICE_ADD PdEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE PdEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE PdEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY PdEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT PdEvtD0Exit;
EVT_WDF_INTERRUPT_ISR PdEvtIsr;
KSTART_ROUTINE PdWorker;
CALLBACK_FUNCTION PdCallback;

/* ---- the FUSB302, through the firmware ---- */

/* One request: its status byte checked, Len bytes of answer after it. */
static int Transfer(PPD_CONTEXT Ctx, char Op, upd_u8 Reg, const upd_u8 *Out, upd_u8 *In, upd_u32 Len)
{
    static const GUID guid = NOVA_USBC_GUID;
    USHORT name[NOVA_USBC_NAME_CHARS];
    UCHAR answer[1 + NOVA_USBC_MAX_READ];
    UNICODE_STRING n;
    ULONG size, want = 1 + (Op == 'R' ? Len : 0), i, attr;
    NTSTATUS status = STATUS_INVALID_PARAMETER;

    if (NovaUsbcName(name, Op, Reg, Out, Len) == 0)
        goto failed;
    RtlInitUnicodeString(&n, (PCWSTR)name);
    for (i = 0; i < 3; i++) {
        size = sizeof(answer);
        status = ExGetFirmwareEnvironmentVariable(&n, (LPGUID)&guid, answer, &size, &attr);
        if (!NT_SUCCESS(status))
            goto failed;
        if (size != want) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            goto failed;
        }
        if (answer[0] == NOVA_USBC_OK) {
            if (Op == 'R')
                RtlCopyMemory(In, &answer[1], Len);
            return 1;
        }
        status = STATUS_IO_DEVICE_ERROR;
        if (answer[0] != NOVA_USBC_BUSY)
            goto failed;
        status = STATUS_DEVICE_BUSY;    /* nothing was sent: again */
        Ctx->I2cBusy++;
        KeStallExecutionProcessor(50);
    }
failed:
    Ctx->I2cStatus = status;
    Ctx->I2cErrors++;
    return 0;
}

static NTSTATUS FirmwareInfo(NOVA_USBC_INFO *Info)
{
    static const GUID guid = NOVA_USBC_GUID;
    USHORT name[NOVA_USBC_NAME_CHARS];
    UNICODE_STRING n;
    ULONG size = sizeof(*Info), attr;
    NTSTATUS status;

    (void)NovaUsbcName(name, 'I', 0, NULL, 0);
    RtlInitUnicodeString(&n, (PCWSTR)name);
    status = ExGetFirmwareEnvironmentVariable(&n, (LPGUID)&guid, Info, &size, &attr);
    if (!NT_SUCCESS(status))
        return status;
    if (size != sizeof(*Info) || Info->Version != NOVA_USBC_VERSION || !(Info->Flags & NOVA_USBC_INFO_LOCK))
        return STATUS_REVISION_MISMATCH;
    return STATUS_SUCCESS;
}

static int I2cReadN(void *C, upd_u8 Reg, upd_u8 *Buf, upd_u32 Len)
{
    return Transfer((PPD_CONTEXT)C, 'R', Reg, NULL, Buf, Len);
}

static int I2cWriteN(void *C, upd_u8 Reg, const upd_u8 *Buf, upd_u32 Len)
{
    return Transfer((PPD_CONTEXT)C, 'W', Reg, Buf, NULL, Len);
}

static int I2cRead(void *C, upd_u8 Reg, upd_u8 *Val) { return I2cReadN(C, Reg, Val, 1); }
static int I2cWrite(void *C, upd_u8 Reg, upd_u8 Val) { return I2cWriteN(C, Reg, &Val, 1); }

/* Short waits spin (PD answers are due within milliseconds), long ones sleep. */
static void DelayUs(void *C, upd_u32 Us)
{
    LARGE_INTEGER t;

    UNREFERENCED_PARAMETER(C);
    if (Us <= 2000) {
        KeStallExecutionProcessor(Us);
        return;
    }
    t.QuadPart = -(LONGLONG)Us * 10;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}

static upd_u64 NowUs(void *C)
{
    UNREFERENCED_PARAMETER(C);
    ULONG64 qpc;

    return (upd_u64)(KeQueryInterruptTimePrecise(&qpc) / 10);
}

static NTSTATUS PinWrite(PPD_CONTEXT Ctx, ULONG Pin, BOOLEAN High)
{
    WDF_MEMORY_DESCRIPTOR in, out;
    WDF_REQUEST_SEND_OPTIONS opts;
    UCHAR v = High ? 1 : 0;

    if (Pin >= PIN_COUNT || Ctx->Pin[Pin] == NULL)
        return STATUS_INVALID_DEVICE_STATE;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&in, &v, sizeof(v));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&out, &v, sizeof(v));
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts, WDF_REL_TIMEOUT_IN_MS(PD_GPIO_TIMEOUT_MS));
    return WdfIoTargetSendIoctlSynchronously(Ctx->Pin[Pin], NULL, IOCTL_GPIO_WRITE_PINS,
                                             &in, &out, &opts, NULL);
}

static void Vbus(void *C, int On)
{
    PPD_CONTEXT ctx = (PPD_CONTEXT)C;

    (void)PinWrite(ctx, PIN_VBUS, On ? TRUE : FALSE);
}

/* ---- PHY registers ---- */

static unsigned int PhyRd(void *C, int Block, unsigned int Off)
{
    PPD_CONTEXT ctx = (PPD_CONTEXT)C;
    return READ_REGISTER_ULONG((volatile ULONG *)(ctx->Va[Block] + Off));
}

static void PhyWr(void *C, int Block, unsigned int Off, unsigned int Val)
{
    PPD_CONTEXT ctx = (PPD_CONTEXT)C;
    WRITE_REGISTER_ULONG((volatile ULONG *)(ctx->Va[Block] + Off), Val);
}

static void PhyDelay(void *C, unsigned int Us)
{
    UNREFERENCED_PARAMETER(C);
    KeStallExecutionProcessor(Us);
}

/* ---- trace ---- */

static void Trace(PPD_CONTEXT Ctx, PCWSTR Name, ULONG Value)
{
    UNICODE_STRING n;

    if (Ctx->Key == NULL)
        return;
    RtlInitUnicodeString(&n, Name);
    (void)WdfRegistryAssignULong(Ctx->Key, &n, Value);
}

/* Services\novausbcpd\Parameters, open from DriverEntry to unload. */
static WDFKEY DrvKey;

static void FlushKey(WDFKEY Key)
{
    HANDLE h = WdfRegistryWdmGetHandle(Key);

    if (h != NULL)
        (void)ZwFlushKey(h);
}

static ULONG DrvValue(PCWSTR Name, ULONG Default)
{
    UNICODE_STRING n;
    ULONG v = Default;

    if (DrvKey == NULL)
        return Default;
    RtlInitUnicodeString(&n, Name);
    if (!NT_SUCCESS(WdfRegistryQueryULong(DrvKey, &n, &v)))
        v = Default;
    return v;
}

static void DrvSet(PCWSTR Name, ULONG Value)
{
    UNICODE_STRING n;

    if (DrvKey == NULL)
        return;
    RtlInitUnicodeString(&n, Name);
    (void)WdfRegistryAssignULong(DrvKey, &n, Value);
}

/* The stage reached, on disk before the next step runs (header comment). */
static void Stage(ULONG Step, NTSTATUS Status)
{
    if (DrvKey == NULL)
        return;
    DrvSet(L"Stage", Step);
    DrvSet(L"Status", (ULONG)Status);
    FlushKey(DrvKey);
}

static void TraceAll(PPD_CONTEXT Ctx)
{
    RK_PORT *p = &Ctx->Port;

    Trace(Ctx, L"Pd_State", (ULONG)p->State);
    Trace(Ctx, L"Pd_DeviceId", p->Probe.DeviceId);
    Trace(Ctx, L"Pd_Flipped", p->Probe.Cc1 ? 0 : 1);
    Trace(Ctx, L"Pd_Step", (ULONG)p->Dp.Step);
    Trace(Ctx, L"Pd_Lanes", p->Dp.DpLanes);
    Trace(Ctx, L"Pd_Pin", (ULONG)(UCHAR)UpdDpPinName(p->Dp.Pin));
    Trace(Ctx, L"Pd_Hpd", (ULONG)p->Dp.Hpd);
    Trace(Ctx, L"Pd_Vconn", (ULONG)p->Dp.Vconn);
    Trace(Ctx, L"Pd_Caps", p->Dp.CapsSent << 16 | (p->Dp.CapsAcked & 0xFFFF));
    Trace(Ctx, L"Pd_IdHeader", p->Dp.IdHeader);
    Trace(Ctx, L"Pd_ModeVdo", p->Dp.ModeVdo);
    Trace(Ctx, L"Pd_StatusVdo", p->Dp.StatusVdo);
    Trace(Ctx, L"Pd_ConfigVdo", p->Dp.ConfigVdo);
    Trace(Ctx, L"Pd_Adopted", (ULONG)p->Dp.Adopted);
    Trace(Ctx, L"Pd_Attentions", p->Dp.Attentions);
    Trace(Ctx, L"Pd_Attaches", p->Attaches);
    Trace(Ctx, L"Pd_Detaches", p->Detaches);
    Trace(Ctx, L"Pd_Adoptions", p->Adoptions);
    Trace(Ctx, L"Pd_HardResets", p->HardResets);
    Trace(Ctx, L"Pd_Generation", p->Generation);
    Trace(Ctx, L"Pd_PhyApplies", Ctx->PhyApplies);
    Trace(Ctx, L"Pd_PhyFails", Ctx->PhyFails);
    Trace(Ctx, L"Pd_PhyAcks", Ctx->PhyAcks);
    Trace(Ctx, L"Pd_PhyPostponed", Ctx->PhyPostponed);
    Trace(Ctx, L"Pd_I2cErrors", Ctx->I2cErrors);
    Trace(Ctx, L"Pd_I2cBusy", Ctx->I2cBusy);
    Trace(Ctx, L"Pd_I2cStatus", (ULONG)Ctx->I2cStatus);
    Trace(Ctx, L"Pd_PowerSink", (ULONG)p->Dp.PowerSink);
    Trace(Ctx, L"Pd_Dfp", (ULONG)p->Dp.Dfp);
    Trace(Ctx, L"Pd_PartnerPdo", p->Dp.PartnerPdo);
    Trace(Ctx, L"Pd_Vbus", (ULONG)p->VbusOn);
    Trace(Ctx, L"Pd_VbusSeen", (ULONG)p->VbusSeen);
    Trace(Ctx, L"Pd_VbusFaults", p->VbusFaults);
    Trace(Ctx, L"Pd_VbusCuts", p->VbusCuts);
    Trace(Ctx, L"Pd_SilentCuts", p->SilentCuts);
    Trace(Ctx, L"Pd_UsbSeen", (ULONG)p->UsbSeen);
    Trace(Ctx, L"Pd_UsbPorts", Ctx->UsbPorts);
    Trace(Ctx, L"Pd_LateTries", p->LateTries);
    Trace(Ctx, L"Pd_PreMaps", Ctx->PreMaps);
    Trace(Ctx, L"Pd_PreMapsLate", Ctx->PreMapsLate);
    Trace(Ctx, L"Pd_VbusCycles", Ctx->VbusCycles);
    Trace(Ctx, L"Pd_Usb3", (ULONG)(p->PhyMapValid && p->PhyMap.Usb && Ctx->Usb3Allowed));
    Trace(Ctx, L"Pd_Irqs", Ctx->Irqs);
    Trace(Ctx, L"Pd_Notifies", Ctx->Notifies);
    Trace(Ctx, L"Pd_Listeners", Ctx->Listeners);
    Trace(Ctx, L"Pd_Queries", (ULONG)Ctx->Queries);
    Trace(Ctx, L"Pd_PhySkips", Ctx->PhySkips);
}

/* ---- the display driver ---- */

static void FillState(PPD_CONTEXT Ctx, RK_USBC_PORT_STATE *S)
{
    RK_PORT *p = &Ctx->Port;

    RtlZeroMemory(S, sizeof(*S));
    S->Size = sizeof(*S);
    S->Version = RK_USBC_PORT_VERSION;
    S->Generation = p->Generation;
    S->PhyGeneration = Ctx->PhyGeneration;
    S->Attached = RkPortDevice(p) ? RK_USBC_ATTACHED_SINK :
                  p->State == RkPortSource ? RK_USBC_ATTACHED_SOURCE : RK_USBC_ATTACHED_NONE;
    S->Flipped = (ULONG)(S->Attached == RK_USBC_ATTACHED_SINK && !p->Probe.Cc1);
    S->DpConfigured = (ULONG)(p->State == RkPortSinkDp);
    S->DpLanes = S->DpConfigured ? p->Dp.DpLanes : 0;
    S->Pin = S->DpConfigured ? (ULONG)(UCHAR)UpdDpPinName(p->Dp.Pin) : 0;
    S->Hpd = (ULONG)(S->DpConfigured && p->Dp.Hpd);
    S->IrqHpds = p->Dp.IrqHpds;
    S->Usb3 = (ULONG)(Ctx->Port.PhyMapValid && Ctx->Port.PhyMap.Usb && Ctx->Usb3Allowed);
}

static void Publish(PPD_CONTEXT Ctx, PVOID Code)
{
    RK_USBC_PORT_STATE s;
    KIRQL irql;

    FillState(Ctx, &s);
    KeAcquireSpinLock(&Ctx->StateLock, &irql);
    Ctx->State = s;
    KeReleaseSpinLock(&Ctx->StateLock, irql);
    if (Ctx->Callback != NULL) {
        Ctx->Notifies++;
        ExNotifyCallback(Ctx->Callback, Code, &s);
    }
}

/* QUERY from a display driver that started after us; everything else is ours. */
VOID PdCallback(PVOID CallbackContext, PVOID Argument1, PVOID Argument2)
{
    PPD_CONTEXT ctx = (PPD_CONTEXT)CallbackContext;
    RK_USBC_PORT_STATE *out = (RK_USBC_PORT_STATE *)Argument2;
    KIRQL irql;

    if (Argument1 != RK_USBC_PORT_QUERY || out == NULL || out->Size < sizeof(*out))
        return;
    KeAcquireSpinLock(&ctx->StateLock, &irql);
    *out = ctx->State;
    KeReleaseSpinLock(&ctx->StateLock, irql);
    InterlockedIncrement(&ctx->Queries);
}

/*
 * The PHY to what the port wants: set up again when the mapping changed,
 * or only DP powered in it when the mapping is right but DP is not on.
 * The display driver is asked to keep off the PMA meanwhile.
 */
static BOOLEAN PhyWork(PPD_CONTEXT Ctx, BOOLEAN Remap)
{
    RK_PORT *p = &Ctx->Port;
    RK_USBC_PHY_PREPARE prep;
    BOOLEAN dp = (BOOLEAN)(p->State == RkPortSinkDp);
    int r;

    if (Ctx->NoPhy) {
        Ctx->PhySkips++;
        return FALSE;
    }
    RtlZeroMemory(&prep, sizeof(prep));
    FillState(Ctx, &prep.State);
    if (Ctx->Callback != NULL) {
        Ctx->Notifies++;
        ExNotifyCallback(Ctx->Callback, RK_USBC_PORT_PHY_PREPARE, &prep);
    }
    Ctx->PhyAcks = (ULONG)prep.Acks;
    Ctx->Listeners = (ULONG)prep.Listeners;
    /*
     * The PHY is reset only when nobody can be using DP through it: every
     * display driver that heard PHY_PREPARE acked, and at least one heard
     * it while DP is powered in the PHY. Otherwise (a display driver in a
     * mode set, or one that drives DP without listening: maliwddm UsbcDp 1,
     * or UsbcDp 2 not registered yet at boot) the PHY stays as it is
     * (PHY_DONE with the old generation) and it is asked again next poll.
     * A PMA access while pma_apb is held in reset never completes, and a
     * live DP link would lose its lanes under the display driver.
     * PhyWithoutAck 1: the old behaviour, done anyway after 20 tries.
     */
    if (Remap && (prep.Acks < prep.Listeners || (prep.Listeners == 0 && Ctx->PhyDpOn)) &&
        (!Ctx->PhyWithoutAck || ++Ctx->PhyPostponed % 20 != 0)) {
        if (!Ctx->PhyWithoutAck)
            Ctx->PhyPostponed++;
        if (!Ctx->PhyWaiting) {
            Trace(Ctx, L"Pd_PhyPostponed", Ctx->PhyPostponed);
            Trace(Ctx, L"Pd_PhyListeners", (ULONG)prep.Listeners);
            Stage(62, STATUS_SUCCESS);
        }
        Ctx->PhyWaiting = TRUE;
        Publish(Ctx, RK_USBC_PORT_PHY_DONE);
        return FALSE;
    }
    Ctx->PhyWaiting = FALSE;
    if (Remap) {
        DrvSet(L"PhyBusy", 1);
        Stage(60, STATUS_SUCCESS);
        r = UdphyApply(&Ctx->PhyOps, &p->Map, Ctx->Usb3Allowed, dp);
        DrvSet(L"PhyBusy", 0);
        Stage(61, r == 0 ? STATUS_SUCCESS : STATUS_TIMEOUT);
        Ctx->PhyApplies++;
        if (r != 0)
            Ctx->PhyFails++;    /* the LCPLL did not lock: USB 3 left off */
    } else {
        r = UdphyDpPower(&Ctx->PhyOps, &p->Map);
        (void)r;
    }
    RkPortPhyApplied(p);
    Ctx->PhyDpOn = dp;
    Ctx->PhyDpUnheard = (BOOLEAN)(dp && prep.Listeners == 0);
    Ctx->PhyGeneration++;
    Publish(Ctx, RK_USBC_PORT_PHY_DONE);
    return TRUE;
}

/*
 * fusb302.c, before the device gets VBUS. A display driver may be in a
 * mode set and not let go of the PHY at once: up to a second, then the
 * device comes up with the old mapping (USB 2 only if that is the wrong
 * one) and the new one follows as a put-off set-up.
 */
static void PreMap(void *C, RK_PORT *Port)
{
    PPD_CONTEXT ctx = (PPD_CONTEXT)C;
    ULONG i;

    UNREFERENCED_PARAMETER(Port);
    ctx->PreMaps++;
    ctx->LateMap = FALSE;
    /* At the start this runs only when there was no session to adopt: the
     * DP lanes the firmware powered in the PHY are nobody's. */
    if (ctx->Starting)
        ctx->PhyDpOn = FALSE;
    for (i = 0; i < 10 && !ctx->Stop; i++) {
        if (PhyWork(ctx, TRUE))
            return;
        DelayUs(ctx, 100000);
    }
    ctx->PreMapsLate++;
    ctx->LateMap = TRUE;
}

static void SetHpd(PPD_CONTEXT Ctx, int Hpd)
{
    if (Ctx->Hpd != Hpd) {
        if (Ctx->NoPhy)
            Ctx->PhySkips++;
        else
            UdphySetHpd(&Ctx->PhyOps, Hpd);
        Ctx->Hpd = Hpd;
    }
}

static void SetSbu(PPD_CONTEXT Ctx, BOOLEAN On)
{
    RK_PORT *p = &Ctx->Port;

    (void)PinWrite(Ctx, PIN_SBU1, (BOOLEAN)(On && p->Map.Sbu1Dc));
    (void)PinWrite(Ctx, PIN_SBU2, (BOOLEAN)(On && p->Map.Sbu2Dc));
    Ctx->SbuOn = On;
}

static void Handle(PPD_CONTEXT Ctx, upd_u32 Ev)
{
    RK_PORT *p = &Ctx->Port;
    BOOLEAN sink = (BOOLEAN)RkPortDevice(p);
    /* Only the retry of a PHY set-up put off: no trace unless it ran. */
    BOOLEAN retry = (BOOLEAN)(Ev == RK_PORT_EV_MAP && Ctx->PhyWaiting);

    if (Ev == 0)
        return;
    if (Ev & RK_PORT_EV_DETACHED) {
        /* Before anything else: the display driver must stop using DP. */
        SetHpd(Ctx, UDPHY_HPD_LOW);
        SetSbu(Ctx, FALSE);
        if (Ctx->PhyDpUnheard)
            Ctx->PhyDpOn = FALSE;   /* nobody used the lanes we powered */
    }
    if (!sink) {
        Ctx->PhyWaiting = FALSE;
        Ctx->LateMap = FALSE;
    }
    if (sink && ((Ev & RK_PORT_EV_MAP) || Ctx->PhyWaiting)) {
        /* A USB 3 device that came up on the other side's lanes finds its
         * own only after it lost power (seen on the Nova). Only for one that
         * was plugged in under us. */
        if (PhyWork(Ctx, TRUE) && Ctx->LateMap) {
            Ctx->LateMap = FALSE;
            if (RkPortCycleVbus(p))
                Ctx->VbusCycles++;
        }
    }
    else if (p->State == RkPortSinkDp && !Ctx->PhyDpOn)
        (void)PhyWork(Ctx, FALSE);
    if (sink)
        SetSbu(Ctx, TRUE);
    /* The firmware's contract (USBC-DP.md): HPD forced high while the mode
     * is entered, the display driver asks the sink over AUX. A chip that
     * does not answer changes nothing the firmware left. */
    if (p->State != RkPortOff)
        SetHpd(Ctx, p->State == RkPortSinkDp ? UDPHY_HPD_HIGH : UDPHY_HPD_LOW);
    if (Ev & (RK_PORT_EV_CHANGED | RK_PORT_EV_HPD | RK_PORT_EV_IRQ_HPD | RK_PORT_EV_DETACHED))
        Publish(Ctx, RK_USBC_PORT_STATE_CHANGED);
    if (!(retry && Ctx->PhyWaiting))
        TraceAll(Ctx);
}

/* Level 0: what the chip says now, nothing written to it. */
static void ReadOnce(PPD_CONTEXT Ctx)
{
    static const struct { upd_u8 Reg; PCWSTR Name; } regs[] = {
        { 0x01, L"Pd_DeviceId" }, { 0x02, L"Pd_Switches0" }, { 0x03, L"Pd_Switches1" },
        { 0x04, L"Pd_Measure" }, { 0x0B, L"Pd_Power" }, { 0x40, L"Pd_Status0" }, { 0x41, L"Pd_Status1" },
    };
    NOVA_USBC_INFO info;
    upd_u64 start;
    upd_u8 v;
    ULONG i;

    for (i = 0; i < ARRAYSIZE(regs); i++)
        Trace(Ctx, regs[i].Name, I2cRead(Ctx, regs[i].Reg, &v) ? v : 0xFFFFFFFFu);
    /* The transport: 200 more reads of the ID, their time and errors. */
    start = NowUs(Ctx);
    for (i = 0; i < 200 && !Ctx->Stop; i++)
        (void)I2cRead(Ctx, 0x01, &v);
    Trace(Ctx, L"Pd_ReadUs", i ? (ULONG)((NowUs(Ctx) - start) / i) : 0);
    Trace(Ctx, L"Pd_I2cErrors", Ctx->I2cErrors);
    Trace(Ctx, L"Pd_I2cBusy", Ctx->I2cBusy);
    Trace(Ctx, L"Pd_I2cStatus", (ULONG)Ctx->I2cStatus);
    if (NT_SUCCESS(FirmwareInfo(&info))) {
        Trace(Ctx, L"Pd_FwTransfers", info.Transfers);
        Trace(Ctx, L"Pd_FwNaks", info.Naks);
        Trace(Ctx, L"Pd_FwWaits", info.Waits);
        Trace(Ctx, L"Pd_FwBusy", info.Busy);
    }
    DrvSet(L"Attempts", 0);
    if (Ctx->Key != NULL)
        FlushKey(Ctx->Key);
    Stage(54, STATUS_SUCCESS);
}

VOID PdWorker(PVOID Context)
{
    PPD_CONTEXT ctx = (PPD_CONTEXT)Context;
    UDP_TYPEC_MAP m;
    int dpOn = 0, valid;
    LARGE_INTEGER t;
    upd_u32 ev;
    ULONG64 settled = NowUs(ctx) / 1000 + PD_SETTLED_MS;

    Stage(50, STATUS_SUCCESS);
    valid = UdphyReadMap(&ctx->PhyOps, &m, &dpOn);
    RkPortSetPhyMap(&ctx->Port, &m, valid);
    ctx->PhyDpOn = (BOOLEAN)(valid && dpOn);
    if (!UdphyUsb3Enabled(&ctx->PhyOps) && valid && m.Usb) {
        /* The firmware left USB3 off on a mapping that has it: the setup
         * option says so. */
        ctx->Usb3Allowed = FALSE;
    }
    Trace(ctx, L"Pd_PhyAtStart", valid ? (m.DpLanes | (m.AuxInvert ? 0x100u : 0) | (dpOn ? 0x1000u : 0)) : 0xFFFFFFFFu);
    Trace(ctx, L"Pd_UsbGrf", PhyRd(ctx, UDPHY_USBGRF, 0x1c));
    Stage(51, STATUS_SUCCESS);
    if (ctx->Level == 0) {
        ReadOnce(ctx);
        PsTerminateSystemThread(STATUS_SUCCESS);
    }
    ctx->Starting = TRUE;
    ev = RkPortStart(&ctx->Port);
    ctx->Starting = FALSE;
    /* The firmware powers DP lanes in the PHY with no monitor there too.
     * Only a DP session makes them ones that a display driver may be using. */
    if (ctx->Port.State != RkPortSinkDp)
        ctx->PhyDpOn = FALSE;
    Trace(ctx, L"Pd_StartEvents", ev);
    Stage(52, STATUS_SUCCESS);
    Handle(ctx, ev | RK_PORT_EV_CHANGED);
    if (ctx->Key != NULL)
        FlushKey(ctx->Key);
    Stage(53, STATUS_SUCCESS);

    while (!ctx->Stop) {
        t.QuadPart = -(LONGLONG)RkPortPollMs(&ctx->Port) * 10000;
        (void)KeWaitForSingleObject(&ctx->Wake, Executive, KernelMode, FALSE, &t);
        if (ctx->Stop)
            break;
        if (settled != 0 && NowUs(ctx) / 1000 >= settled) {
            settled = 0;
            DrvSet(L"Attempts", 0);
            if (ctx->Level == 2 || ctx->Level == DrvValue(L"Level", 2))
                DrvSet(L"Stops", 0);    /* not after a start held at Level 1 */
            if (DrvKey != NULL)
                FlushKey(DrvKey);
        }
        ev = RkPortPoll(&ctx->Port);
        if (ctx->PhyWaiting)
            ev |= RK_PORT_EV_MAP;   /* a PHY set-up put off: again */
        Handle(ctx, ev);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

BOOLEAN PdEvtIsr(WDFINTERRUPT Interrupt, ULONG MessageID)
{
    PPD_CONTEXT ctx = PdGetContext(WdfInterruptGetDevice(Interrupt));

    UNREFERENCED_PARAMETER(MessageID);
    ctx->Irqs++;
    KeSetEvent(&ctx->Wake, IO_NO_INCREMENT, FALSE);
    return TRUE;
}

/* ---- PnP ---- */

static NTSTATUS OpenTarget(PPD_CONTEXT Ctx, LARGE_INTEGER Id, WDFIOTARGET *Target)
{
    DECLARE_UNICODE_STRING_SIZE(path, RESOURCE_HUB_PATH_SIZE);
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_IO_TARGET_OPEN_PARAMS open;
    NTSTATUS status;

    *Target = NULL;
    status = RESOURCE_HUB_CREATE_PATH_FROM_ID(&path, Id.LowPart, Id.HighPart);
    if (!NT_SUCCESS(status))
        return status;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = Ctx->Device;
    status = WdfIoTargetCreate(Ctx->Device, &attr, Target);
    if (!NT_SUCCESS(status))
        return status;
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&open, &path, GENERIC_READ | GENERIC_WRITE);
    status = WdfIoTargetOpen(*Target, &open);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(*Target);
        *Target = NULL;
    }
    return status;
}

/*
 * The VO0 GRF (lane select, AUX polarity, HPD) is in PD_VO0: an access with
 * the domain off or its bus clock gated never completes. BL31 switches the
 * domain on; looked at before the first access all the same. PMU repair
 * status bit 17 (1 on), CLKGATE_CON55 bits 3 (pclk_vo0_root) and 10
 * (pclk_vo0grf), 1 gated.
 */
static NTSTATUS Vo0On(PPD_CONTEXT Ctx)
{
    PHYSICAL_ADDRESS pa;
    PUCHAR pmu;
    ULONG on, gates;

    pa.QuadPart = 0xFD8D8000ll;
    pmu = (PUCHAR)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (pmu == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    on = READ_REGISTER_ULONG((volatile ULONG *)(pmu + 0x290)) & (1u << 17);
    MmUnmapIoSpace(pmu, PAGE_SIZE);
    gates = PhyRd(Ctx, UDPHY_CRU, 0x800 + 55 * 4) & ((1u << 3) | (1u << 10));
    return (on && !gates) ? STATUS_SUCCESS : STATUS_DEVICE_POWERED_OFF;
}

/*
 * fusb302.c: a USB device on the port's controller (XHC0, DWC3 at
 * 0xFC000000)? Its port status registers say so whether or not Windows'
 * driver has it running. Not touched with its domain (PD_USB) off (PMU
 * repair status bit 25) or its bus idle (idle status 0x120 bit 20), or with
 * a clock gated (CLKGATE_CON42 bits 0, 2 and 4 to 6).
 */
static int UsbDevice(void *C, RK_PORT *Port)
{
    PPD_CONTEXT ctx = (PPD_CONTEXT)C;
    PHYSICAL_ADDRESS pa;
    PUCHAR pmu;
    ULONG on, cap, ports, i, v, seen = 0;

    UNREFERENCED_PARAMETER(Port);
    if (ctx->Xhci == NULL)
        return -1;
    pa.QuadPart = 0xFD8D8000ll;
    pmu = (PUCHAR)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (pmu == NULL)
        return -1;
    on = (READ_REGISTER_ULONG((volatile ULONG *)(pmu + 0x290)) & (1u << 25)) != 0 &&
         (READ_REGISTER_ULONG((volatile ULONG *)(pmu + 0x120)) & (1u << 20)) == 0;
    MmUnmapIoSpace(pmu, PAGE_SIZE);
    if (!on || (PhyRd(ctx, UDPHY_CRU, 0x800 + 42 * 4) & 0x75u) != 0)
        return -1;
    cap = READ_REGISTER_ULONG((volatile ULONG *)ctx->Xhci) & 0xFF;
    ports = READ_REGISTER_ULONG((volatile ULONG *)(ctx->Xhci + 4)) >> 24;
    if (cap < 0x20 || (cap & 3) != 0 || ports == 0 || ports > 4)
        return -1;
    /* USBSTS.CNR: in a reset */
    if (READ_REGISTER_ULONG((volatile ULONG *)(ctx->Xhci + cap + 4)) & (1u << 11))
        return -1;
    for (i = 0; i < ports; i++) {
        v = READ_REGISTER_ULONG((volatile ULONG *)(ctx->Xhci + cap + 0x400 + i * 0x10));
        if (!(v & (1u << 9)))       /* no port power: it could not tell */
            return -1;
        seen |= (v & 1u) << i;      /* CCS */
    }
    ctx->UsbPorts = ports << 8 | seen;
    return seen != 0;
}

NTSTATUS PdEvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesRaw, WDFCMRESLIST ResourcesTranslated)
{
    PPD_CONTEXT ctx = PdGetContext(Device);
    PCM_PARTIAL_RESOURCE_DESCRIPTOR trans, raw;
    WDF_INTERRUPT_CONFIG icfg;
    NOVA_USBC_INFO info;
    ULONG count, i, attempts, stops;
    NTSTATUS status;

    DrvSet(L"Prepares", DrvValue(L"Prepares", 0) + 1);
    Stage(20, STATUS_SUCCESS);
    if (ctx->Key == NULL)
        (void)WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE | KEY_READ,
                                       WDF_NO_OBJECT_ATTRIBUTES, &ctx->Key);
    ctx->Level = DrvValue(L"Level", 2);
    if (ctx->Level > 2)
        ctx->Level = 2;
    ctx->Disabled = (BOOLEAN)(DrvValue(L"Disable", 0) != 0);
    ctx->PhyWithoutAck = (BOOLEAN)(DrvValue(L"PhyWithoutAck", 0) != 0);
    attempts = DrvValue(L"Attempts", 0);
    if (DrvValue(L"Guard", 1) != 0) {
        stops = DrvValue(L"Stops", 0);
        if (attempts >= 2) {
            ctx->Disabled = TRUE;
            if (stops < 3) {            /* the next start tries once more */
                DrvSet(L"Stops", stops + 1);
                DrvSet(L"Attempts", 1);
            }
        } else if (DrvValue(L"PhyBusy", 0) != 0 && ctx->Level > 1) {
            ctx->Level = 1;
            if (stops < 3) {
                DrvSet(L"Stops", stops + 1);
                DrvSet(L"PhyBusy", 0);
            }
        }
    }
    ctx->NoPhy = (BOOLEAN)(ctx->Level < 2);
    Trace(ctx, L"Pd_Disabled", ctx->Disabled);
    Trace(ctx, L"Pd_Level", ctx->Level);
    if (ctx->Disabled) {
        Stage(21, STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
    DrvSet(L"Attempts", attempts + 1);
    Stage(20, STATUS_SUCCESS);      /* on disk */

    ctx->Pins = 0;
    ctx->Interrupt = NULL;
    count = WdfCmResourceListGetCount(ResourcesTranslated);
    for (i = 0; i < count; i++) {
        trans = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        raw = WdfCmResourceListGetDescriptor(ResourcesRaw, i);
        if (trans == NULL || raw == NULL)
            continue;
        if (trans->Type == CmResourceTypeConnection &&
            trans->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_GPIO &&
            trans->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_GPIO_IO &&
            ctx->Pins < PIN_COUNT) {
            /* _CRS order: VBUS, SBU1, SBU2 */
            ctx->PinId[ctx->Pins].LowPart = trans->u.Connection.IdLowPart;
            ctx->PinId[ctx->Pins].HighPart = (LONG)trans->u.Connection.IdHighPart;
            ctx->Pins++;
        } else if (trans->Type == CmResourceTypeInterrupt && ctx->Interrupt == NULL &&
                   ctx->Level > 0 && DrvValue(L"UseIrq", 1) != 0) {
            WDF_INTERRUPT_CONFIG_INIT(&icfg, PdEvtIsr, NULL);
            icfg.PassiveHandling = TRUE;
            icfg.InterruptRaw = raw;
            icfg.InterruptTranslated = trans;
            status = WdfInterruptCreate(Device, &icfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->Interrupt);
            if (!NT_SUCCESS(status))
                ctx->Interrupt = NULL;      /* polled */
        }
    }
    Stage(22, STATUS_SUCCESS);
    if (ctx->Pins < PIN_COUNT) {
        Stage(22, STATUS_DEVICE_CONFIGURATION_ERROR);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    status = FirmwareInfo(&info);
    Stage(23, status);
    if (!NT_SUCCESS(status))
        return status;      /* a firmware without NovaUsbcRuntimeDxe */
    /* Opening a pin may change it: not at Level 0. */
    for (i = 0; i < PIN_COUNT && ctx->Level > 0; i++) {
        status = OpenTarget(ctx, ctx->PinId[i], &ctx->Pin[i]);
        if (!NT_SUCCESS(status)) {
            Stage(24, status);
            return status;
        }
    }
    Stage(24, STATUS_SUCCESS);
    for (i = 0; i < UDPHY_BLOCKS; i++) {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = (LONGLONG)PhyPa[i];
        ctx->Va[i] = (PUCHAR)MmMapIoSpaceEx(pa, PhyLen[i], PAGE_READWRITE | PAGE_NOCACHE);
        if (ctx->Va[i] == NULL) {
            Stage(25 + i, STATUS_INSUFFICIENT_RESOURCES);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        Stage(25 + i, STATUS_SUCCESS);
    }
    {
        /* Without it a silent monitor stays dark; nothing else is lost. */
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = 0xFC000000ll;
        ctx->Xhci = (PUCHAR)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    }
    status = Vo0On(ctx);
    Trace(ctx, L"Pd_Vo0Off", !NT_SUCCESS(status));
    Stage(30, status);
    return status;
}

NTSTATUS PdEvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesTranslated)
{
    PPD_CONTEXT ctx = PdGetContext(Device);
    ULONG i;

    UNREFERENCED_PARAMETER(ResourcesTranslated);
    /* Closed, so that a restart can open the exclusive GPIO pins again. */
    for (i = 0; i < PIN_COUNT; i++) {
        if (ctx->Pin[i] != NULL) {
            WdfIoTargetClose(ctx->Pin[i]);
            WdfObjectDelete(ctx->Pin[i]);
            ctx->Pin[i] = NULL;
        }
    }
    for (i = 0; i < UDPHY_BLOCKS; i++) {
        if (ctx->Va[i] != NULL) {
            MmUnmapIoSpace(ctx->Va[i], PhyLen[i]);
            ctx->Va[i] = NULL;
        }
    }
    if (ctx->Xhci != NULL) {
        MmUnmapIoSpace(ctx->Xhci, PAGE_SIZE);
        ctx->Xhci = NULL;
    }
    /* Also after a PrepareHardware that failed, where D0Exit does not run: a
     * refused start is not a crash. */
    if (!ctx->Disabled) {
        DrvSet(L"Attempts", 0);
        if (DrvKey != NULL)
            FlushKey(DrvKey);
    }
    if (ctx->Key != NULL) {
        WdfRegistryClose(ctx->Key);
        ctx->Key = NULL;
    }
    return STATUS_SUCCESS;
}

/* exported by the kernel, declared only in ntifs.h */
NTSYSAPI NTSTATUS NTAPI ZwWaitForSingleObject(_In_ HANDLE Handle, _In_ BOOLEAN Alertable,
                                              _In_opt_ PLARGE_INTEGER Timeout);

static void PdCallbackGone(PPD_CONTEXT Ctx)
{
    if (Ctx->CallbackReg != NULL) {
        ExUnregisterCallback(Ctx->CallbackReg);
        Ctx->CallbackReg = NULL;
    }
    if (Ctx->Callback != NULL) {
        ObDereferenceObject(Ctx->Callback);
        Ctx->Callback = NULL;
    }
}

/*
 * D0 entry: the worker starts. D0 exit: it stops and the port is left as
 * it is (a PD session keeps running, as the firmware leaves it at
 * ExitBootServices), so a driver update does not drop the picture.
 */
NTSTATUS PdEvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    PPD_CONTEXT ctx = PdGetContext(Device);
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING name;
    HANDLE h;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(PreviousState);
    Stage(40, STATUS_SUCCESS);
    if (ctx->Disabled) {
        Stage(41, STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
    ctx->Ops.Ctx = ctx;
    ctx->Ops.Read = I2cRead;
    ctx->Ops.Write = I2cWrite;
    ctx->Ops.ReadBurst = I2cReadN;
    ctx->Ops.WriteBurst = I2cWriteN;
    ctx->Ops.DelayUs = DelayUs;
    ctx->Ops.NowUs = NowUs;
    ctx->Ops.Vbus = Vbus;
    ctx->PhyOps.Ctx = ctx;
    ctx->PhyOps.Rd = PhyRd;
    ctx->PhyOps.Wr = PhyWr;
    ctx->PhyOps.DelayUs = PhyDelay;
    ctx->Usb3Allowed = (BOOLEAN)(DrvValue(L"Usb3", 1) != 0);
    ctx->Hpd = -1;
    RkPortInit(&ctx->Port, &ctx->Ops, DrvValue(L"VbusMilliAmps", 1500),
               DrvValue(L"Vconn", 1) != 0, ctx->Interrupt != NULL);
    ctx->Port.SinkRole = DrvValue(L"SinkRole", 1) != 0;
    ctx->Port.FourLanes = DrvValue(L"FourLanes", 0) != 0;
    ctx->Port.PreMap = ctx->NoPhy ? NULL : PreMap;
    ctx->Port.UsbDevice = UsbDevice;

    /* A QUERY before the first Publish gets the state, not zeros (Version 0
     * reads as "port driver not running"). The worker is not running yet. */
    {
        RK_USBC_PORT_STATE s;
        KIRQL irql;
        FillState(ctx, &s);
        KeAcquireSpinLock(&ctx->StateLock, &irql);
        ctx->State = s;
        KeReleaseSpinLock(&ctx->StateLock, irql);
    }
    RtlInitUnicodeString(&name, RK_USBC_PORT_CALLBACK_NAME);
    InitializeObjectAttributes(&oa, &name, RK_USBC_PORT_OBJ_ATTRIBUTES, NULL, NULL);
    status = ExCreateCallback(&ctx->Callback, &oa, TRUE, TRUE);
    if (NT_SUCCESS(status)) {
        ctx->CallbackReg = ExRegisterCallback(ctx->Callback, PdCallback, ctx);
    } else {
        ctx->Callback = NULL;
    }
    Stage(42, status);

    KeClearEvent(&ctx->Wake);
    ctx->Stop = 0;
    status = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, PdWorker, ctx);
    if (!NT_SUCCESS(status)) {
        /* nothing may call into this context once the device is gone */
        PdCallbackGone(ctx);
        Stage(43, status);
        return status;
    }
    status = ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode,
                                       (PVOID *)&ctx->Thread, NULL);
    if (!NT_SUCCESS(status)) {
        /* the worker runs on this context: wait until it has stopped */
        ctx->Thread = NULL;
        InterlockedExchange(&ctx->Stop, 1);
        KeSetEvent(&ctx->Wake, IO_NO_INCREMENT, FALSE);
        (void)ZwWaitForSingleObject(h, FALSE, NULL);
        PdCallbackGone(ctx);
    }
    ZwClose(h);
    Stage(43, status);
    return status;
}

NTSTATUS PdEvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    PPD_CONTEXT ctx = PdGetContext(Device);

    UNREFERENCED_PARAMETER(TargetState);
    if (ctx->Thread != NULL) {
        InterlockedExchange(&ctx->Stop, 1);
        KeSetEvent(&ctx->Wake, IO_NO_INCREMENT, FALSE);
        (void)KeWaitForSingleObject(ctx->Thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(ctx->Thread);
        ctx->Thread = NULL;
    }
    PdCallbackGone(ctx);
    if (!ctx->Disabled) {
        if (ctx->Level > 0)
            TraceAll(ctx);
        DrvSet(L"Attempts", 0);     /* a clean stop */
        if (DrvKey != NULL)
            FlushKey(DrvKey);
    }
    return STATUS_SUCCESS;
}

NTSTATUS PdEvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attr;
    WDFDEVICE device;
    PPD_CONTEXT ctx;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = PdEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = PdEvtReleaseHardware;
    pnp.EvtDeviceD0Entry = PdEvtD0Entry;
    pnp.EvtDeviceD0Exit = PdEvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, PD_CONTEXT);
    status = WdfDeviceCreate(&DeviceInit, &attr, &device);
    if (!NT_SUCCESS(status))
        return status;
    ctx = PdGetContext(device);
    ctx->Device = device;
    KeInitializeEvent(&ctx->Wake, SynchronizationEvent, FALSE);
    KeInitializeSpinLock(&ctx->StateLock);
    Stage(10, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

VOID PdEvtDriverUnload(WDFDRIVER Driver)
{
    UNREFERENCED_PARAMETER(Driver);
    if (DrvKey != NULL) {
        WdfRegistryClose(DrvKey);
        DrvKey = NULL;
    }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDFDRIVER driver;
    NTSTATUS status;

    WDF_DRIVER_CONFIG_INIT(&config, PdEvtDeviceAdd);
    config.EvtDriverUnload = PdEvtDriverUnload;
    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, &driver);
    if (!NT_SUCCESS(status))
        return status;
    /* Parameters is created by the INF; no key, no trace, still a driver. */
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(driver, KEY_READ | KEY_WRITE,
                                                       WDF_NO_OBJECT_ATTRIBUTES, &DrvKey)))
        DrvKey = NULL;
    DrvSet(L"Loads", DrvValue(L"Loads", 0) + 1);
    Stage(1, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}
