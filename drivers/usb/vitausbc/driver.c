// SPDX-License-Identifier: BSD-2-Clause-Patent

#include <ntifs.h>

#include "../../include/VitaUsbPort.h"

#define POLL_INTERVAL_MS 250
// Each poll is a firmware call that runs several I2C transfers, so poll
// only as fast as the port's state needs.
#define POLL_IDLE_MS 500        // nothing attached: the firmware is looking for a device
#define POLL_CHARGING_MS 1000   // a charger is attached
#define POLL_ABSENT_MS 2000     // the firmware has no port to report
#define USB_PORT_LOCK_TAG 'CPuV'
#define ALERT_EDGES_PER_SECOND 40   // more than this and the ALERT line is not trusted
#define ALERT_STORM 0x100          // in VitaUsbIrqMissed: given up for that reason

typedef struct {
    PDEVICE_OBJECT LowerDevice;
    PDEVICE_OBJECT Physical;
    IO_REMOVE_LOCK RemoveLock;
    HANDLE Worker;
    KEVENT Stop;
    KEVENT Wake;
    // Set when a system power request says Windows is switching off.
    volatile LONG PowerOff;
    KEVENT Tick;        // set by the high-resolution timer while polling fast
    KEVENT Alert;       // set when the port controller's ALERT line falls
    volatile LONG Awake;
    // The ALERT line as an interrupt (ACPI GpioInt), when the firmware's
    // tables offer it. The firmware still reads the port controller; the
    // edge only says when to call it.
    PKINTERRUPT Interrupt;
    ULONG InterruptVersion;
    KDPC AlertDpc;
    NTSTATUS InterruptStatus;
    volatile LONG Alerts;
} USB_PORT_CONTEXT;

DRIVER_INITIALIZE DriverEntry;
static DRIVER_ADD_DEVICE AddUsbPort;
static DRIVER_DISPATCH DispatchPnp;
static DRIVER_DISPATCH DispatchPower;
static DRIVER_DISPATCH RejectRequest;
static DRIVER_UNLOAD UnloadDriver;
static KSTART_ROUTINE PollUsbPort;
static IO_COMPLETION_ROUTINE CompleteStart;
static IO_COMPLETION_ROUTINE CompletePower;
static IO_COMPLETION_ROUTINE CompleteWake;

static GUID PortGuid = VITA_USB_PORT_VARIABLE_GUID;
C_ASSERT(sizeof(VITA_USB_PORT_STATUS) == 20);
C_ASSERT(sizeof(VITA_USB_PD_STATUS) == 56);
C_ASSERT(FIELD_OFFSET(VITA_USB_PD_STATUS, PdState) == sizeof(VITA_USB_PORT_STATUS));

static EXT_CALLBACK FastTick;
static KSERVICE_ROUTINE AlertInterrupt;
static KDEFERRED_ROUTINE AlertDeferred;

static NTSTATUS ReadUsbPort(PCWSTR variable, VITA_USB_PORT_STATUS *sample)
{
    UNICODE_STRING name;
    ULONG size = sizeof(*sample);
    NTSTATUS status;

    RtlInitUnicodeString(&name, variable);
    status = ExGetFirmwareEnvironmentVariable(&name, &PortGuid, sample, &size, NULL);
    if (NT_SUCCESS(status) &&
        (size != sizeof(*sample) || sample->Version != VITA_USB_PORT_VERSION)) {
        return STATUS_REVISION_MISMATCH;
    }
    return status;
}

// The port's status with its Power Delivery part. Reading this name is
// what lets the firmware run Power Delivery, because it tells the firmware
// that this driver polls fast enough. Firmware without it answers "not
// found"; the caller then stays on the first name.
static NTSTATUS ReadUsbPd(VITA_USB_PD_STATUS *sample)
{
    UNICODE_STRING name;
    ULONG size = sizeof(*sample);
    NTSTATUS status;

    RtlInitUnicodeString(&name, VITA_USB_PD_VARIABLE_NAME);
    status = ExGetFirmwareEnvironmentVariable(&name, &PortGuid, sample, &size, NULL);
    if (NT_SUCCESS(status) &&
        (size != sizeof(*sample) || sample->Version != VITA_USB_PD_VERSION)) {
        return STATUS_REVISION_MISMATCH;
    }
    return status;
}

