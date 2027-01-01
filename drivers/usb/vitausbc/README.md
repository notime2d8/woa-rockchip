# vitausbc: RG Vita Pro USB-C port

WDM driver for `ACPI\RKCP0A1A`. The firmware controls the USB-C port, USB Power
Delivery and the charger, but only when Windows calls it. This driver makes
those calls, so that plugging in, charging and DisplayPort keep working. The
interface is in [VitaUsbPort.h](../../include/VitaUsbPort.h).

It calls every 3 ms while Power Delivery is busy, and every 0.25 to 2 s
otherwise. With a stable charging contract it waits for the port
controller's interrupt and reads once a second as a safety net.

There are no settings. Diagnostics in the device's `Device Parameters` key:

| Value | Meaning |
| --- | --- |
| `VitaUsbPdStatus` | result of the last read, 0 = good |
| `VitaUsbIrq` | result of connecting the interrupt, 0 = good |
| `VitaUsbIrqAlerts` | interrupts so far |
| `VitaUsbIrqMissed` | messages found without one; from 2 on the driver polls instead |

`service.c` is an older user-mode service for the same job. The driver replaces
it.

## Build

```sh
tools/driver-build/build.py vita vitausbc
```

Or build `vitausbc.vcxproj` with the WDK. The driver needs the RG Vita Pro
firmware.
