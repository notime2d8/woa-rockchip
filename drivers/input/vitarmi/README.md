# vitarmi: RG Vita Pro touchscreen

KMDF driver for `ACPI\RKCP0A12`. It reads the Synaptics RMI4 touch controller
(address 0x70 on I2C0, through `rk3xi2c`) and publishes a Windows touchscreen
through the Virtual HID Framework. It uses the touch interrupt and falls back
to polling if that stays silent. If the controller does not answer at start,
the driver tries again every second.

One setting, in `HKLM\SYSTEM\CurrentControlSet\Services\vitarmi\Parameters`;
restart the device after a change:

| Value | Meaning | Default |
| --- | --- | --- |
| `DisplayGate` | 1: touch is off while the screen is off | 0 |

The `VitaTouch*` values in the device's `Device Parameters` key are
diagnostics; `VitaTouchStage` is `Running` when all is well.

## Build

```sh
tools/driver-build/build.py vita vitarmi
```

Or build `vitarmi.vcxproj` with the WDK. The HID code comes from this
repository's [GT9271 driver](../gt9271) (GPL-2.0-only).
