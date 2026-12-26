# vitapad: RG Vita Pro gamepad

KMDF driver for `ACPI\RKCP0A17`. It reads the buttons over GPIO and the sticks
over SPI, and publishes a gamepad through Windows' Virtual HID Framework. It
also drives rumble and the stick lights.

| Mode | Windows sees |
| --- | --- |
| 1 (default) | an Xbox controller, for XInput games |
| 0 | a HID gamepad: 13 buttons, hat, two sticks |

Hold **Menu + Select + Start** for two seconds to switch; the choice is saved.
In Xbox mode Windows' own `xinputhid.sys` does the XInput part. L2 and R2 are
digital, Menu is the Xbox button, and rumble works in this mode only.

## Menu shortcuts

Menu + R1 opens [VitaControl](../../../tools/vitacontrol/README.md), + L1 the
keyboard, + X the desktop, + Y sticks as mouse. VitaControl must be running.
Menu alone reaches games as a short tap when it is released.

## Settings

In the device's `Device Parameters` key. VitaControl writes all but the
default mode and the rumble floor.

| Value | Meaning | Default |
| --- | --- | --- |
| `VitaPadMode` | chosen mode, wins over the next value | not set |
| `VitaPadDefaultMode` | mode without a choice; every install resets it | 1 |
| `VitaPadDeadzone` | left stick in the low word, right in the high word | 3000 each |
| `VitaPadFlags` | 1 swaps A/B and X/Y, 2 makes Menu a plain button | 0 |
| `VitaPadCenter`, `VitaPadRange` | stick calibration | centre learned at start |
| `VitaPadLeds` | stick lights | off |
| `VitaPadRumbleFloor` | weakest rumble, in percent | 20 |

`DisplayGate` = 1 (default 0) in
`HKLM\SYSTEM\CurrentControlSet\Services\vitapad\Parameters` stops reading the
controls while the screen is off. Restart the device after changing it.

The other `VitaPad*` values are diagnostics. `VitaPadRumblePwm` should be 1;
0 means the firmware is too old for rumble.

## Limits

- If the device starts twice before Windows restarts, as after a driver
  update, it is a HID gamepad for some seconds before it turns into the Xbox
  controller.
- HOME belongs to the [rk3xsaradc](../../adc/rk3xsaradc) driver, so it cannot
  be the Xbox button.
- Only SYSTEM and administrators can open the control interface
  (`vitapadctl.h`).

## Build

```sh
tools/driver-build/build.py vita vitapad
```

See [driver-build](../../../tools/driver-build/README.md), or build
`vitapad.vcxproj` with the WDK. `tests/` holds checks that run on a PC, and
`XInputTest/` a small XInput reader.
