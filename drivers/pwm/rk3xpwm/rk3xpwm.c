/** @file
 *
 *  rk3xpwm: Windows' PWM interface (Windows.Devices.Pwm, and the IOCTLs of
 *  pwm.h) for the RK3588's PWM channels on the Indiedroid Nova's 40-pin
 *  header.  Interface and rules: Microsoft's "PWM driver for an on-SoC PWM
 *  module".
 *
 *  One device (ACPI\RKCP3008, HeaderGpio.asl) per channel: a controller
 *  with one pin, number 0.  The channels have a period each, and a Windows
 *  controller has one period for all its pins, so this way every header pin
 *  can have its own frequency.
 *
 *  The firmware runs the clocks and describes the channel:
 *    PNAM  the name programs find the controller by ("PWM12")
 *    RATE  its clock in kHz
 *    PMUX  (1) gives the header pin to the channel, (0) back to the GPIO
 *  The pin is a GPIO until a program starts the PWM, and again as soon as
 *  that program closes it, ends or crashes.  Stopped but open, it stays the
 *  channel's and rests at the inactive level.
 *
 *  Copyright (c) 2026, Notime2d8
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 **/

#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <initguid.h>   // the GUID and the property keys are defined here
#include <devpkey.h>
#include <acpiioct.h>
#include <pwm.h>
#include <pwmutil.h>

#define PWM_RD(Ctx, Offset)         READ_REGISTER_ULONG ((volatile ULONG *)((PUCHAR)(Ctx) + (Offset)))
#define PWM_WR(Ctx, Offset, Value)  WRITE_REGISTER_ULONG ((volatile ULONG *)((PUCHAR)(Ctx) + (Offset)), (Value))
#define PWM_STALL_US(Us)            KeStallExecutionProcessor (Us)
#include "pwm_hw.h"

#define PWM_REGISTERS   0x10
#define PWM_NAME_CHARS  16

typedef struct {
  WDFDEVICE      Device;
  WDFWAITLOCK    Lock;            // everything below
  PVOID          Registers;       // null: no hardware now
  ULONG          RateKhz;
  PWM_WAVE       Wave;
  BOOLEAN        Started;         // as the program left it, kept over sleep
  BOOLEAN        Running;         // the channel is enabled
  BOOLEAN        PinTaken;        // PMUX (1)
  BOOLEAN        ControllerWriter;
  BOOLEAN        PinWriter;
} PWM_DEVICE, *PPWM_DEVICE;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME (PWM_DEVICE, PwmGetDevice)

typedef struct {
  BOOLEAN    IsPin;
  BOOLEAN    IsWriter;
} PWM_FILE, *PPWM_FILE;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME (PWM_FILE, PwmGetFile)

DRIVER_INITIALIZE                   DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD           PwmEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE     PwmEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE     PwmEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY             PwmEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT              PwmEvtD0Exit;
EVT_WDF_DEVICE_FILE_CREATE          PwmEvtFileCreate;
EVT_WDF_FILE_CLOSE                  PwmEvtFileClose;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL  PwmEvtIoDeviceControl;

// ---------------------------------------------------------------------------
// ACPI

typedef struct {
  ACPI_EVAL_OUTPUT_BUFFER    Header;
  UCHAR                      More[64];
} PWM_ACPI_OUT;

