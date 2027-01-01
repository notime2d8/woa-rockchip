/** @file
 *
 *  es8316: the Everest ES8316 audio codec, headphone output and headset
 *  microphone, for boards that describe it as ACPI\ESSX8316.
 *
 *  The codec is the I2S slave: the SoC gives it MCLK (256 fs), BCLK and LRCK,
 *  16-bit I2S.  Streams, formats and the volume are csaudiork3x's; like
 *  es8323, this driver only powers the codec up in D0 and down again.
 *
 *  The headphone stage is always on: whether something is plugged in is not
 *  read.
 *
 *  Playback follows NetBSD's es8316ac.c, the microphone and the power-down
 *  the ES8316 driver of rubikpi-dev; LICENSE has both notices.
 *
 *  Copyright (c) 2026, Notime2d8
 *  SPDX-License-Identifier: BSD-2-Clause AND BSD-3-Clause
 *
 **/

#include <ntddk.h>
#include <wdf.h>
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>
#include <spb.h>

#define ES_I2C_TIMEOUT_MS  100

#define ES_RESET       0x00
#define   ES_RESET_ALL     0x3F
#define   ES_RESET_RUN     0x80
#define ES_CLOCKS      0x01
#define   ES_CLOCKS_ALL    0x7F   // MCLK, BCLK, charge pump, ADC, DAC, both analog clocks
#define ES_ADC_OSR     0x03
#define ES_SERIAL      0x09
#define   ES_SERIAL_MODE   0xA0   // master, BCLK inverted
#define ES_SERIAL_ADC  0x0A
#define ES_SERIAL_DAC  0x0B
#define   ES_FORMAT        0x3F   // LRCK polarity, word length, format
#define   ES_FORMAT_I2S16  0x0C
#define   ES_ADC_QUIET     0x40
#define ES_VMID        0x0C
#define ES_POWER       0x0D
#define   ES_POWER_OFF     0x3F
#define ES_HPMIX_IN    0x13
#define ES_HPMIX_SW    0x14
#define   ES_HPMIX_DAC     0x88   // left DAC to left, right to right
#define ES_HPMIX_PDN   0x15
#define   ES_HPMIX_OFF     0x33
#define ES_HPMIX_VOL   0x16
#define   ES_HPMIX_M6DB    0x44   // more than this is noisy (NetBSD)
#define ES_HP_ENABLE   0x17
#define   ES_HP_ON         0x66
#define ES_HP_VOL      0x18
#define   ES_HP_CAL_OFF    0x88
#define ES_HP_PDN      0x19
#define   ES_HP_PDN_OUT    0x04
#define ES_HP_PUMP     0x1A
#define   ES_HP_PUMP_OFF   0x20
#define ES_ADC_INPUT   0x22
#define   ES_ADC_OFF       0xC0
#define   ES_ADC_LIN2      0x10
#define ES_ADC_GAIN    0x23
#define   ES_ADC_GAIN_MIC  0x70
#define ES_ADC_BOOST   0x24
#define   ES_ADC_BOOST_ON  0x01
#define ES_ADC_DMIC    0x25
#define   ES_ADC_ANALOG    0x08
#define ES_ADC_MUTE    0x26
#define   ES_ADC_MUTED     0x20
#define ES_ADC_VOL     0x27
#define ES_DAC_PDN     0x2F
#define   ES_DAC_OFF       0x11
#define ES_DAC_SET1    0x30
#define   ES_DAC_MUTED     0x20
#define ES_DAC_VOL_L   0x33
#define ES_DAC_VOL_R   0x34

typedef struct {
  WDFDEVICE    Device;
  WDFIOTARGET  I2c;
  NTSTATUS     Status;      // the first failure of a sequence; nothing is sent after it
  ULONG        FailedReg;
} ES_DEVICE, *PES_DEVICE;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME (ES_DEVICE, EsGetDevice)

DRIVER_INITIALIZE                DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD        EsEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE  EsEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE  EsEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY          EsEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT           EsEvtD0Exit;

static VOID
EsSleep (
  _In_ ULONG  Ms
  )
{
  LARGE_INTEGER  Time;

  Time.QuadPart = -10000LL * Ms;
  KeDelayExecutionThread (KernelMode, FALSE, &Time);
}

