/*++

Module Name:

    driver.c

Abstract:

    DriverEntry, SpbCx controller setup, and PnP hardware mapping for the
    Rockchip SPI controller.

Environment:

    Kernel mode.

--*/

#include "rk3xspi.h"
#include <ntstrsafe.h>
#include "../../include/rk_soc_km.h"
#include "spi_soc.h"

static EVT_WDF_IO_IN_CALLER_CONTEXT Rk3xSpiIoInCallerContext;

_Use_decl_annotations_
static VOID
Rk3xSpiIoInCallerContext(WDFDEVICE Device, WDFREQUEST Request)
{
    WDF_REQUEST_PARAMETERS params;
    NTSTATUS status;

    WDF_REQUEST_PARAMETERS_INIT(&params);
    WdfRequestGetParameters(Request, &params);

    if ((params.Type != WdfRequestTypeDeviceControl &&
         params.Type != WdfRequestTypeDeviceControlInternal) ||
        params.Parameters.DeviceIoControl.IoControlCode != IOCTL_SPB_FULL_DUPLEX) {
        WdfRequestComplete(Request, STATUS_NOT_SUPPORTED);
        return;
    }

    status = SpbRequestCaptureIoOtherTransferList((SPBREQUEST)Request);
    if (NT_SUCCESS(status)) {
        status = WdfDeviceEnqueueRequest(Device, Request);
    }
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
    }
}

#ifdef ALLOC_PRAGMA
#pragma alloc_text(INIT, DriverEntry)
#pragma alloc_text(PAGE, Rk3xSpiEvtDeviceAdd)
#pragma alloc_text(PAGE, Rk3xSpiEvtPrepareHardware)
#pragma alloc_text(PAGE, Rk3xSpiEvtReleaseHardware)
#endif

_Use_decl_annotations_
NTSTATUS
DriverEntry(
    PDRIVER_OBJECT DriverObject,
    PUNICODE_STRING RegistryPath
    )
{
    WDF_DRIVER_CONFIG config;
    WDF_OBJECT_ATTRIBUTES attributes;
    NTSTATUS status;

    RkLog(RK_DBG_INFO, "DriverEntry\n");

    WDF_DRIVER_CONFIG_INIT(&config, Rk3xSpiEvtDeviceAdd);
    config.DriverPoolTag = RK3XSPI_POOL_TAG;

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);

    status = WdfDriverCreate(DriverObject, RegistryPath, &attributes, &config,
                             WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        RkLog(RK_DBG_ERROR, "WdfDriverCreate failed 0x%08x\n", status);
    }
    return status;
}