static NTSTATUS
PwmAcpiEval (
  _In_ WDFDEVICE           Device,
  _In_reads_ (4) const char *Method,
  _In_opt_ const ULONG     *Argument,
  _Out_ PWM_ACPI_OUT       *Out
  )
{
  ACPI_EVAL_INPUT_BUFFER_SIMPLE_INTEGER  In;
  WDF_MEMORY_DESCRIPTOR                  InDesc;
  WDF_MEMORY_DESCRIPTOR                  OutDesc;
  ULONG_PTR                              Bytes = 0;
  NTSTATUS                               Status;

  RtlZeroMemory (&In, sizeof (In));
  RtlZeroMemory (Out, sizeof (*Out));
  RtlCopyMemory (In.MethodName, Method, 4);
  if (Argument != NULL) {
    In.Signature       = ACPI_EVAL_INPUT_BUFFER_SIMPLE_INTEGER_SIGNATURE;
    In.IntegerArgument = *Argument;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER (&InDesc, &In, sizeof (In));
  } else {
    In.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER (&InDesc, &In, sizeof (ACPI_EVAL_INPUT_BUFFER));
  }

  WDF_MEMORY_DESCRIPTOR_INIT_BUFFER (&OutDesc, Out, sizeof (*Out));
  Status = WdfIoTargetSendIoctlSynchronously (
             WdfDeviceGetIoTarget (Device),
             NULL,
             IOCTL_ACPI_EVAL_METHOD,
             &InDesc,
             &OutDesc,
             NULL,
             &Bytes
             );
  if (NT_SUCCESS (Status) && (Argument == NULL) &&
      ((Bytes < sizeof (ACPI_EVAL_OUTPUT_BUFFER)) || (Out->Header.Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE) ||
       (Out->Header.Count < 1)))
  {
    Status = STATUS_ACPI_INVALID_DATA;
  }

  return Status;
}

// The header pin's function: the channel's, or the GPIO's.
static NTSTATUS
PwmTakePin (
  _In_ PPWM_DEVICE  Dev,
  _In_ BOOLEAN      Take
  )
{
  PWM_ACPI_OUT  Out;
  ULONG         Argument = Take ? 1 : 0;
  NTSTATUS      Status;

  if (Dev->PinTaken == Take) {
    return STATUS_SUCCESS;
  }

  Status = PwmAcpiEval (Dev->Device, "PMUX", &Argument, &Out);
  if (NT_SUCCESS (Status)) {
    Dev->PinTaken = Take;
  }

  return Status;
}

// ---------------------------------------------------------------------------
// The channel, under Dev->Lock

static NTSTATUS
PwmRun (
  _In_ PPWM_DEVICE  Dev
  )
{
  NTSTATUS  Status;

  if (Dev->Running) {
    return STATUS_SUCCESS;
  }

  if (Dev->Registers == NULL) {
    return STATUS_DEVICE_NOT_READY;
  }

  // The pin changes hands at the inactive level, then the wave begins.
  PwmHwPrepare (Dev->Registers, &Dev->Wave, Dev->RateKhz);
  Status = PwmTakePin (Dev, TRUE);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  PwmHwEnable (Dev->Registers, &Dev->Wave);
  Dev->Running = TRUE;
  return STATUS_SUCCESS;
}

static VOID
PwmHalt (
  _In_ PPWM_DEVICE  Dev
  )
{
  if (Dev->Running && (Dev->Registers != NULL)) {
    PwmHwDisable (Dev->Registers, &Dev->Wave);
  }

  Dev->Running = FALSE;
}

static VOID
PwmChanged (
  _In_ PPWM_DEVICE  Dev
  )
{
  if (Dev->Running && (Dev->Registers != NULL)) {
    PwmHwUpdate (Dev->Registers, &Dev->Wave, Dev->RateKhz);
  }
}

// ---------------------------------------------------------------------------
// Opening and closing