// The latest status in the device's registry key, where it can be read
// from the card on another machine: VitaUsbPd (the VITA_USB_PD_STATUS
// words) and VitaUsbPdStatus.
static void SaveUsbPd(USB_PORT_CONTEXT *port, const VITA_USB_PD_STATUS *sample, NTSTATUS status, ULONG missed)
{
    UNICODE_STRING dataName = RTL_CONSTANT_STRING(L"VitaUsbPd");
    UNICODE_STRING statusName = RTL_CONSTANT_STRING(L"VitaUsbPdStatus");
    // The ALERT interrupt: how connecting it went, edges taken so far, and
    // messages that a slow read found without an edge (2: no longer trusted).
    UNICODE_STRING irqName = RTL_CONSTANT_STRING(L"VitaUsbIrq");
    UNICODE_STRING alertsName = RTL_CONSTANT_STRING(L"VitaUsbIrqAlerts");
    UNICODE_STRING missedName = RTL_CONSTANT_STRING(L"VitaUsbIrqMissed");
    ULONG value = (ULONG)status;
    ULONG irq = (ULONG)port->InterruptStatus;
    ULONG alerts = (ULONG)InterlockedCompareExchange(&port->Alerts, 0, 0);
    HANDLE key;

    if (port->Physical == NULL ||
        !NT_SUCCESS(IoOpenDeviceRegistryKey(port->Physical, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
        return;
    }
    ZwSetValueKey(key, &dataName, 0, REG_BINARY, (PVOID)sample, sizeof(*sample));
    ZwSetValueKey(key, &statusName, 0, REG_DWORD, &value, sizeof(value));
    ZwSetValueKey(key, &irqName, 0, REG_DWORD, &irq, sizeof(irq));
    ZwSetValueKey(key, &alertsName, 0, REG_DWORD, &alerts, sizeof(alerts));
    ZwSetValueKey(key, &missedName, 0, REG_DWORD, &missed, sizeof(missed));
    ZwClose(key);
}

// The firmware forgets that Windows runs only when it is told that Windows
// is switching off. Every other stop (a restart, sleep, this driver being
// replaced) keeps that note: without it the start after a restart with a
// charger in is taken for a charger start and ends on the charge screen.
// A firmware without the second name answers "not found": the old stop then.
static void StopSourcing(USB_PORT_CONTEXT *port)
{
    VITA_USB_PORT_STATUS sample = {0};
    BOOLEAN off = InterlockedCompareExchange(&port->PowerOff, 0, 0) != 0;
    NTSTATUS status = ReadUsbPort(off ? VITA_USB_PORT_STOP_NAME : VITA_USB_PORT_STOP_ON_NAME, &sample);
    if (!off && status == STATUS_VARIABLE_NOT_FOUND) {
        status = ReadUsbPort(VITA_USB_PORT_STOP_NAME, &sample);
    }
    if (NT_SUCCESS(status) && sample.State != VITA_USB_PORT_UNAVAILABLE &&
        sample.Reason != VITA_USB_PORT_STOPPED) {
        status = STATUS_DEVICE_POWER_FAILURE;
    }
    if (!NT_SUCCESS(status)) {
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL, "vitausbc: stop status=%08lx\n", (ULONG)status);
    }
}

static void LogUsbPort(PDEVICE_OBJECT device, const VITA_USB_PD_STATUS *sample, NTSTATUS status)
{
    PIO_ERROR_LOG_PACKET packet;

    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
              "vitausbc: status=%08lx state=%lu reason=%lu boot-cc=%lu watchdog-refreshes=%lu "
              "pd=%lu %lu mV %lu mA flags=%lx hard-resets=%lu\n",
              (ULONG)status, sample->State, sample->Reason, sample->BootCc, sample->Refreshes,
              sample->PdState, sample->Millivolts, sample->Milliamps, sample->Flags, sample->HardResets);

    packet = IoAllocateErrorLogEntry(device, sizeof(*packet) - sizeof(ULONG) + sizeof(*sample));
    if (packet != NULL) {
        // The System event log retains the firmware status even during OOBE.
        // An informational code of our own (event 1): with STATUS_SUCCESS
        // the log showed every status record as an error.
        packet->ErrorCode = (NTSTATUS)0x60000001L;
        packet->UniqueErrorValue = 1;
        packet->FinalStatus = status;
        packet->DumpDataSize = sizeof(*sample);
        RtlCopyMemory(packet->DumpData, sample, sizeof(*sample));
        IoWriteErrorLogEntry(packet);
    }
}

