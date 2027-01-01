// SPDX-License-Identifier: BSD-2-Clause-Patent
// What vitacpufreq tells a program that asks (1.0.0.11; sensors 1.0.0.13): the VitaControl
// Performance page. Open the device interface and send IOCTL_VITACPUFREQ_STATUS
// with a struct vitacpufreq_status as the output buffer.
#pragma once

// {6B1F4A0E-93C2-4D57-8E1B-2A7C5D90F3E4}
DEFINE_GUID(GUID_DEVINTERFACE_VITACPUFREQ, 0x6b1f4a0e, 0x93c2, 0x4d57, 0x8e, 0x1b, 0x2a, 0x7c, 0x5d, 0x90, 0xf3, 0xe4);

#define IOCTL_VITACPUFREQ_STATUS CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS)

// 1.0.0.18: input one ULONG, 1 = keep the GPU at its max speed (no load scaling), 0 = scale.
// 1.0.0.20: the same value also holds both CPU clusters at their top allowed speed (unless Parameters\CpuPin = 0).
// VitaControl sends it when Windows' power mode enters or leaves Best performance, and
// stores the same value as Parameters\GpuPin, which the driver reads when it starts.
#define IOCTL_VITACPUFREQ_SET_GPU_PIN CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_WRITE_ACCESS)

// 1.0.0.21: input one ULONG, 1 = Best efficiency power mode: both clusters stay at 1416 MHz or less
// (the fastest speed at the lowest voltage) unless the load asks for more for half a second.
// VitaControl sends it on power mode changes and stores it as Parameters\Eco.
#define IOCTL_VITACPUFREQ_SET_ECO CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_WRITE_ACCESS)

#define VITACPUFREQ_UNKNOWN 0xFFFFFFFFu

struct vitacpufreq_status {
    unsigned int size;            // sizeof(struct vitacpufreq_status)
    unsigned int running;         // 0: the governor is stopped
    unsigned int cpu_mhz[2];      // little (A53), big (A72): now
    unsigned int cpu_load[2];     // percent, mean of the last second
    unsigned int cpu_rail_mv[2];
    int temp_c;                   // hottest SoC sensor; -273 unknown
    unsigned int gpu_mhz;         // 0: the GPU is left to the graphics driver (GpuMaxMhz not set)
    unsigned int gpu_cap_mhz;     // the most it may go now (GpuMaxMhz, less when hot)
    unsigned int gpu_rail_mv;
    unsigned int gpu_busy;        // percent, mean of the last second; VITACPUFREQ_UNKNOWN: no answer from the Mali driver
    // 1.0.0.13 (only when the buffer has room for them; size says what was filled):
    unsigned int zone_count;      // zones the firmware reported: 6, or 3 on older firmware
    int zone_c[6];                // thermal zones 0-5 (Thermal.asl): SoC, big, little, DDR, NPU, GPU; -273 none
    unsigned int gpu_sensor;      // the zone the GPU's heat cap follows; 6 = the hottest
    unsigned int level[3];        // heat level of little, big, GPU: 0 normal, 1 warm (85 C), 2 hot (95 C)
};
#define VITACPUFREQ_STATUS_V1_SIZE (13 * 4)   // the 1.0.0.11 struct, up to gpu_busy