VOID
PwmEvtFileCreate (
  _In_ WDFDEVICE      Device,
  _In_ WDFREQUEST     Request,
  _In_ WDFFILEOBJECT  FileObject
  )
{
  PPWM_DEVICE             Dev  = PwmGetDevice (Device);
  PPWM_FILE               File = PwmGetFile (FileObject);
  PUNICODE_STRING         Name = WdfFileObjectGetFileName (FileObject);
  WDF_REQUEST_PARAMETERS  Parameters;
  ULONG                   PinNumber = 0;
  PBOOLEAN                Writer;
  NTSTATUS                Status = STATUS_SUCCESS;

  if (Name == NULL) {
    WdfRequestComplete (Request, STATUS_INVALID_DEVICE_REQUEST);
    return;
  }

  if (Name->Length > 0) {
    Status = PwmParsePinPath (Name, &PinNumber);
    if (NT_SUCCESS (Status) && (PinNumber != 0)) {
      Status = STATUS_NO_SUCH_FILE;
    }

    if (!NT_SUCCESS (Status)) {
      WdfRequestComplete (Request, Status);
      return;
    }

    File->IsPin = TRUE;
  }

  WDF_REQUEST_PARAMETERS_INIT (&Parameters);
  WdfRequestGetParameters (Request, &Parameters);

  // Many readers, one writer.  The share access has no part in it.
  if ((Parameters.Parameters.Create.SecurityContext->DesiredAccess & (FILE_WRITE_DATA | GENERIC_WRITE | GENERIC_ALL)) != 0) {
    Writer = File->IsPin ? &Dev->PinWriter : &Dev->ControllerWriter;
    WdfWaitLockAcquire (Dev->Lock, NULL);
    if (*Writer) {
      Status = STATUS_SHARING_VIOLATION;
    } else {
      *Writer        = TRUE;
      File->IsWriter = TRUE;
    }

    WdfWaitLockRelease (Dev->Lock);
  }

  WdfRequestComplete (Request, Status);
}

// The writer is gone: back to the defaults, and the pin to the GPIO.
VOID
PwmEvtFileClose (
  _In_ WDFFILEOBJECT  FileObject
  )
{
  PPWM_DEVICE  Dev  = PwmGetDevice (WdfFileObjectGetDevice (FileObject));
  PPWM_FILE    File = PwmGetFile (FileObject);

  if (!File->IsWriter) {
    return;
  }

  WdfWaitLockAcquire (Dev->Lock, NULL);
  if (File->IsPin) {
    PwmHalt (Dev);
    (VOID)PwmTakePin (Dev, FALSE);
    Dev->Started         = FALSE;
    Dev->Wave.Percentage = 0;
    Dev->Wave.ActiveLow  = FALSE;
    Dev->PinWriter       = FALSE;
  } else {
    Dev->Wave.PeriodPs = PWM_MIN_PERIOD_PS;
    PwmChanged (Dev);
    Dev->ControllerWriter = FALSE;
  }

  WdfWaitLockRelease (Dev->Lock);
}

// ---------------------------------------------------------------------------
// Requests

static NTSTATUS
PwmControllerIoctl (
  _In_ PPWM_DEVICE  Dev,
  _In_ WDFREQUEST   Request,
  _In_ ULONG        Code,
  _Out_ size_t      *Done
  )
{
  NTSTATUS                                  Status;
  PWM_CONTROLLER_GET_INFO_OUTPUT            *Info;
  PWM_CONTROLLER_GET_ACTUAL_PERIOD_OUTPUT   *Actual;
  PWM_CONTROLLER_SET_DESIRED_PERIOD_INPUT   *Desired;
  PWM_CONTROLLER_SET_DESIRED_PERIOD_OUTPUT  *Result;
  PWM_PERIOD                                Period;

  *Done = 0;
  switch (Code) {
    case IOCTL_PWM_CONTROLLER_GET_INFO:
      Status = WdfRequestRetrieveOutputBuffer (Request, sizeof (*Info), &Info, NULL);
      if (NT_SUCCESS (Status)) {
        RtlZeroMemory (Info, sizeof (*Info));
        Info->Size          = sizeof (*Info);
        Info->PinCount      = 1;
        Info->MinimumPeriod = PWM_MIN_PERIOD_PS;
        Info->MaximumPeriod = PWM_MAX_PERIOD_PS;
        *Done               = sizeof (*Info);
      }

      return Status;

    case IOCTL_PWM_CONTROLLER_GET_ACTUAL_PERIOD:
      Status = WdfRequestRetrieveOutputBuffer (Request, sizeof (*Actual), &Actual, NULL);
      if (NT_SUCCESS (Status)) {
        Actual->ActualPeriod = PwmCyclesToPs (PwmPeriodCycles (Dev->Wave.PeriodPs, Dev->RateKhz), Dev->RateKhz);
        *Done                = sizeof (*Actual);
      }

      return Status;

    case IOCTL_PWM_CONTROLLER_SET_DESIRED_PERIOD:
      Status = WdfRequestRetrieveInputBuffer (Request, sizeof (*Desired), &Desired, NULL);
      if (NT_SUCCESS (Status)) {
        Status = WdfRequestRetrieveOutputBuffer (Request, sizeof (*Result), &Result, NULL);
      }

      if (!NT_SUCCESS (Status)) {
        return Status;
      }

      Period = Desired->DesiredPeriod;   // buffered: input and output are one
      if ((Period < PWM_MIN_PERIOD_PS) || (Period > PWM_MAX_PERIOD_PS)) {
        return STATUS_INVALID_PARAMETER;
      }

      if (Dev->Wave.PeriodPs != Period) {
        Dev->Wave.PeriodPs = Period;
        PwmChanged (Dev);
      }

      Result->ActualPeriod = PwmCyclesToPs (PwmPeriodCycles (Period, Dev->RateKhz), Dev->RateKhz);
      *Done                = sizeof (*Result);
      return STATUS_SUCCESS;

    default:
      return STATUS_INVALID_DEVICE_REQUEST;
  }
}