// With nothing attached the firmware alternates between offering and looking
// (SINK and WAIT_RD) about once a second, whatever the reason it carries (OK,
// or STOPPED after this driver restarted). That is one state to a reader:
// 0.3.1.0 logged and saved every flip, an event a second for ever. A change
// of the reason is still reported by the caller.
static BOOLEAN SameState(const VITA_USB_PD_STATUS *a, const VITA_USB_PD_STATUS *b)
{
    BOOLEAN idleA = a->State == VITA_USB_PORT_SINK || a->State == VITA_USB_PORT_WAIT_RD;
    BOOLEAN idleB = b->State == VITA_USB_PORT_SINK || b->State == VITA_USB_PORT_WAIT_RD;
    return a->State == b->State || (idleA && idleB);
}

static BOOLEAN PdActive(const VITA_USB_PD_STATUS *sample)
{
    return sample->State == VITA_USB_PORT_PD_WAIT || sample->State == VITA_USB_PORT_PD_SINK ||
           (sample->Flags & VITA_USB_PD_FLAG_DP_LIVE) != 0;
}

// Qualifying, verifying and sourcing VBUS keep the fast rate: the firmware
// advances and checks those states only when it is polled.
static LONG PollIntervalMs(NTSTATUS status, const VITA_USB_PD_STATUS *sample, BOOLEAN irq)
{
    if (!NT_SUCCESS(status) || sample->State == VITA_USB_PORT_UNAVAILABLE) {
        return POLL_ABSENT_MS;
    }
    // Power Delivery, or a DisplayPort adapter this end supplies. A partner
    // expects an answer within 24 to 30 ms, and the port controller
    // acknowledges its next message only after the last was read.
    if (PdActive(sample)) {
        // 0.3.3.0 and earlier polled every 3 ms for as long as a charger
        // with a contract stayed attached: 22% of a core at idle, with that
        // core's interrupts off inside each firmware call (trace of
        // December 21, 2026). Once the firmware says nothing is timed any
        // more, the ALERT edge announces the next message.
        if ((sample->Flags & (VITA_USB_PD_FLAG_QUIET | VITA_USB_PD_FLAG_ALERT)) == VITA_USB_PD_FLAG_QUIET) {
            // No interrupt, or the line is low for a reason of its own
            // and announces nothing: by time, inside a source's 24 ms.
            if (!irq || (sample->Flags & VITA_USB_PD_FLAG_HELD) != 0) {
                return VITA_USB_PD_QUIET_NO_IRQ_MS;
            }
            return sample->State == VITA_USB_PORT_PD_SINK ? VITA_USB_PD_QUIET_SINK_MS
                                                         : VITA_USB_PD_QUIET_SOURCE_MS;
        }
        return VITA_USB_PD_POLL_MS;
    }
    if (sample->State == VITA_USB_PORT_SINK && sample->Reason == VITA_USB_PORT_EXTERNAL_VBUS) {
        return POLL_CHARGING_MS;
    }
    if (sample->State == VITA_USB_PORT_SINK || sample->State == VITA_USB_PORT_WAIT_RD) {
        return POLL_IDLE_MS;
    }
    return POLL_INTERVAL_MS;
}

