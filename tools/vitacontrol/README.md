# VitaControl: settings panel for the RG Vita Pro

A panel that slides in over games and the desktop, made for the gamepad and
for touch. One Win32 program for Windows 11 ARM64.

Open it with **HOME**, **Menu + R1**, the tray icon or
`VitaControl.exe --toggle`; close it with **B**. HOME needs the firmware option
"ADC keys". The Help tab explains every setting.

| Tab | What it sets |
| --- | --- |
| Quick | brightness, volume, speaker and headphone boost, power mode, sticks as mouse |
| Controller | Xbox or HID gamepad, A/B swap, Menu shortcuts, deadzones, calibration, stick lights |
| Display | screens, resolution, refresh rate, HDMI and DisplayPort options, emulator window size |
| Performance | CPU and GPU top speed and voltage, temperatures |
| Graphics | DXVK, and driver options for all games or for one |
| System | motion sensors, touchscreen, on-screen keyboard, charge limit, power |
| Tools | Wi-Fi transfer: a shared folder for copying games from a PC; [eMMC backup](../emmcbackup), when Windows sees the eMMC: a full backup, or the factory Android without user data to share; installs Windows on it and takes it off again |

Most rows need a driver
([vitapad](../../drivers/input/vitapad/README.md),
[vitacpufreq](../../drivers/power/vitacpufreq/README.md), vitaacc, es8323, the
Mali driver).

## Its own settings

In `HKLM\SOFTWARE\VitaControl`:

| Value | Meaning | Default |
| --- | --- | --- |
| `D3dDxvk` | Direct3D 8 and 9 games draw through DXVK | 1 |
| `DxvkMaxFps` | frame cap of all DXVK games, 0 = off | 60 |
| `DxvkFullPipelines` | faster drawing, more stutter in new scenes | 1 |

The drivers' options are in `HKLM\SOFTWARE\VitaMali\Graphics`: `Global` for all
programs, `Apps\<exe>` for one. They apply when a program next starts.

## Good to know

- Higher CPU and GPU speeds run hotter. The undervolt levels can crash some
  units.
- Wi-Fi transfer marks the current Wi-Fi network as Private until it is
  switched off. Use it at home only.
- Direct3D 11 through DXVK is off, and set per game. Leave it off for online
  games that check their files.
- Close all games before removing VitaControl: it puts Windows' own Direct3D 9
  files back first.

## Install

In an elevated PowerShell, from the folder with the built files:

```powershell
.\Install-VitaControl.ps1            # -Driver also installs .\vitapad
.\Install-VitaControl.ps1 -Status
.\Install-VitaControl.ps1 -Remove
```

## Build

```sh
VITA_WIN_TOOLCHAIN=/path/to/toolchain tools/vitacontrol/build.sh
```

This needs LLVM 22, the MSVC 14.44 CRT and SDK 10.0.26100, and writes to
`out/vitacontrol`. The x64 build is for previews under Wine. DXVK's files are
not in this repository; see
[d3d9/dxvk/SOURCE.txt](d3d9/dxvk/SOURCE.txt).

When a driver option changes, run `gen_options.py <Mesa build>/options.json`
and update its help topic in `main.c`. The build stops if they do not match.