static NTSTATUS
PwmPinIoctl (
  _In_ PPWM_DEVICE  Dev,
  _In_ WDFREQUEST   Request,
  _In_ ULONG        Code,
  _Out_ size_t      *Done
  )
{
  NTSTATUS                                         Status;
  PWM_PIN_GET_ACTIVE_DUTY_CYCLE_PERCENTAGE_OUTPUT  *Duty;
  PWM_PIN_SET_ACTIVE_DUTY_CYCLE_PERCENTAGE_INPUT   *NewDuty;
  PWM_PIN_GET_POLARITY_OUTPUT                      *Polarity;
  PWM_PIN_SET_POLARITY_INPUT                       *NewPolarity;
  PWM_PIN_IS_STARTED_OUTPUT                        *IsStarted;

  *Done = 0;
  switch (Code) {
    case IOCTL_PWM_PIN_GET_ACTIVE_DUTY_CYCLE_PERCENTAGE:
      Status = WdfRequestRetrieveOutputBuffer (Request, sizeof (*Duty), &Duty, NULL);
      if (NT_SUCCESS (Status)) {
        Duty->Percentage = Dev->Wave.Percentage;
        *Done            = sizeof (*Duty);
      }

      return Status;

    case IOCTL_PWM_PIN_SET_ACTIVE_DUTY_CYCLE_PERCENTAGE:
      Status = WdfRequestRetrieveInputBuffer (Request, sizeof (*NewDuty), &NewDuty, NULL);
      if (NT_SUCCESS (Status) && (Dev->Wave.Percentage != NewDuty->Percentage)) {
        Dev->Wave.Percentage = NewDuty->Percentage;
        PwmChanged (Dev);
      }

      return Status;

    case IOCTL_PWM_PIN_GET_POLARITY:
      Status = WdfRequestRetrieveOutputBuffer (Request, sizeof (*Polarity), &Polarity, NULL);
      if (NT_SUCCESS (Status)) {
        Polarity->Polarity = Dev->Wave.ActiveLow ? PWM_ACTIVE_LOW : PWM_ACTIVE_HIGH;
        *Done              = sizeof (*Polarity);
      }

      return Status;

    case IOCTL_PWM_PIN_SET_POLARITY:
      Status = WdfRequestRetrieveInputBuffer (Request, sizeof (*NewPolarity), &NewPolarity, NULL);
      if (!NT_SUCCESS (Status)) {
        return Status;
      }

      if ((NewPolarity->Polarity != PWM_ACTIVE_HIGH) && (NewPolarity->Polarity != PWM_ACTIVE_LOW)) {
        return STATUS_INVALID_PARAMETER;
      }

      if ((NewPolarity->Polarity == PWM_ACTIVE_LOW) == (Dev->Wave.ActiveLow != 0)) {
        return STATUS_SUCCESS;
      }

      if (Dev->Started) {
        return STATUS_INVALID_DEVICE_STATE;
      }

      Dev->Wave.ActiveLow = NewPolarity->Polarity == PWM_ACTIVE_LOW;
      if (Dev->PinTaken && (Dev->Registers != NULL)) {
        PwmHwRest (Dev->Registers, &Dev->Wave);
      }

      return STATUS_SUCCESS;

    case IOCTL_PWM_PIN_START:
      Status = PwmRun (Dev);
      if (NT_SUCCESS (Status)) {
        Dev->Started = TRUE;
      }

      return Status;

    case IOCTL_PWM_PIN_STOP:
      PwmHalt (Dev);
      Dev->Started = FALSE;
      return STATUS_SUCCESS;

    case IOCTL_PWM_PIN_IS_STARTED:
      Status = WdfRequestRetrieveOutputBuffer (Request, sizeof (*IsStarted), &IsStarted, NULL);
      if (NT_SUCCESS (Status)) {
        IsStarted->IsStarted = Dev->Started;
        *Done                = sizeof (*IsStarted);
      }

      return Status;

    default:
      return STATUS_INVALID_DEVICE_REQUEST;
  }
}