_Use_decl_annotations_
static BOOLEAN AlertInterrupt(PKINTERRUPT interrupt, PVOID context)
{
    USB_PORT_CONTEXT *port = context;

    UNREFERENCED_PARAMETER(interrupt);
    InterlockedIncrement(&port->Alerts);
    KeInsertQueueDpc(&port->AlertDpc, NULL, NULL);
    return TRUE;
}

_Use_decl_annotations_
static void AlertDeferred(PKDPC dpc, PVOID context, PVOID argument1, PVOID argument2)
{
    USB_PORT_CONTEXT *port = context;

    UNREFERENCED_PARAMETER(dpc);
    UNREFERENCED_PARAMETER(argument1);
    UNREFERENCED_PARAMETER(argument2);
    KeSetEvent(&port->Alert, IO_NO_INCREMENT, FALSE);
}

// The first interrupt among the device's resources, if the firmware's
// tables give it one. Without it the driver polls on timers alone.
static void ConnectAlert(USB_PORT_CONTEXT *port, PCM_RESOURCE_LIST translated)
{
    IO_CONNECT_INTERRUPT_PARAMETERS connect;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR found = NULL;

    port->Interrupt = NULL;
    port->InterruptStatus = STATUS_NOT_FOUND;
    if (translated == NULL || translated->Count == 0) {
        return;
    }
    for (ULONG index = 0; index < translated->List[0].PartialResourceList.Count; ++index) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR item = &translated->List[0].PartialResourceList.PartialDescriptors[index];
        if (item->Type == CmResourceTypeInterrupt) {
            found = item;
            break;
        }
    }
    if (found == NULL) {
        return;
    }

    RtlZeroMemory(&connect, sizeof(connect));
    connect.Version = CONNECT_FULLY_SPECIFIED;
    connect.FullySpecified.PhysicalDeviceObject = port->Physical;
    connect.FullySpecified.InterruptObject = &port->Interrupt;
    connect.FullySpecified.ServiceRoutine = AlertInterrupt;
    connect.FullySpecified.ServiceContext = port;
    connect.FullySpecified.SynchronizeIrql = (KIRQL)found->u.Interrupt.Level;
    connect.FullySpecified.ShareVector = found->ShareDisposition == CmResourceShareShared;
    connect.FullySpecified.Vector = found->u.Interrupt.Vector;
    connect.FullySpecified.Irql = (KIRQL)found->u.Interrupt.Level;
    connect.FullySpecified.InterruptMode =
        (found->Flags & CM_RESOURCE_INTERRUPT_LATCHED) != 0 ? Latched : LevelSensitive;
    connect.FullySpecified.ProcessorEnableMask = found->u.Interrupt.Affinity;
    port->InterruptStatus = IoConnectInterruptEx(&connect);
    if (!NT_SUCCESS(port->InterruptStatus)) {
        // The same line, looked up by the system from the device's resources.
        RtlZeroMemory(&connect, sizeof(connect));
        connect.Version = CONNECT_LINE_BASED;
        connect.LineBased.PhysicalDeviceObject = port->Physical;
        connect.LineBased.InterruptObject = &port->Interrupt;
        connect.LineBased.ServiceRoutine = AlertInterrupt;
        connect.LineBased.ServiceContext = port;
        port->InterruptStatus = IoConnectInterruptEx(&connect);
    }
    port->InterruptVersion = connect.Version;
    if (!NT_SUCCESS(port->InterruptStatus)) {
        port->Interrupt = NULL;
    }
}

static void DisconnectAlert(USB_PORT_CONTEXT *port)
{
    if (port->Interrupt != NULL) {
        IO_DISCONNECT_INTERRUPT_PARAMETERS disconnect;

        RtlZeroMemory(&disconnect, sizeof(disconnect));
        disconnect.Version = port->InterruptVersion;
        disconnect.ConnectionContext.InterruptObject = port->Interrupt;
        IoDisconnectInterruptEx(&disconnect);
        port->Interrupt = NULL;
        KeFlushQueuedDpcs();
    }
}

_Use_decl_annotations_
static void FastTick(PEX_TIMER timer, PVOID context)
{
    UNREFERENCED_PARAMETER(timer);
    KeSetEvent((PKEVENT)context, IO_NO_INCREMENT, FALSE);
}

