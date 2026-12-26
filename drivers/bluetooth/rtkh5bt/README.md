# rtkh5bt: Realtek Bluetooth over UART (H5)

KMDF driver for Realtek Bluetooth chips on a serial port that use the
three-wire (H5) protocol. It runs the UART itself, loads Realtek's firmware and
hands the radio to Windows' own Bluetooth stack.

| Board | Chip | Device | INF |
| --- | --- | --- | --- |
| RG Vita Pro | RTL8852BS, UART6 | `ACPI\RKCP8852` | `rtkh5bt.inf` |
| Indiedroid Nova | RTL8821CS, UART9 | `ACPI\RKCP8821` | `rtkh5bt-rtl8821cs.inf` |

It needs the board's firmware (for the ACPI device) and the
[rk3xgpio](../../gpio/rk3xgpio) driver, which switches the radio on.

## Limits

- No calls and no headset microphone: the voice channel goes to pins that no
  sound driver serves. Music, input devices and file transfer do not use it.
- The radio does not sleep while Windows runs.
- If the chip resets by itself, Bluetooth is gone until the device or Windows
  is restarted.

## Settings

In the device's `Device Parameters` key; restart after a change.

| Value | Meaning | Default |
| --- | --- | --- |
| `FirmwarePath`, `ConfigPath` | the chip's firmware files | `System32\drivers\rtl_bt` |
| `UartClock` | UART input clock in Hz | 24000000 |
| `SkipFirmware` | 1: use the chip's built-in firmware at 115200 baud | 0 |
| `H5TxCrc` | 1: add checksums if the chip asks for them | 0 |
| `H5Window` | packets sent before an answer, 1 to 4 | 4 |

The same key holds what the driver recorded. `BootResult` 0 and
`FirmwareLoaded` 1 are good; otherwise read `BootReasonText`.
`tools/Get-VitaBluetooth.ps1` prints a report on the Vita Pro.

## Install

```bat
pnputil /add-driver rtkh5bt.inf
shutdown /r /t 0
```

Do not add `/install`: stopping a Bluetooth driver of this design on a running
system can crash Windows. Test signing must be on.

## Build

```sh
drivers/bluetooth/rtkh5bt/firmware/fetch.sh
tools/driver-build/build.py vita rtkh5bt     # or nova
```

`fetch.sh` downloads Realtek's files, which are not in this repository; see
[PROVENANCE.md](firmware/PROVENANCE.md). [tests/](tests/README.md) runs on a PC.

## Licence

GPL-2.0-only ([LICENSE](LICENSE)). It is based on
[bcm4345bt](../bcm4345bt) and on Linux `hci_h5.c` and `btrtl.c`. Realtek's
firmware has [its own licence](firmware/LICENCE.rtlwifi_firmware.txt), whose
patent grant covers OSI-licensed systems only. Check it before you distribute
the files.