static NTSTATUS
EsRead (
  _In_ PES_DEVICE  Dev,
  _In_ UCHAR       Reg,
  _Out_ UCHAR      *Value
  )
{
  SPB_TRANSFER_LIST_AND_ENTRIES (2)  Sequence;
  WDF_MEMORY_DESCRIPTOR              Memory;
  WDF_REQUEST_SEND_OPTIONS           Options;
  ULONG_PTR                          Bytes = 0;
  NTSTATUS                           Status;

  *Value = 0;
  SPB_TRANSFER_LIST_INIT (&Sequence.List, 2);
  Sequence.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE (SpbTransferDirectionToDevice, 0, &Reg, 1);
  Sequence.List.Transfers[1] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE (SpbTransferDirectionFromDevice, 0, Value, 1);
  WDF_MEMORY_DESCRIPTOR_INIT_BUFFER (&Memory, &Sequence, sizeof (Sequence));
  WDF_REQUEST_SEND_OPTIONS_INIT (&Options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
  WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT (&Options, WDF_REL_TIMEOUT_IN_MS (ES_I2C_TIMEOUT_MS));
  Status = WdfIoTargetSendIoctlSynchronously (Dev->I2c, NULL, IOCTL_SPB_EXECUTE_SEQUENCE, &Memory, NULL, &Options, &Bytes);
  return (NT_SUCCESS (Status) && (Bytes != 2)) ? STATUS_DEVICE_PROTOCOL_ERROR : Status;
}

static VOID
EsWrite (
  _In_ PES_DEVICE  Dev,
  _In_ UCHAR       Reg,
  _In_ UCHAR       Value
  )
{
  UCHAR                     Buffer[2];
  WDF_MEMORY_DESCRIPTOR     Memory;
  WDF_REQUEST_SEND_OPTIONS  Options;
  ULONG_PTR                 Bytes = 0;
  NTSTATUS                  Status;

  if (!NT_SUCCESS (Dev->Status)) {
    return;
  }

  Buffer[0] = Reg;
  Buffer[1] = Value;
  WDF_MEMORY_DESCRIPTOR_INIT_BUFFER (&Memory, Buffer, sizeof (Buffer));
  WDF_REQUEST_SEND_OPTIONS_INIT (&Options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
  WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT (&Options, WDF_REL_TIMEOUT_IN_MS (ES_I2C_TIMEOUT_MS));
  Status = WdfIoTargetSendWriteSynchronously (Dev->I2c, NULL, &Memory, NULL, &Options, &Bytes);
  if (NT_SUCCESS (Status) && (Bytes != sizeof (Buffer))) {
    Status = STATUS_DEVICE_PROTOCOL_ERROR;
  }

  if (!NT_SUCCESS (Status)) {
    Dev->Status    = Status;
    Dev->FailedReg = Reg;
  }
}

static VOID
EsUpdate (
  _In_ PES_DEVICE  Dev,
  _In_ UCHAR       Reg,
  _In_ UCHAR       Mask,
  _In_ UCHAR       Value
  )
{
  UCHAR     Old;
  NTSTATUS  Status;

  if (!NT_SUCCESS (Dev->Status)) {
    return;
  }

  Status = EsRead (Dev, Reg, &Old);
  if (!NT_SUCCESS (Status)) {
    Dev->Status    = Status;
    Dev->FailedReg = Reg;
    return;
  }

  EsWrite (Dev, Reg, (UCHAR)((Old & ~Mask) | (Value & Mask)));
}

// For a look in Device Manager's registry key: did the last start work, and
// if not, at which register.
static VOID
EsReport (
  _In_ PES_DEVICE  Dev
  )
{
  DECLARE_CONST_UNICODE_STRING (InitStatus, L"InitStatus");
  DECLARE_CONST_UNICODE_STRING (FailedReg, L"InitFailedReg");
  WDFKEY  Key;

  if (NT_SUCCESS (WdfDeviceOpenRegistryKey (Dev->Device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &Key))) {
    WdfRegistryAssignULong (Key, &InitStatus, (ULONG)Dev->Status);
    WdfRegistryAssignULong (Key, &FailedReg, Dev->FailedReg);
    WdfRegistryClose (Key);
  }
}

static VOID
EsPowerUp (
  _In_ PES_DEVICE  Dev
  )
{
  EsWrite (Dev, ES_RESET, ES_RESET_ALL);
  EsSleep (5);
  EsWrite (Dev, ES_RESET, ES_RESET_RUN);
  EsSleep (30);
  EsWrite (Dev, ES_VMID, 0xFF);
  EsWrite (Dev, ES_ADC_OSR, 0x32);            // without it the output is silent

  EsUpdate (Dev, ES_SERIAL, ES_SERIAL_MODE, 0);
  EsUpdate (Dev, ES_SERIAL_ADC, ES_FORMAT | ES_ADC_QUIET, ES_FORMAT_I2S16);
  EsUpdate (Dev, ES_SERIAL_DAC, ES_FORMAT, ES_FORMAT_I2S16);
  EsWrite (Dev, ES_CLOCKS, ES_CLOCKS_ALL);
  EsWrite (Dev, ES_POWER, 0);                 // all on, the microphone's bias too

  // The headphones, muted until everything has settled
  EsUpdate (Dev, ES_DAC_SET1, ES_DAC_MUTED, ES_DAC_MUTED);
  EsWrite (Dev, ES_HPMIX_SW, ES_HPMIX_DAC);
  EsWrite (Dev, ES_DAC_PDN, 0);
  EsWrite (Dev, ES_HPMIX_PDN, 0);
  EsUpdate (Dev, ES_HP_PDN, ES_HP_PDN_OUT, 0);
  EsUpdate (Dev, ES_HP_PUMP, ES_HP_PUMP_OFF, 0);
  EsWrite (Dev, ES_HPMIX_IN, 0);
  EsWrite (Dev, ES_HPMIX_VOL, ES_HPMIX_M6DB);
  EsWrite (Dev, ES_HP_VOL, 0);                // calibration on, 0 dB
  EsWrite (Dev, ES_DAC_VOL_L, 0);
  EsWrite (Dev, ES_DAC_VOL_R, 0);
  EsWrite (Dev, ES_HP_ENABLE, ES_HP_ON);

  // The headset microphone, on LIN2/RIN2
  EsWrite (Dev, ES_ADC_DMIC, ES_ADC_ANALOG);
  EsWrite (Dev, ES_ADC_GAIN, ES_ADC_GAIN_MIC);
  EsUpdate (Dev, ES_ADC_BOOST, ES_ADC_BOOST_ON, ES_ADC_BOOST_ON);
  EsWrite (Dev, ES_ADC_VOL, 0);
  EsWrite (Dev, ES_ADC_INPUT, ES_ADC_LIN2);
  EsUpdate (Dev, ES_ADC_MUTE, ES_ADC_MUTED, 0);

  EsSleep (50);
  EsUpdate (Dev, ES_DAC_SET1, ES_DAC_MUTED, 0);
}

static VOID
EsPowerDown (
  _In_ PES_DEVICE  Dev
  )
{
  EsUpdate (Dev, ES_DAC_SET1, ES_DAC_MUTED, ES_DAC_MUTED);
  EsUpdate (Dev, ES_ADC_MUTE, ES_ADC_MUTED, ES_ADC_MUTED);
  EsSleep (20);
  EsWrite (Dev, ES_HP_ENABLE, 0);
  EsWrite (Dev, ES_HP_VOL, ES_HP_CAL_OFF);
  EsUpdate (Dev, ES_HP_PUMP, ES_HP_PUMP_OFF, ES_HP_PUMP_OFF);
  EsUpdate (Dev, ES_HP_PDN, ES_HP_PDN_OUT, ES_HP_PDN_OUT);
  EsWrite (Dev, ES_HPMIX_PDN, ES_HPMIX_OFF);
  EsWrite (Dev, ES_DAC_PDN, ES_DAC_OFF);
  EsWrite (Dev, ES_ADC_INPUT, ES_ADC_OFF);
  EsWrite (Dev, ES_POWER, ES_POWER_OFF);
  EsWrite (Dev, ES_CLOCKS, 0);
}

NTSTATUS
EsEvtD0Entry (
  _In_ WDFDEVICE               Device,
  _In_ WDF_POWER_DEVICE_STATE  Previous
  )
{
  PES_DEVICE  Dev = EsGetDevice (Device);

  UNREFERENCED_PARAMETER (Previous);

  Dev->Status    = STATUS_SUCCESS;
  Dev->FailedReg = 0;
  EsPowerUp (Dev);
  EsReport (Dev);
  return Dev->Status;
}

NTSTATUS
EsEvtD0Exit (
  _In_ WDFDEVICE               Device,
  _In_ WDF_POWER_DEVICE_STATE  Target
  )
{
  PES_DEVICE  Dev = EsGetDevice (Device);

  UNREFERENCED_PARAMETER (Target);

  Dev->Status = STATUS_SUCCESS;
  EsPowerDown (Dev);
  return STATUS_SUCCESS;
}

NTSTATUS
EsEvtPrepareHardware (
  _In_ WDFDEVICE     Device,
  _In_ WDFCMRESLIST  Raw,
  _In_ WDFCMRESLIST  Translated
  )
{
  PES_DEVICE                       Dev = EsGetDevice (Device);
  PCM_PARTIAL_RESOURCE_DESCRIPTOR  Resource;
  WDF_IO_TARGET_OPEN_PARAMS        Open;
  WDF_OBJECT_ATTRIBUTES            Attributes;
  NTSTATUS                         Status;
  ULONG                            i;
  DECLARE_UNICODE_STRING_SIZE (Path, RESOURCE_HUB_PATH_SIZE);

  UNREFERENCED_PARAMETER (Raw);

  for (i = 0; i < WdfCmResourceListGetCount (Translated); i++) {
    Resource = WdfCmResourceListGetDescriptor (Translated, i);
    if ((Resource->Type == CmResourceTypeConnection) &&
        (Resource->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL) &&
        (Resource->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C))
    {
      break;
    }
  }

  if (i == WdfCmResourceListGetCount (Translated)) {
    return STATUS_DEVICE_CONFIGURATION_ERROR;
  }

  Status = RESOURCE_HUB_CREATE_PATH_FROM_ID (&Path, Resource->u.Connection.IdLowPart, Resource->u.Connection.IdHighPart);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  WDF_OBJECT_ATTRIBUTES_INIT (&Attributes);
  Attributes.ParentObject = Device;
  Status = WdfIoTargetCreate (Device, &Attributes, &Dev->I2c);
  if (!NT_SUCCESS (Status)) {
    return Status;
  }

  WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME (&Open, &Path, GENERIC_READ | GENERIC_WRITE);
  return WdfIoTargetOpen (Dev->I2c, &Open);   // closed in release hardware, which runs after a failure too
}

NTSTATUS
EsEvtReleaseHardware (
  _In_ WDFDEVICE     Device,
  _In_ WDFCMRESLIST  Translated
  )
{
  PES_DEVICE  Dev = EsGetDevice (Device);

  UNREFERENCED_PARAMETER (Translated);

  if (Dev->I2c != NULL) {
    WdfObjectDelete (Dev->I2c);               // closes it
    Dev->I2c = NULL;
  }

  return STATUS_SUCCESS;
}

NTSTATUS
EsEvtDeviceAdd (
  _In_ WDFDRIVER           Driver,
  _Inout_ PWDFDEVICE_INIT  Init
  )
{
  WDF_PNPPOWER_EVENT_CALLBACKS  Pnp;
  WDF_OBJECT_ATTRIBUTES         Attributes;
  WDFDEVICE                     Device;
  NTSTATUS                      Status;

  UNREFERENCED_PARAMETER (Driver);

  WDF_PNPPOWER_EVENT_CALLBACKS_INIT (&Pnp);
  Pnp.EvtDevicePrepareHardware = EsEvtPrepareHardware;
  Pnp.EvtDeviceReleaseHardware = EsEvtReleaseHardware;
  Pnp.EvtDeviceD0Entry         = EsEvtD0Entry;
  Pnp.EvtDeviceD0Exit          = EsEvtD0Exit;
  WdfDeviceInitSetPnpPowerEventCallbacks (Init, &Pnp);

  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE (&Attributes, ES_DEVICE);
  Status = WdfDeviceCreate (&Init, &Attributes, &Device);
  if (NT_SUCCESS (Status)) {
    EsGetDevice (Device)->Device = Device;
  }

  return Status;
}

NTSTATUS
DriverEntry (
  _In_ PDRIVER_OBJECT   Driver,
  _In_ PUNICODE_STRING  Registry
  )
{
  WDF_DRIVER_CONFIG  Config;

  WDF_DRIVER_CONFIG_INIT (&Config, EsEvtDeviceAdd);
  return WdfDriverCreate (Driver, Registry, WDF_NO_OBJECT_ATTRIBUTES, &Config, WDF_NO_HANDLE);
}
