# Indiedroid Nova (RK3588S) driver inputs

What the Nova build needs besides the driver sources: patches for the
sources that are not in this tree, and a header. The build copies a
driver's source to a work folder, applies its patches there and builds the
copy; the sources are never changed by a build.

| Driver | Source | Patches (`patches/`) |
| --- | --- | --- |
| rk3xuart, rk3xspi, csaudiork3x, rk3xi2sbus | this branch, the same source as the RG Vita Pro | none |
| rk3xpwm, novausbcpd, novanull, rtkh5bt, rkclock | this branch: ours | none |
| pl330dma, rkohci, vdpu383 | upstream's `next-integration` at 7d87cb0, ahead of its main | none |
| es8323 | [Rockchip-Windows-Drivers](https://github.com/worproject/Rockchip-Windows-Drivers) e00e70d | `es8323-0001..0003` |
| dwcmshc (microSD) | this branch, the same source as the RG Vita Pro (since 1.0.0.4; not yet run on the board) | none |
| dwmshcsdio (SDIO host for Wi-Fi) | this branch: dwcmshc's source under a second name, with its own INF (since 0.1.0.7; not yet run on the board) | none |
| if_re (Ethernet) | [if_re-win](https://github.com/coolstar/if_re-win) 2d2a45d | `if_re-0001..0005`; 0002 to 0004 from [Meari-Prototype](https://github.com/Meari-Prototype/if_re-win) (MIT) |

Two INF lines differ in the Nova's packages, because the RK3588 firmware
uses `RKCP3003` for its I2S controllers and the RK3576 firmware for SPI:
rk3xspi binds `RKCP3007` instead of `RKCP3003`, and rk3xi2sbus binds
`RKCP3003` instead of `RKCP3004`.

`rk3xi2c-0001` is for a build of Rockchip-Windows-Drivers' rk3xi2c that the
image does not use (it ships upstream's binary).

`trace_stub.h` replaces dwcmshc's `trace.h`: the build has no `tracewpp.exe`,
so WPP tracing is compiled out.

Not combined, and why:

- The microSD and SDIO hosts are one source, dwcmshc, but two packages:
  `dwcmshc.sys` is the boot disk's driver and `dwmshcsdio.sys` (built with
  `MSHC_SERVICE=dwmshcsdio`) is the Wi-Fi host's. The Wi-Fi host can then be
  changed, or go back to an older file, without touching the disk Windows
  boots from. `rk_mshc_soc.h` marks both RK3588 controllers `Sip`: the card
  clock is in the secure CRU and the card slot's regulators are RK806 rails,
  so rate, phases and voltages go through the firmware's SiP SD/MMC service.
  The SDIO controller's rails are fixed (`fixed-io-voltage`), so no
  regulator is asked for there.
- es8323 here is the RG Vita Pro's, with its speaker amplifiers; the Nova's
  is Rockchip-Windows-Drivers' with the headset microphone patches.
