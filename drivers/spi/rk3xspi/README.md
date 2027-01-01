# rk3xspi: Rockchip SPI controller (Windows on ARM)

English | [简体中文](README.zh-CN.md)

SpbCx driver for the Rockchip SPI master (`rockchip,rk3066-spi`), built like
the [I2C driver](../../i2c/rk3xi2c). The transfer code follows Linux
`spi-rockchip.c`.

| SoC | Device | Controllers |
| --- | --- | --- |
| RK3576 | `ACPI\RKCP3003` | SPI0 to SPI4, from 0x2ACF0000 |
| RK3588 | `ACPI\RKCP3007` | SPI0 to SPI3, from 0xFEB00000; SPI4 at 0xFECB0000 |

On the RK3588, `RKCP3003` is the I2S controller, so a package must bind only
its own SoC's ID. The INF here has the RK3576 one; `build.py nova` changes it.
The driver refuses addresses it does not know ([spi_soc.h](spi_soc.h)). The
flash controller (SFC) is left to UEFI.

Reads, writes, sequences and full duplex (`IOCTL_SPB_FULL_DUPLEX`) work. A
sequence is one transfer with chip select held. Transfers of 40 us or more use
the interrupt, shorter ones are polled.

## Limits

- 8-bit frames only.
- No DMA.
- The input clock is assumed to be 200 MHz.

On the RG Vita Pro it serves the gamepad.

## Build

```sh
tools/driver-build/build.py vita rk3xspi     # or nova
```

Or run `build.cmd` from a WDK prompt.
