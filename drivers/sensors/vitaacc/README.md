# vitaacc: RG Vita Pro accelerometer and gyroscope

KMDF driver for `ACPI\RKCP0A18`. It reads the ICM-42607-P (address 0x68 on
I2C2, through `rk3xi2c`) and gives Windows an accelerometer and a gyrometer,
which auto-rotate and games use. Axes follow the panel in its native portrait
position. The chip is read only while a program listens.

**Use the `rk3xi2c` from this branch.** Older versions crash Windows (0x1A)
with this driver.

| Value | Meaning | Default |
| --- | --- | --- |
| `VitaAccMuted` | 1: report a device held still, in landscape; works at once | 0 |
| `DisplayGate` | 1: the chip is off while the screen is off | 0 |

`VitaAccMuted` is in the device's `Device Parameters` key and is the "Motion
sensors" switch of [VitaControl](../../../tools/vitacontrol/README.md).
`DisplayGate` is in
`HKLM\SYSTEM\CurrentControlSet\Services\vitaacc\Parameters`; restart the device
after changing it.

## Build

```sh
tools/driver-build/build.py vita vitaacc
```

Or build `vitaacc.vcxproj` with the WDK.
