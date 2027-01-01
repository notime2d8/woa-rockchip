# Pin Control (Indiedroid Nova, ODROID-M2)

A Windows program for the 40-pin header: read and switch pins, scan I2C, use
the serial port, test SPI and make PWM signals. `PinControl.exe --simulate`
runs without a board.

![Pin Control on the ODROID-M2](odroid-m2.png)

![Pin Control on the Indiedroid Nova](nova.png)

**Check the voltage first.** Some of the Nova's pins are 1.8 V, others 3.3 V; the
program shows which. The ODROID-M2's are 3.3 V, its analog inputs 1.8 V. Never connect 5 V to a signal pin, or 3.3 V to a 1.8 V pin.

It needs the firmware option "Header GPIO for Apps" (Device Manager, Rockchip
Platform Configuration, ACPI / Device Tree) and the `rk3xgpio` and `rk3xspi`
drivers. Other uses of a pin have their own option there.

Indiedroid Nova:

| Pins | Use | Option | Driver |
| --- | --- | --- | --- |
| 3, 5 | I2C8 | Header Pins 3 and 5 | `rk3xi2c` |
| 27, 28 | I2C3 | Header Pins 27 and 28 | `rk3xi2c` |
| 8, 10 | UART0 | Header Pins 8 and 10 | `rk3xuart` |
| 19, 21, 23, 26 | SPI1, 1.8 V | Header Pins 19, 21, 23 and 26 | `rk3xspi` |
| 12, 16, 18 (1.8 V), 36, 40 (3.3 V) | PWM, 0.1 Hz to 1 MHz | Header Pins 12, 16, 18, 36 and 40 | `rk3xpwm` |

ODROID-M2 (not tried on a board yet), all 3.3 V, with the same drivers:

| Pins | Use |
| --- | --- |
| 3, 5 | I2C5 |
| 27, 28 | I2C6 |
| 8, 10 | UART7 |
| 19, 21, 23, 11 | SPI0; 11 is the chip select |
| 7, 12, 15, 33 | PWM |

`serialcheck.exe`, `spicheck.exe` and `pwmcheck.exe` test those parts. Connect
nothing to the PWM pins while `pwmcheck` runs.

## Build

`./build.sh` writes to `out/pincontrol`. It needs LLVM 22 and
`VITA_WIN_TOOLCHAIN` (MSVC CRT and Windows SDK). After a change to the pin map
in `pins.cpp` or in the firmware, run
`python3 -I checkmap.py <image> <the board's .dsc>`.