VOID
PwmEvtIoDeviceControl (
  _In_ WDFQUEUE    Queue,
  _In_ WDFREQUEST  Request,
  _In_ size_t      OutputBufferLength,
  _In_ size_t      InputBufferLength,
  _In_ ULONG       IoControlCode
  )
{
  PPWM_DEVICE    Dev        = PwmGetDevice (WdfIoQueueGetDevice (Queue));
  WDFFILEOBJECT  FileObject = WdfRequestGetFileObject (Request);
  size_t         Done       = 0;
  NTSTATUS       Status     = STATUS_INVALID_DEVICE_REQUEST;

  UNREFERENCED_PARAMETER (OutputBufferLength);
  UNREFERENCED_PARAMETER (InputBufferLength);

  // I/O manager and the codes' access bits: only a writer gets to change things.
  if (FileObject != NULL) {
    WdfWaitLockAcquire (Dev->Lock, NULL);
    if (PwmGetFile (FileObject)->IsPin) {
      Status = PwmPinIoctl (Dev, Request, IoControlCode, &Done);
    } else {
      Status = PwmControllerIoctl (Dev, Request, IoControlCode, &Done);
    }

    WdfWaitLockRelease (Dev->Lock);
  }

  WdfRequestCompleteWithInformation (Request, Status, NT_SUCCESS (Status) ? Done : 0);
}

// ---------------------------------------------------------------------------
// Device

// The name for GetDeviceSelector (FriendlyName), and access for apps.
static NTSTATUS
PwmNameInterface (
  _In_ WDFDEVICE  Device
  )
{
  PWM_ACPI_OUT                Out;
  const ACPI_METHOD_ARGUMENT  *Argument = &Out.Header.Argument[0];
  WCHAR                       Name[PWM_NAME_CHARS];
  DEVPROP_BOOLEAN             Restricted = DEVPROP_FALSE;
  UNICODE_STRING              Link;
  WDFSTRING                   String = NULL;
  ULONG                       Length;
  NTSTATUS                    Status;

  Status = PwmAcpiEval (Device, "PNAM", NULL, &Out);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  if ((Argument->Type != ACPI_METHOD_ARGUMENT_STRING) || (Argument->DataLength > sizeof (Out.More))) {
    return STATUS_ACPI_INVALID_DATA;
  }

  for (Length = 0; (Length < Argument->DataLength) && (Argument->Data[Length] != 0); Length++) {
    if (Length == PWM_NAME_CHARS - 1) {
      return STATUS_ACPI_INVALID_DATA;
    }

    Name[Length] = Argument->Data[Length];
  }

  Name[Length] = 0;

  Status = WdfStringCreate (NULL, WDF_NO_OBJECT_ATTRIBUTES, &String);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  Status = WdfDeviceRetrieveDeviceInterfaceString (Device, &GUID_DEVINTERFACE_PWM_CONTROLLER, NULL, String);
  if (NT_SUCCESS (Status)) {
    WdfStringGetUnicodeString (String, &Link);
    Status = IoSetDeviceInterfacePropertyData (&Link, &DEVPKEY_DeviceInterface_SchematicName, LOCALE_NEUTRAL, 0,
                                               DEVPROP_TYPE_STRING, (Length + 1) * sizeof (WCHAR), Name);
  }

  if (NT_SUCCESS (Status)) {
    Status = IoSetDeviceInterfacePropertyData (&Link, &DEVPKEY_DeviceInterface_Restricted, LOCALE_NEUTRAL, 0,
                                               DEVPROP_TYPE_BOOLEAN, sizeof (Restricted), &Restricted);
  }

  WdfObjectDelete (String);
  return Status;
}