_Use_decl_annotations_
NTSTATUS
Rk3xSpiEvtDeviceAdd(
    WDFDRIVER Driver,
    PWDFDEVICE_INIT DeviceInit
    )
{
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCallbacks;
    SPB_CONTROLLER_CONFIG spbConfig;
    WDFDEVICE device;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);

    PAGED_CODE();

    status = SpbDeviceInitConfig(DeviceInit);
    if (!NT_SUCCESS(status)) {
        RkLog(RK_DBG_ERROR, "SpbDeviceInitConfig failed 0x%08x\n", status);
        return status;
    }

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCallbacks);
    pnpCallbacks.EvtDevicePrepareHardware = Rk3xSpiEvtPrepareHardware;
    pnpCallbacks.EvtDeviceReleaseHardware = Rk3xSpiEvtReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCallbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, RK3XSPI_CONTEXT);

    status = WdfDeviceCreate(&DeviceInit, &attributes, &device);
    if (!NT_SUCCESS(status)) {
        RkLog(RK_DBG_ERROR, "WdfDeviceCreate failed 0x%08x\n", status);
        return status;
    }

    KeInitializeEvent(&GetControllerContext(device)->XferEvent, NotificationEvent, FALSE);

    SPB_CONTROLLER_CONFIG_INIT(&spbConfig);
    spbConfig.ControllerDispatchType = WdfIoQueueDispatchSequential;
    spbConfig.PowerManaged = WdfTrue;
    spbConfig.EvtSpbTargetConnect = Rk3xSpiEvtTargetConnect;
    spbConfig.EvtSpbIoRead = Rk3xSpiEvtIoRead;
    spbConfig.EvtSpbIoWrite = Rk3xSpiEvtIoWrite;
    spbConfig.EvtSpbIoSequence = Rk3xSpiEvtIoSequence;

    status = SpbDeviceInitialize(device, &spbConfig);
    if (!NT_SUCCESS(status)) {
        RkLog(RK_DBG_ERROR, "SpbDeviceInitialize failed 0x%08x\n", status);
        return status;
    }

    //
    // The full-duplex IOCTL path is not part of SPB_CONTROLLER_CONFIG: SpbCx
    // takes the "other" callback through its own setter, after the controller
    // has been initialized.
    //
    SpbControllerSetIoOtherCallback(device, Rk3xSpiEvtIoOther, Rk3xSpiIoInCallerContext);

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
Rk3xSpiEvtPrepareHardware(
    WDFDEVICE Device,
    WDFCMRESLIST ResourcesRaw,
    WDFCMRESLIST ResourcesTranslated
    )
{
    PRK3XSPI_CONTEXT ctx = GetControllerContext(Device);
    ULONG count;
    BOOLEAN memoryFound = FALSE;
    BOOLEAN interruptFound = FALSE;
    ULONG i;
    WCHAR ids[RK_SOC_HWID_CHARS];
    ULONG idChars = 0;
    int hid = -1;

    PAGED_CODE();

    ctx->Interrupt = NULL;

    //
    // RKCP3003 is an SPI controller on RK3576 and an I2S controller on
    // RK3588 (spi_soc.h): map the window only for a pair the table knows.
    //
    if (NT_SUCCESS(RkSocQueryHardwareIds(WdfDeviceWdmGetPhysicalDevice(Device), ids, &idChars))) {
        hid = RkSocMatchHid((const RK_SOC_WCHAR *)ids, idChars, SpiSocHids,
                            (unsigned int)SPI_SOC_HID_COUNT);
    }

    count = WdfCmResourceListGetCount(ResourcesTranslated);
    for (i = 0; i < count; i += 1) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc =
            WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc == NULL) {
            continue;
        }
        if (desc->Type == CmResourceTypeMemory && !memoryFound) {
            if ((hid < 0) ||
                (SpiSocFind(SpiSocHids[hid],
                            (unsigned long long)desc->u.Memory.Start.QuadPart) == NULL)) {
                WCHAR text[160];

                (VOID)RtlStringCchPrintfW(text, ARRAYSIZE(text),
                    L"rk3xspi: not started: %S at 0x%I64X is not an SPI controller "
                    L"this driver knows; nothing was mapped",
                    (hid >= 0) ? SpiSocHids[hid] : "unknown hardware ID",
                    desc->u.Memory.Start.QuadPart);
                RkSocLogRefusal(WdfDeviceWdmGetDeviceObject(Device), STATUS_NOT_SUPPORTED, text);
                return STATUS_NOT_SUPPORTED;
            }
            ctx->RegsPhysical = desc->u.Memory.Start;
            ctx->RegsLength = desc->u.Memory.Length;
            ctx->Regs = (volatile UCHAR *)MmMapIoSpaceEx(desc->u.Memory.Start,
                                                         desc->u.Memory.Length,
                                                         PAGE_READWRITE | PAGE_NOCACHE);
            if (ctx->Regs == NULL) {
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            memoryFound = TRUE;
        } else if (desc->Type == CmResourceTypeInterrupt && !interruptFound) {
            //
            // The RX-threshold interrupt (GIC SPI 117 on SPI1). Created here
            // so a _CRS without one still starts, polled; the framework
            // deletes interrupts made in PrepareHardware after
            // ReleaseHardware.
            //
            WDF_INTERRUPT_CONFIG config;
            NTSTATUS status;

            WDF_INTERRUPT_CONFIG_INIT(&config, Rk3xSpiEvtInterruptIsr, Rk3xSpiEvtInterruptDpc);
            config.InterruptRaw = WdfCmResourceListGetDescriptor(ResourcesRaw, i);
            config.InterruptTranslated = desc;
            status = WdfInterruptCreate(Device, &config, WDF_NO_OBJECT_ATTRIBUTES,
                                        &ctx->Interrupt);
            if (!NT_SUCCESS(status)) {
                RkLog(RK_DBG_ERROR, "WdfInterruptCreate failed 0x%08x, polling\n", status);
                ctx->Interrupt = NULL;
            }
            interruptFound = TRUE;
        }
    }

    if (!memoryFound) {
        RkLog(RK_DBG_ERROR, "no memory resource in _CRS\n");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Rk3xSpiHwInit(ctx);

    RkLog(RK_DBG_INFO, "PrepareHardware @ 0x%llx version 0x%08x fifo %u %s\n",
          ctx->RegsPhysical.QuadPart, ctx->Version, ctx->FifoLen,
          ctx->Interrupt != NULL ? "interrupt" : "polled");
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
Rk3xSpiEvtReleaseHardware(
    WDFDEVICE Device,
    WDFCMRESLIST ResourcesTranslated
    )
{
    PRK3XSPI_CONTEXT ctx = GetControllerContext(Device);

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    PAGED_CODE();

    ctx->Interrupt = NULL;   // deleted by the framework
    if (ctx->Regs != NULL) {
        MmUnmapIoSpace((PVOID)ctx->Regs, ctx->RegsLength);
        ctx->Regs = NULL;
    }
    return STATUS_SUCCESS;
}
