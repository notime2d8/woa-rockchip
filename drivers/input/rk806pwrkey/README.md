# rk806pwrkey: the RK806 power key

KMDF driver for `ACPI\RKCP806B`. It makes the power button on the RK806 power
chip the Windows power button. The device appears when the firmware option
**Power button (RK806)** is on. Boards: RG Vita Pro, CM5-IO (SW4) and ROCK 4D
(SW1). The TaishanPi 3M has no such key; its Recovery key does the job through
[rk3xsaradc](../../adc/rk3xsaradc).

- **Short press**: Windows' power button. Power Options decide what it does.
- **Hold**: shuts Windows down, through the `VitaPowerKeyHold` service that the
  INF installs ([vitapwrhold](vitapwrhold/README.md)). Without the service a
  hold is the sleep button.
- **Longer hold**: the power chip cuts the power by itself (8 s on the Vita
  Pro). The driver cannot change that.

Settings in the device's `Device Parameters` key; an update keeps them:

| Value | Meaning | Default |
| --- | --- | --- |
| `LongPressMs` | hold time, 300 to 5000; 0 = no hold | 3000 |
| `DisplayOffTap` | short press with the screen off: 0 power button, 1 wake, 2 report the user as present | 0 |

On the RK3588S boards (Indiedroid Nova, ODROID-M2; `ACPI\RKCP806C`,
`rk806pwrkey-rk3588.inf`) the secure firmware owns the power chip, so the
driver reads the key through it. A press is the power button at once, and
there is no hold or service: a long hold is the power chip's own power cut.

If the power chip does not answer at start, the device stops with code 10.
Upstream's driver also supports the RK809 key (`ACPI\RKCP809B`); this one does
not.

## Install and build

It needs rk3xi2c and rk3xgpio. Run `pnputil /add-driver rk806pwrkey.inf`, then
restart. To remove it, run `sc delete VitaPowerKeyHold` first.

```sh
tools/driver-build/build.py vita rk806pwrkey
tools/driver-build/build.py odroid-m2 rk806pwrkey   # also for the Nova
```
