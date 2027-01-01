# vitacpufreq: RG Vita Pro CPU and GPU speed

KMDF driver for `ACPI\RKCP0CF1`. It sets the speed and voltage of both CPU
clusters and of the GPU by load and temperature. The voltage goes up before the
speed and down after it, and every voltage write is read back. After five
faults in a row the CPU stays at 1200 MHz.

## Settings

REG_DWORD values in
`HKLM\SYSTEM\CurrentControlSet\Services\vitacpufreq\Parameters`. Restart the
device after a change. [VitaControl](../../../tools/vitacontrol/README.md) sets
the common ones; `vitacpufreq.inf` describes the rest.

| Value | Meaning | Default |
| --- | --- | --- |
| `MaxMhzLittle`, `MaxMhzBig` | top speed of the A53s and A72s | 0 = 1800 |
| `HighSpeeds` | allows 2016 MHz (A53) and 2208 MHz (A72) in those two | 0 |
| `GpuMaxMhz` | GPU top speed, 300 to 900 | 0 = 700 |
| `GpuHighSpeeds` | allows 800 and 900 MHz in `GpuMaxMhz` | 0 |
| `GpuScale` | GPU speed follows its load; 0 holds the top speed | 1 |
| `VoltageCpu`, `VoltageGpu` | voltage level, see below | 0 |
| `ThermalWarmC`, `ThermalHotC` | CPU slows down step by step, at once | 85, 95 |
| `GpuWarmC` | GPU slows down below 700 MHz; faster speeds go 3 C earlier | 90 |
| `StandbyPark` | no speed changes while the screen is off | 1 |
| `EventLocks` | keeps programs from hanging on a Windows lock fault of this processor (`locks.c`) | 1 |
| `Disable` | 1 turns the driver's control off | 0 |

## Voltage in mV

| Level | A53 1608 / 1800 / 2016 | A72 1608 / 1800 / 2016 / 2208 | GPU 800 / 900 |
| --- | --- | --- | --- |
| 0 Standard (Android's) | 750 / 812.5 / 875 | 725 / 775 / 837.5 / 900 | 750 / 812.5 |
| 1 Undervolt 1 | 737.5 / 793.75 / 856.25 | 718.75 / 750 / 812.5 / 875 | 737.5 / 787.5 |
| 2 Undervolt 2 | 725 / 775 / 837.5 | 712.5 / 725 / 787.5 / 850 | 725 / 762.5 |

Slower speeds all use 712.5 mV. Undervolting can crash some units, so level 2
begins 90 seconds after Windows starts; that leaves time to change it back.

## Build

```sh
tools/driver-build/build.py vita vitacpufreq
```

`tests/test_policy.c` checks the decisions on a PC. The driver needs the RG
Vita Pro firmware, and Mali driver 7.11.47.2759 or later for `GpuScale`.
