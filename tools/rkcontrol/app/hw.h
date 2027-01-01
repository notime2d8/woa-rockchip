// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, Notime2d8
// What RK3588 Control reads and sets, behind one interface, so the window can
// also run on a made-up board (--simulate).
#pragma once
#include <windows.h>
#include "../../../drivers/power/rkclock/rkclockctl.h"
#include "../../../drivers/power/rkclock/clock_policy.h"

// The processor's top speeds as Windows and the firmware name them; the real
// ones differ by chip (2400 is about 2250 on the Nova, 1800 about 1860).
constexpr DWORD kBigTop = 2400, kLittleTop = 1800;
// The most either kind runs at in Powersave: the last step before the voltage climbs.
constexpr DWORD kPowersaveTop = 1416;

enum class ClockState { Ready, NoDevice, NoAccess, Failed };

struct Limits {
    DWORD big, little;      // MHz, 0 = no limit
};

struct Live {
    ClockState clock;
    RKCLOCK_STATUS status;
    double cpuLoad, gpuLoad;            // percent, below 0 unknown
    DWORD bigMhz, littleMhz;            // the fastest core of each kind, 0 unknown
    bool measured;                      // by the chip; false: Windows' number, the speed it asked for
    bool npuAutomatic;                  // the firmware can tell whether the NPU works
    bool hasFan;                        // the board has one that Windows may set
    RKCLOCK_FAN fan;
    RKCLOCK_HEAT heat;                  // zeros: the firmware does not say
    double memoryUsed, memoryTotal;     // GB
};

// Windows' own power modes, shown as Powersave, Balanced and Performance. What
// the first and the last do to the processor is stored in Windows' settings for
// that mode, so the switch in Windows' Settings does the same.
enum class PowerMode { Powersave, Balanced, Performance, Unknown };

struct Hardware {
    virtual ~Hardware() = default;
    virtual void Sample(Live *live) = 0;                    // from the sampling thread only
    virtual ClockState SetClocks(const RKCLOCK_SETTINGS &s) = 0;
    virtual bool SetFan(DWORD mode) = 0;                    // RKCLOCK_FAN_*
    virtual bool GetLimits(Limits *l) = 0;
    virtual bool SetLimits(const Limits &l) = 0;            // every power plan, plugged in and not
    virtual PowerMode GetMode() = 0;
    virtual bool SetMode(PowerMode m) = 0;
    virtual bool Profiles(bool on) = 0;     // on: what the two modes do, false: as Windows had it
};

Hardware *CreateWindowsHardware();
Hardware *CreateSimulatedHardware(bool device, bool fastNpu, bool fan);
