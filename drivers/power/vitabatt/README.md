# vitabatt: RG Vita Pro battery

KMDF battery driver for `ACPI\RKCP0A19`. The firmware reads the fuel gauge and
the charger; this driver asks it every two seconds and gives Windows the
charge, voltage, power, temperature and charging state. It also drives the
status LEDs: amber while charging, red when low, green otherwise.

Settings in `HKLM\SYSTEM\CurrentControlSet\Services\vitabatt\Parameters`;
restart the device after a change:

| Value | Meaning | Default |
| --- | --- | --- |
| `StatusLeds` | 0 leaves the LEDs alone; needed if `rkled` drives them | 1 |
| `StatusLedLowPercent` | red at or below this charge, up to 50 | 15 |
| `DisplayGate` | 1: read every 30 s while the screen is off | 0 |

`Get-VitaBattery.ps1 -Watch` shows the firmware's values without the driver.

## Build

```sh
tools/driver-build/build.py vita vitabatt
```

Or build `vitabatt.vcxproj` with the WDK. The driver needs the RG Vita Pro
firmware.