NTSTATUS
PwmEvtPrepareHardware (
  _In_ WDFDEVICE     Device,
  _In_ WDFCMRESLIST  Raw,
  _In_ WDFCMRESLIST  Translated
  )
{
  PPWM_DEVICE                      Dev = PwmGetDevice (Device);
  PCM_PARTIAL_RESOURCE_DESCRIPTOR  Memory = NULL;
  PCM_PARTIAL_RESOURCE_DESCRIPTOR  Desc;
  PWM_ACPI_OUT                     Out;
  ULONG                            Index;
  ULONG                            Rate;
  NTSTATUS                         Status;

  UNREFERENCED_PARAMETER (Raw);

  for (Index = 0; Index < WdfCmResourceListGetCount (Translated); Index++) {
    Desc = WdfCmResourceListGetDescriptor (Translated, Index);
    if ((Desc != NULL) && (Desc->Type == CmResourceTypeMemory) && (Memory == NULL)) {
      Memory = Desc;
    }
  }

  if ((Memory == NULL) || (Memory->u.Memory.Length < PWM_REGISTERS)) {
    return STATUS_DEVICE_CONFIGURATION_ERROR;
  }

  Status = PwmAcpiEval (Device, "RATE", NULL, &Out);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  Rate = Out.Header.Argument[0].Argument;
  if ((Out.Header.Argument[0].Type != ACPI_METHOD_ARGUMENT_INTEGER) || (Rate < 10000) || (Rate > 200000)) {
    return STATUS_ACPI_INVALID_DATA;
  }

  Status = PwmNameInterface (Device);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  WdfWaitLockAcquire (Dev->Lock, NULL);
  Dev->RateKhz   = Rate;
  Dev->Registers = MmMapIoSpaceEx (Memory->u.Memory.Start, PWM_REGISTERS, PAGE_READWRITE | PAGE_NOCACHE);
  Status         = Dev->Registers != NULL ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
  WdfWaitLockRelease (Dev->Lock);
  return Status;
}

NTSTATUS
PwmEvtReleaseHardware (
  _In_ WDFDEVICE     Device,
  _In_ WDFCMRESLIST  Translated
  )
{
  PPWM_DEVICE  Dev = PwmGetDevice (Device);

  UNREFERENCED_PARAMETER (Translated);

  WdfWaitLockAcquire (Dev->Lock, NULL);
  if (Dev->Registers != NULL) {
    MmUnmapIoSpace (Dev->Registers, PWM_REGISTERS);
    Dev->Registers = NULL;
  }

  WdfWaitLockRelease (Dev->Lock);
  return STATUS_SUCCESS;
}

NTSTATUS
PwmEvtD0Entry (
  _In_ WDFDEVICE               Device,
  _In_ WDF_POWER_DEVICE_STATE  PreviousState
  )
{
  PPWM_DEVICE  Dev = PwmGetDevice (Device);

  UNREFERENCED_PARAMETER (PreviousState);

  WdfWaitLockAcquire (Dev->Lock, NULL);
  if (Dev->Started && !NT_SUCCESS (PwmRun (Dev))) {
    Dev->Started = FALSE;
  }

  WdfWaitLockRelease (Dev->Lock);
  return STATUS_SUCCESS;
}

