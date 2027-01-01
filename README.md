# Windows 11 drivers for the RG Vita Pro, Indiedroid Nova and ODROID-M2

Windows 11 ARM64 drivers and control panels for the Anbernic RG Vita Pro
(RK3576, 23H2 only), the ameriDroid Indiedroid Nova and the Hardkernel ODROID-M2
(RK3588S, 26H2). A fork of [gahingwoo/woa-rockchip](https://github.com/gahingwoo/woa-rockchip).

**To install Windows, use
[windows-on-rk35xx](https://github.com/notime2d8/windows-on-rk35xx).** It also
links the firmware, graphics and Wi-Fi projects.

| Both boards | For | Vita Pro | Nova |
| --- | --- | --- | --- |
| `sd/dwcmshc` | microSD | 9.99.0.19 | 1.0.0.9 |
| `i2c/rk3xi2c` | I2C | 1.0.0.22 | 1.0.0.22 |
| `spi/rk3xspi` | SPI | 1.0.0.17 | 1.0.0.17 |
| `gpio/rk3xgpio` | GPIO | 1.0.0.3 | 1.0.0.3 |
| `adc/rk3xsaradc` | keys | 1.0.0.15 | 1.0.0.15 |
| `audio/csaudiork3x` | sound | 1.0.1.12 | 1.0.1.12 |
| `audio/rk3xi2sbus` | sound bus | 1.0.0.18 | 1.0.0.18 |
| `bluetooth/rtkh5bt` | Bluetooth | 0.1.0.3 | 0.1.0.3 |
| `dma/pl330dma` | sound DMA | 1.0.0.17 | 1.1.0.3 |
| `video/vdpu383` | video decoder | 1.0.0.8 | 23.0.0.5 |

| RG Vita Pro | For | Version |
| --- | --- | --- |
| `input/vitapad` | gamepad, rumble, stick lights | 1.0.0.27 |
| `input/vitarmi` | touchscreen | 1.0.0.17 |
| `input/rk806pwrkey` | power key | 1.0.0.16 |
| `sensors/vitaacc` | motion sensors | 1.0.0.21 |
| `power/vitabatt` | battery, status lights | 0.2.3.0 |
| `power/vitacpufreq` | CPU and GPU speed and voltage | 1.0.0.29 |
| `usb/vitausbc` | USB-C port | 0.4.0.3 |
| `audio/codecs/es8323` | speakers, headphones, microphone | 1.0.0.26 |
| `hal/HalExtRk3576Timer` | timer for CPU idle | 1.0.0.1 |
| `tools/vitacontrol` | VitaControl, the settings panel | 1.0.72 |

| Indiedroid Nova | For | Version |
| --- | --- | --- |
| `power/rkclock` | CPU, GPU and NPU speed, fan | 1.0.0.13 |
| `usb/novausbcpd` | USB-C port, DisplayPort | 1.0.0.8 |
| `serial/rk3xuart`, `pwm/rk3xpwm` | 40-pin header | 0.1.0.3, 0.1.0.1 |
| `usb/rkohci`, `sd/dwcsdhc`, `video/rkvenc` | USB 1.1 (untested), eMMC, video encoder | 23.0.0.2, 23.0.0.7, 0.1.0.1 |
| `input/rk806pwrkey` | power button: untested | 1.0.0.17 |
| `tools/rkcontrol` | RK3588 Control, the settings panel | 1.0.0.22 |
| `tools/pincontrol` | Pin Control, for the 40-pin header | 1.5 |

The ODROID-M2 takes the Nova's, plus these. None has run on a board yet.

| ODROID-M2 | For | Version |
| --- | --- | --- |
| `net/dwc_eqos` | Ethernet | 1.0.0.2 |
| `audio/codecs/es8316` | headphone and microphone pins | 1.0.0.1 |

## Build

On Linux: [tools/driver-build](tools/driver-build/README.md). On Windows: Visual
Studio and the WDK, as upstream. Everything is test-signed.

Take care with the drivers Windows starts from (`dwcmshc`, `rk3xgpio`,
`rk3xi2c`): back up the card first. Never recreate
`Services\dwcmshc\Parameters`; Windows then stops with 0x7B.

## Thanks and licences

Built on the work of [gahingwoo](https://github.com/gahingwoo), CoolStar,
[worproject](https://github.com/worproject/Rockchip-Windows-Drivers) and the
Linux kernel. Changed drivers keep their licence
([THIRD_PARTY.md](THIRD_PARTY.md)); new files name theirs, GPL-2.0-only or
BSD-2-Clause-Patent.
