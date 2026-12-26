# RK3588 Control

A control panel for RK3588 computers with Windows 11 ARM64: processor, GPU and
NPU speeds, temperatures, power profile and graphics switches. Its Help page
explains each setting.

| Part | What |
| --- | --- |
| `app/` | `RkControl.exe`. Processor limits go into the Windows power plans and need no driver. |
| [rkclock](../../drivers/power/rkclock) | the driver for `ACPI\RKCP0C10`: GPU and NPU speeds |
| `firmware/` | the TF-A service that changes a clock and its voltage together |
| `d3d12/` | `D3d12Games.exe`: puts vkd3d-proton and DXVK beside Direct3D 12 games |
| `hosttest/`, `test/` | checks for a PC and for the board |

## Settings

| Setting | Choices | Default |
| --- | --- | --- |
| Profile | Powersave, Balanced, Performance (Windows' power mode) | Balanced |
| Processor | top speed of the big and the little cores | full speed |
| GPU | 300 to 800 MHz; 900 with "Allow higher speeds" | Automatic: 400, 750 or 800 by profile |
| NPU | 300 to 800 MHz; 900 and 1000 with "Allow higher speeds" | Automatic: 750 at work, 300 idle |
| Fan | Automatic (default, cooler, quieter), full speed, off; only where the firmware offers it (ODROID-M2) | Automatic |
| Graphics switches | for all programs or for one | on |

Powersave holds the processor at 1416 MHz and the GPU at 400 MHz at most.

## Limits

- GPU and NPU control need firmware with this service. On older firmware the
  NPU has no Automatic, stops at 750 MHz and defaults to 300.
- From 85 C the speeds go down step by step, at 95 C to the lowest at once.
- If Windows crashes within a minute of a new speed above 750 MHz, the next
  start goes back to Automatic.
- The Direct3D 12 switch leaves games with anti-cheat alone.

## Another board

Set `PcdOsGpuRk806Id`, `PcdOsGpuMemRk806Id` and `PcdOsGpuMicroVolts` in its
EDK2 `.dsc`: the RK806 regulators of the GPU and of its memory, and their
voltage at boot. For the fan row, give it a fan table like the ODROID-M2's
`Fan.asl`. Take the regulators from the schematic; a wrong regulator can damage the
board.

## Build and install

```sh
tools/driver-build/build.py nova rkclock
tools/rkcontrol/app/build.sh       # app/out/RkControl.exe
tools/rkcontrol/d3d12/build.sh     # d3d12/out/D3d12Games.exe
```

The scripts need LLVM 22 and `VITA_WIN_TOOLCHAIN` (MSVC CRT and Windows SDK).
Put the app, its `LICENSE` and the driver package beside `Install-RkControl.ps1`
and run that as administrator; `-Remove` undoes it.