_Use_decl_annotations_
static void PollUsbPort(PVOID context)
{
    PDEVICE_OBJECT device = context;
    USB_PORT_CONTEXT *port = device->DeviceExtension;
    // The timer's waits leave the ALERT edge out: at that pace it adds
    // nothing, and an edge can then never start reads back to back.
    PVOID ticking[] = { &port->Stop, &port->Wake, &port->Tick };
    PVOID quiet[] = { &port->Stop, &port->Wake, &port->Alert };
    LARGE_INTEGER interval;
    NTSTATUS lastStatus = STATUS_UNSUCCESSFUL;
    VITA_USB_PD_STATUS last = {0};
    BOOLEAN polling = FALSE;
    BOOLEAN usePd = TRUE;       // until the firmware says it has no such name
    LONG tickMs = 0;            // the timer's period while it runs
    ULONG fastFailures = 0;
    // The ALERT interrupt is trusted until slow reads twice find a message
    // already handled that no edge announced.
    BOOLEAN irq = port->Interrupt != NULL;
    BOOLEAN slowRead = FALSE;   // this read follows a quiet wait that timed out
    BOOLEAN edgeRead = FALSE;   // this read follows a wait the ALERT edge ended
    ULONG missed = 0;
    // Edges that ended a wait in the current second. 0.4.0.0 read at once
    // on every edge: with the line toggling that is one firmware call
    // after another, interrupts off in each (the Vita did not start with a
    // charger attached, December 21, 2026).
    ULONG edges = 0;
    ULONGLONG edgesSince = KeQueryInterruptTime();
    // The system clock ticks every 15.6 ms: a 3 ms poll needs its own
    // high-resolution timer. Without one the poll stays slow, and the
    // firmware is then read by the first name, which keeps Power Delivery off.
    PEX_TIMER timer = ExAllocateTimer(FastTick, &port->Tick, EX_TIMER_HIGH_RESOLUTION);

    if (timer == NULL) {
        usePd = FALSE;
    }
    interval.QuadPart = -POLL_INTERVAL_MS * 10000LL;
    while (KeReadStateEvent(&port->Stop) == 0) {
        BOOLEAN awake = InterlockedCompareExchange(&port->Awake, 0, 0) != 0;
        LONG wantMs = POLL_INTERVAL_MS;

        if (awake) {
            VITA_USB_PD_STATUS sample = {0};
            NTSTATUS status = usePd ? ReadUsbPd(&sample) : STATUS_VARIABLE_NOT_FOUND;

            if (usePd && status == STATUS_VARIABLE_NOT_FOUND) {
                usePd = FALSE;
            }
            if (!usePd) {
                status = ReadUsbPort(VITA_USB_PORT_VARIABLE_NAME, (VITA_USB_PORT_STATUS *)&sample);
            }
            if (!NT_SUCCESS(status) && tickMs != 0 && ++fastFailures <= 100) {
                // One busy firmware call must not slow the poll down in the
                // middle of a Power Delivery exchange: ask again at the next
                // tick, and report only a failure that lasts.
                wantMs = tickMs;
            } else {
                BOOLEAN report = FALSE;

                if (NT_SUCCESS(status)) {
                    fastFailures = 0;
                }
                if (edgeRead && irq) {
                    ULONGLONG now = KeQueryInterruptTime();

                    if (now - edgesSince >= 10000000ULL) {
                        edgesSince = now;
                        edges = 0;
                    }
                    // A Power Delivery exchange is a handful of messages.
                    // More edges than that in a second is a line that
                    // cannot be trusted: by time from here on.
                    if (++edges > ALERT_EDGES_PER_SECOND) {
                        irq = FALSE;
                        missed |= ALERT_STORM;
                        report = TRUE;
                    }
                }
                // A slow read that finds an offer, a contract or a reset
                // made since the last one, with no edge taken meanwhile:
                // the interrupt did not announce it.
                if (slowRead && irq && NT_SUCCESS(status) && NT_SUCCESS(lastStatus) &&
                    PdActive(&sample) && PdActive(&last) && KeReadStateEvent(&port->Alert) == 0 &&
                    (sample.CapsSeen != last.CapsSeen || sample.Contracts != last.Contracts ||
                     sample.HardResets != last.HardResets)) {
                    if ((++missed & 0xFF) >= 2) {
                        irq = FALSE;
                    }
                    report = TRUE;
                }
                // ALERT only says "read again": not a change worth a record.
                if (report || !polling || status != lastStatus ||
                    !SameState(&sample, &last) || sample.Reason != last.Reason ||
                    sample.Millivolts != last.Millivolts ||
                    ((sample.Flags ^ last.Flags) & ~(VITA_USB_PD_FLAG_ALERT | VITA_USB_PD_FLAG_HELD)) != 0 ||
                    sample.HardResets != last.HardResets ||
                    (sample.Refreshes > 1 && last.Refreshes <= 1)) {
                    LogUsbPort(device, &sample, status);
                    SaveUsbPd(port, &sample, status, missed);
                }
                last = sample;
                lastStatus = status;
                wantMs = PollIntervalMs(status, &sample, irq);
                // After a read the edge started, one timer period before
                // the edge may start another: what follows a message (the
                // result of the answer, the next message) comes within
                // milliseconds, and no edge can bring reads closer together
                // than the fast poll's.
                if (edgeRead && wantMs > (LONG)VITA_USB_PD_POLL_MS) {
                    wantMs = VITA_USB_PD_POLL_MS;
                }
            }
            polling = TRUE;
        } else if (polling) {
            StopSourcing(port);
            polling = FALSE;
        }

        slowRead = FALSE;
        edgeRead = FALSE;
        if (awake && wantMs <= (LONG)VITA_USB_PD_QUIET_NO_IRQ_MS) {
            if (tickMs != wantMs) {
                ExSetTimer(timer, -(LONGLONG)wantMs * 10000, (LONGLONG)wantMs * 10000, NULL);
                tickMs = wantMs;
            }
            KeWaitForMultipleObjects(RTL_NUMBER_OF(ticking), ticking, WaitAny, Executive, KernelMode,
                                     FALSE, NULL, NULL);
        } else {
            NTSTATUS waited;
            // The edge ends only the wait of a quiet port, and only while
            // the line is trusted.
            BOOLEAN useEdge = awake && irq && NT_SUCCESS(lastStatus) && PdActive(&last) &&
                              (last.Flags & VITA_USB_PD_FLAG_QUIET) != 0;

            if (tickMs != 0) {
                ExCancelTimer(timer, NULL);
                KeClearEvent(&port->Tick);
                tickMs = 0;
            }
            interval.QuadPart = -(LONGLONG)wantMs * 10000LL;
            waited = KeWaitForMultipleObjects(useEdge ? 3 : 2, quiet, WaitAny, Executive, KernelMode,
                                              FALSE, awake ? &interval : NULL, NULL);
            slowRead = useEdge && waited == STATUS_TIMEOUT;
            edgeRead = useEdge && waited == STATUS_WAIT_2;
        }
    }
    if (timer != NULL) {
        ExDeleteTimer(timer, TRUE, TRUE, NULL);
    }
    if (polling) {
        StopSourcing(port);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS StartWorker(PDEVICE_OBJECT device)
{
    USB_PORT_CONTEXT *port = device->DeviceExtension;
    OBJECT_ATTRIBUTES attributes;

    if (port->Worker != NULL) {
        return STATUS_SUCCESS;
    }
    KeClearEvent(&port->Stop);
    InterlockedExchange(&port->Awake, TRUE);
    InitializeObjectAttributes(&attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    return PsCreateSystemThread(&port->Worker, SYNCHRONIZE, &attributes, NULL, NULL, PollUsbPort, device);
}

static void StopWorker(USB_PORT_CONTEXT *port)
{
    if (port->Worker != NULL) {
        KeSetEvent(&port->Stop, IO_NO_INCREMENT, FALSE);
        ZwWaitForSingleObject(port->Worker, FALSE, NULL);
        ZwClose(port->Worker);
        port->Worker = NULL;
    }
}

_Use_decl_annotations_
static NTSTATUS CompleteStart(PDEVICE_OBJECT device, PIRP irp, PVOID context)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(irp);
    KeSetEvent((PKEVENT)context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

_Use_decl_annotations_
static NTSTATUS CompletePower(PDEVICE_OBJECT device, PIRP irp, PVOID context)
{
    USB_PORT_CONTEXT *port = context;
    UNREFERENCED_PARAMETER(device);

    if (irp->PendingReturned) {
        IoMarkIrpPending(irp);
    }
    IoReleaseRemoveLock(&port->RemoveLock, irp);
    return STATUS_CONTINUE_COMPLETION;
}

_Use_decl_annotations_
static NTSTATUS CompleteWake(PDEVICE_OBJECT device, PIRP irp, PVOID context)
{
    USB_PORT_CONTEXT *port = context;

    if (NT_SUCCESS(irp->IoStatus.Status)) {
        InterlockedExchange(&port->Awake, TRUE);
        KeSetEvent(&port->Wake, IO_NO_INCREMENT, FALSE);
    }
    return CompletePower(device, irp, context);
}

static NTSTATUS FinishRequest(PIRP irp, NTSTATUS status)
{
    irp->IoStatus.Status = status;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

_Use_decl_annotations_
static NTSTATUS DispatchPower(PDEVICE_OBJECT device, PIRP irp)
{
    USB_PORT_CONTEXT *port = device->DeviceExtension;
    PIO_STACK_LOCATION request = IoGetCurrentIrpStackLocation(irp);
    BOOLEAN wake = FALSE;
    NTSTATUS status = IoAcquireRemoveLock(&port->RemoveLock, irp);
    if (!NT_SUCCESS(status)) {
        return FinishRequest(irp, status);
    }

    if (request->MinorFunction == IRP_MN_SET_POWER) {
        if (request->Parameters.Power.Type == DevicePowerState) {
            wake = request->Parameters.Power.State.DeviceState == PowerDeviceD0;
        } else {
            POWER_ACTION action = request->Parameters.Power.ShutdownType;

            wake = request->Parameters.Power.State.SystemState == PowerSystemWorking;
            // A hibernation switches the Vita off too.
            InterlockedExchange(&port->PowerOff,
                                !wake && (action == PowerActionShutdown || action == PowerActionShutdownOff ||
                                          action == PowerActionHibernate));
        }
        if (!wake) {
            InterlockedExchange(&port->Awake, FALSE);
            KeSetEvent(&port->Wake, IO_NO_INCREMENT, FALSE);
        }
    }
    IoCopyCurrentIrpStackLocationToNext(irp);
    IoSetCompletionRoutine(irp, wake ? CompleteWake : CompletePower, port, TRUE, TRUE, TRUE);
    return PoCallDriver(port->LowerDevice, irp);
}

_Use_decl_annotations_
static NTSTATUS DispatchPnp(PDEVICE_OBJECT device, PIRP irp)
{
    USB_PORT_CONTEXT *port = device->DeviceExtension;
    PDEVICE_OBJECT lower = port->LowerDevice;
    PIO_STACK_LOCATION request = IoGetCurrentIrpStackLocation(irp);
    UCHAR minor = request->MinorFunction;
    NTSTATUS status = IoAcquireRemoveLock(&port->RemoveLock, irp);

    if (!NT_SUCCESS(status)) {
        return FinishRequest(irp, status);
    }
    switch (minor) {
    case IRP_MN_START_DEVICE: {
        KEVENT started;

        KeInitializeEvent(&started, NotificationEvent, FALSE);
        IoCopyCurrentIrpStackLocationToNext(irp);
        IoSetCompletionRoutine(irp, CompleteStart, &started, TRUE, TRUE, TRUE);
        if (IoCallDriver(lower, irp) == STATUS_PENDING) {
            KeWaitForSingleObject(&started, Executive, KernelMode, FALSE, NULL);
        }
        status = irp->IoStatus.Status;
        if (NT_SUCCESS(status)) {
            if (port->Worker == NULL) {
                ConnectAlert(port, request->Parameters.StartDevice.AllocatedResourcesTranslated);
            }
            status = StartWorker(device);
            if (!NT_SUCCESS(status)) {
                DisconnectAlert(port);
            }
        }
        IoReleaseRemoveLock(&port->RemoveLock, irp);
        return FinishRequest(irp, status);
    }
    case IRP_MN_STOP_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
        StopWorker(port);
        DisconnectAlert(port);
        irp->IoStatus.Status = STATUS_SUCCESS;
        break;

    case IRP_MN_REMOVE_DEVICE:
        StopWorker(port);
        DisconnectAlert(port);
        IoReleaseRemoveLockAndWait(&port->RemoveLock, irp);
        irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(irp);
        status = IoCallDriver(lower, irp);
        IoDetachDevice(lower);
        IoDeleteDevice(device);
        return status;

    case IRP_MN_QUERY_STOP_DEVICE:
    case IRP_MN_CANCEL_STOP_DEVICE:
    case IRP_MN_QUERY_REMOVE_DEVICE:
    case IRP_MN_CANCEL_REMOVE_DEVICE:
        irp->IoStatus.Status = STATUS_SUCCESS;
        break;
    }

    IoSkipCurrentIrpStackLocation(irp);
    status = IoCallDriver(lower, irp);
    IoReleaseRemoveLock(&port->RemoveLock, irp);
    return status;
}

_Use_decl_annotations_
static NTSTATUS AddUsbPort(PDRIVER_OBJECT driver, PDEVICE_OBJECT physical)
{
    USB_PORT_CONTEXT *port;
    PDEVICE_OBJECT device;
    NTSTATUS status = IoCreateDevice(driver, sizeof(*port), NULL,
                                     FILE_DEVICE_CONTROLLER, FILE_DEVICE_SECURE_OPEN, FALSE, &device);

    if (!NT_SUCCESS(status)) {
        return status;
    }
    port = device->DeviceExtension;
    IoInitializeRemoveLock(&port->RemoveLock, USB_PORT_LOCK_TAG, 0, 0);
    KeInitializeEvent(&port->Stop, NotificationEvent, FALSE);
    KeInitializeEvent(&port->Wake, SynchronizationEvent, FALSE);
    KeInitializeEvent(&port->Tick, SynchronizationEvent, FALSE);
    KeInitializeEvent(&port->Alert, SynchronizationEvent, FALSE);
    KeInitializeDpc(&port->AlertDpc, AlertDeferred, port);
    port->InterruptStatus = STATUS_NOT_FOUND;
    port->Physical = physical;
    status = IoAttachDeviceToDeviceStackSafe(device, physical, &port->LowerDevice);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(device);
        return status;
    }

    device->Flags |= port->LowerDevice->Flags & (DO_POWER_PAGABLE | DO_POWER_INRUSH);
    device->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
static NTSTATUS RejectRequest(PDEVICE_OBJECT device, PIRP irp)
{
    UNREFERENCED_PARAMETER(device);
    return FinishRequest(irp, STATUS_INVALID_DEVICE_REQUEST);
}

_Use_decl_annotations_
static void UnloadDriver(PDRIVER_OBJECT driver)
{
    // PnP removes all device stacks and joins their workers before unload.
    UNREFERENCED_PARAMETER(driver);
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registryPath)
{
    UNREFERENCED_PARAMETER(registryPath);
    for (ULONG major = 0; major <= IRP_MJ_MAXIMUM_FUNCTION; ++major) {
        driver->MajorFunction[major] = RejectRequest;
    }
    driver->MajorFunction[IRP_MJ_PNP] = DispatchPnp;
    driver->MajorFunction[IRP_MJ_POWER] = DispatchPower;
    driver->DriverExtension->AddDevice = AddUsbPort;
    driver->DriverUnload = UnloadDriver;
    return STATUS_SUCCESS;
}
