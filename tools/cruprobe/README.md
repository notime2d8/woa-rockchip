# vitacruprobe

One-shot, read-only kernel driver that dumps the RK3576 clock registers
(CRU at 0x27200000: PLLs, selects and gates of the main, PHP, secure-NS and
PMU blocks), and a script that turns the dump into rates with a Linux
kernel's clock table. The CPU cluster blocks are not read: the firmware
owns them, and CPU, GPU and DDR rates come from SCMI. For the RK3588 see below.

Build as `tools/ddrprobe` (WDK under Wine): `cl /kernel /Zl /O2 /GS-
cruprobe.c`, link `/driver /subsystem:native /entry:DriverEntry
ntoskrnl.lib hal.lib ntstrsafe.lib libcntpr.lib`, sign with the test
certificate. Run with test signing on:

    sc.exe create vitacruprobe type= kernel start= demand binPath= C:\path\vitacruprobe.sys
    sc.exe start vitacruprobe
    reg query HKLM\SYSTEM\CurrentControlSet\Services\vitacruprobe\Parameters /v Regs
    sc.exe stop vitacruprobe & sc.exe delete vitacruprobe

`Regs` is pairs of 32-bit words: offset in the CRU, value. Then:

    rk3576clk.py clk-rk3576.c rates regs.hex clk_summary.txt

The register list in `cruprobe.c` is `rk3576clk.py clk-rk3576.c offsets`
without the 0x48000 block.

RG Vita Pro, 2026-12-23, idle desktop, against the same board's Android:
every device clock a Windows driver depends on has Android's rate (video
decoder 594/198/1000 MHz, I2C and SPI 198, UART 24, SAI1 12.288). Different:
`clk_cpll_div10` 50 MHz for 100 (so the peripheral register bus,
`pclk_bus_root`, runs at half), `clk_cpll_div2` 250 for 500, `clk_cpll_div4`
125 for 250, `hclk_ddr_root` 250 for 500, `aclk_php_root` 297 for 250 and
`aclk_vop_root` 702 for 500: Linux sets these when it starts, the firmware
leaves the loader's values. 511 of 525 clocks run; Android has 353 of them
gated.

## RK3588

`cruprobe-rk3588.c` is the same for the RK3588 and RK3588S: all clock units,
the ring oscillators and memory read margins of the CPU and GPU, the bus
priorities of GPU and display, and the GPU's set-up registers. Build and run
it the same way. Its `Regs` pairs are physical address, value.

    rk3588clk.py regs regs.hex > windows.txt
    rk3588clk.py clk-rk3588.c rates regs.hex [other dump] [name...]

`rates` takes either form, and compares two dumps. PPLL reads as 24 MHz with
our firmware, which leaves its mode bits at the reset value. It is set for
100 MHz and must run at that: Ethernet on PCIe has no other reference.