// Asleep, disabled or removed: nothing drives the pin.
NTSTATUS
PwmEvtD0Exit (
  _In_ WDFDEVICE               Device,
  _In_ WDF_POWER_DEVICE_STATE  TargetState
  )
{
  PPWM_DEVICE  Dev = PwmGetDevice (Device);

  UNREFERENCED_PARAMETER (TargetState);

  WdfWaitLockAcquire (Dev->Lock, NULL);
  PwmHalt (Dev);
  (VOID)PwmTakePin (Dev, FALSE);
  WdfWaitLockRelease (Dev->Lock);
  return STATUS_SUCCESS;
}

NTSTATUS
PwmEvtDeviceAdd (
  _In_ WDFDRIVER           Driver,
  _Inout_ PWDFDEVICE_INIT  DeviceInit
  )
{
  WDF_PNPPOWER_EVENT_CALLBACKS  Power;
  WDF_FILEOBJECT_CONFIG         FileConfig;
  WDF_OBJECT_ATTRIBUTES         Attributes;
  WDF_IO_QUEUE_CONFIG           QueueConfig;
  WDFDEVICE                     Device;
  PPWM_DEVICE                   Dev;
  NTSTATUS                      Status;

  UNREFERENCED_PARAMETER (Driver);

  WDF_PNPPOWER_EVENT_CALLBACKS_INIT (&Power);
  Power.EvtDevicePrepareHardware = PwmEvtPrepareHardware;
  Power.EvtDeviceReleaseHardware = PwmEvtReleaseHardware;
  Power.EvtDeviceD0Entry         = PwmEvtD0Entry;
  Power.EvtDeviceD0Exit          = PwmEvtD0Exit;
  WdfDeviceInitSetPnpPowerEventCallbacks (DeviceInit, &Power);

  WDF_FILEOBJECT_CONFIG_INIT (&FileConfig, PwmEvtFileCreate, PwmEvtFileClose, WDF_NO_EVENT_CALLBACK);
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE (&Attributes, PWM_FILE);
  Attributes.ExecutionLevel = WdfExecutionLevelPassive;
  WdfDeviceInitSetFileObjectConfig (DeviceInit, &FileConfig, &Attributes);

  // The device's security (INF) also covers the pin's name below it.
  WdfDeviceInitSetCharacteristics (DeviceInit, FILE_DEVICE_SECURE_OPEN, TRUE);

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE (&Attributes, PWM_DEVICE);
  Attributes.ExecutionLevel = WdfExecutionLevelPassive;
  Status = WdfDeviceCreate (&DeviceInit, &Attributes, &Device);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  Dev                = PwmGetDevice (Device);
  Dev->Device        = Device;
  Dev->Wave.PeriodPs = PWM_MIN_PERIOD_PS;

  WDF_OBJECT_ATTRIBUTES_INIT (&Attributes);
  Attributes.ParentObject = Device;
  Status = WdfWaitLockCreate (&Attributes, &Dev->Lock);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  // Requests wait while the device sleeps.
  WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE (&QueueConfig, WdfIoQueueDispatchParallel);
  QueueConfig.EvtIoDeviceControl = PwmEvtIoDeviceControl;
  Status = WdfIoQueueCreate (Device, &QueueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  return WdfDeviceCreateDeviceInterface (Device, &GUID_DEVINTERFACE_PWM_CONTROLLER, NULL);
}

NTSTATUS
DriverEntry (
  _In_ PDRIVER_OBJECT   DriverObject,
  _In_ PUNICODE_STRING  RegistryPath
  )
{
  WDF_DRIVER_CONFIG  Config;

  WDF_DRIVER_CONFIG_INIT (&Config, PwmEvtDeviceAdd);
  return WdfDriverCreate (DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &Config, WDF_NO_HANDLE);
}
