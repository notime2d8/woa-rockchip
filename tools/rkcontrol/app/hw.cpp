// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, Notime2d8
#include <windows.h>
#include <initguid.h>
#include "hw.h"
#include <cfgmgr32.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <powrprof.h>
#include <stdlib.h>
#include <wchar.h>

namespace {
const GUID kProcessor = { 0x54533251, 0x82be, 0x4824, { 0x96, 0xc1, 0x47, 0xb6, 0x0b, 0x74, 0x0d, 0x00 } };
// PROCFREQMAX: the little cores; PROCFREQMAX1: the big ones
const GUID kMaxLittle = { 0x75b0ae3f, 0xbce0, 0x45a7, { 0x8c, 0x89, 0xc9, 0x61, 0x1c, 0x25, 0xe1, 0x00 } };
const GUID kMaxBig = { 0x75b0ae3f, 0xbce0, 0x45a7, { 0x8c, 0x89, 0xc9, 0x61, 0x1c, 0x25, 0xe1, 0x01 } };
// PROCTHROTTLEMIN and PROCTHROTTLEMIN1: the slowest they may go, percent
const GUID kMinSpeed[] = {
    { 0x893dee8e, 0x2bef, 0x41e0, { 0x89, 0xc6, 0xb5, 0x5d, 0x09, 0x29, 0x96, 0x4c } },
    { 0x893dee8e, 0x2bef, 0x41e0, { 0x89, 0xc6, 0xb5, 0x5d, 0x09, 0x29, 0x96, 0x4d } },
};
const wchar_t kSavedKey[] = L"Software\\RkControl\\BeforeProfiles";    // HKLM, written by the installer
const GUID kModes[] = {
    { 0x961cc777, 0x2547, 0x4f9d, { 0x81, 0x74, 0x7d, 0x86, 0x18, 0x1b, 0x8a, 0x7a } },
    {},
    { 0xded574b5, 0x45a0, 0x4f42, { 0x87, 0x37, 0x46, 0x34, 0x5c, 0x09, 0xc2, 0x38 } },
};
using OverlayGet = DWORD(WINAPI *)(GUID *);
using OverlaySet = DWORD(WINAPI *)(const GUID *);

// Windows turns a limit in MHz into a percentage of the top speed, rounded up,
// and the firmware takes the next speed at or above that: 1416 of 1800 gave
// 1608. So a little core's limit is written as the whole percentage below it.
// The big cores' speeds are whole percentages as they are.
constexpr DWORD kLittleSteps[] = { 1008, 1200, 1416, 1608 };

DWORD LittleLimit(DWORD mhz)
{
    for (DWORD rate : kLittleSteps)
        if (mhz == rate) return mhz * 100 / kLittleTop * kLittleTop / 100;
    return mhz;
}

DWORD LittleShown(DWORD limit)
{
    for (DWORD rate : kLittleSteps)
        if (limit == LittleLimit(rate)) return rate;
    return limit;
}

template <class T> T Powrprof(const char *name)
{
    return (T)(void *)GetProcAddress(GetModuleHandleW(L"powrprof.dll"), name);
}

class WindowsHardware final : public Hardware {
public:
    WindowsHardware()
    {
        // The kind of each core: the higher class is the faster one.
        BYTE top = 0;
        ULONG bytes = 0;
        GetSystemCpuSetInformation(nullptr, 0, &bytes, GetCurrentProcess(), 0);
        if (BYTE *data = bytes ? (BYTE *)calloc(1, bytes) : nullptr) {
            BYTE kind[64] = {};
            if (GetSystemCpuSetInformation((SYSTEM_CPU_SET_INFORMATION *)data, bytes, &bytes, GetCurrentProcess(), 0))
                for (ULONG at = 0; at < bytes; at += ((SYSTEM_CPU_SET_INFORMATION *)(data + at))->Size) {
                    const auto &set = ((SYSTEM_CPU_SET_INFORMATION *)(data + at))->CpuSet;
                    if (set.LogicalProcessorIndex >= 64) continue;
                    kind[set.LogicalProcessorIndex] = set.EfficiencyClass;
                    top = max(top, set.EfficiencyClass);
                }
            for (int i = 0; i < 64; i++) big_[i] = top && kind[i] == top;
            free(data);
        }
        if (PdhOpenQueryW(nullptr, 0, &query_) != ERROR_SUCCESS) return;
        Add(L"\\Processor Information(*)\\Actual Frequency", &speed_);
        if (!speed_) Add(L"\\Processor Information(*)\\Processor Frequency", &speed_);
        Add(L"\\GPU Engine(*)\\Utilization Percentage", &gpu_);
        PdhCollectQueryData(query_);
        Times(&idle_, &all_);
    }

    void Sample(Live *live) override
    {
        *live = {};
        live->cpuLoad = live->gpuLoad = -1;
        live->clock = Status(live);
        ULONGLONG idle, all;
        if (Times(&idle, &all) && all > all_) live->cpuLoad = 100.0 * (1.0 - (double)(idle - idle_) / (double)(all - all_));
        idle_ = idle, all_ = all;
        MEMORYSTATUSEX memory = { sizeof memory };
        if (GlobalMemoryStatusEx(&memory)) {
            live->memoryTotal = memory.ullTotalPhys / 1073741824.0;
            live->memoryUsed = (memory.ullTotalPhys - memory.ullAvailPhys) / 1073741824.0;
        }
        if (!query_ || PdhCollectQueryData(query_) != ERROR_SUCCESS) return;
        Each(speed_, [&](const wchar_t *name, double value) {
            const wchar_t *comma = wcschr(name, L',');
            if (!comma || comma[1] < L'0' || comma[1] > L'9') return;    // the totals
            DWORD &mhz = big_[_wtoi(comma + 1) & 63] ? live->bigMhz : live->littleMhz;
            mhz = max(mhz, (DWORD)value);
        });
        Measure(live);
        // As Task Manager: the busiest engine, each the sum over its programs.
        double engine[16] = {};
        if (Each(gpu_, [&](const wchar_t *name, double value) {
                if (const wchar_t *at = wcsstr(name, L"_eng_")) engine[_wtoi(at + 5) & 15] += value;
            })) {
            live->gpuLoad = 0;
            for (double e : engine) live->gpuLoad = max(live->gpuLoad, min(e, 100.0));
        }
    }

    ClockState SetClocks(const RKCLOCK_SETTINGS &settings) override
    {
        ClockState state;
        HANDLE device = Open(GENERIC_READ | GENERIC_WRITE, &state);
        if (device == INVALID_HANDLE_VALUE) return state;
        DWORD done;
        RKCLOCK_SETTINGS copy = settings;
        const BOOL ok = DeviceIoControl(device, IOCTL_RKCLOCK_SET, &copy, sizeof copy, nullptr, 0, &done, nullptr);
        CloseHandle(device);
        return ok ? ClockState::Ready : ClockState::Failed;
    }

    bool SetFan(DWORD mode) override
    {
        ClockState state;
        HANDLE device = Open(GENERIC_READ | GENERIC_WRITE, &state);
        if (device == INVALID_HANDLE_VALUE) return false;
        DWORD done;
        const BOOL ok = DeviceIoControl(device, IOCTL_RKCLOCK_FAN_SET, &mode, sizeof mode, nullptr, 0, &done, nullptr);
        CloseHandle(device);
        return ok;
    }

    bool GetLimits(Limits *l) override
    {
        GUID *scheme = nullptr;
        if (PowerGetActiveScheme(nullptr, &scheme) != ERROR_SUCCESS) return false;
        const bool ok = PowerReadACValueIndex(nullptr, scheme, &kProcessor, &kMaxBig, &l->big) == ERROR_SUCCESS &&
                        PowerReadACValueIndex(nullptr, scheme, &kProcessor, &kMaxLittle, &l->little) == ERROR_SUCCESS;
        LocalFree(scheme);
        l->little = LittleShown(l->little);
        return ok;
    }

    bool SetLimits(const Limits &l) override
    {
        bool ok = true;
        GUID scheme;
        for (ULONG i = 0;; i++) {
            DWORD size = sizeof scheme;
            if (PowerEnumerate(nullptr, nullptr, nullptr, ACCESS_SCHEME, i, (UCHAR *)&scheme, &size) != ERROR_SUCCESS) break;
            ok &= Write(scheme, kMaxBig, l.big) && Write(scheme, kMaxLittle, LittleLimit(l.little));
        }
        GUID *active = nullptr;
        if (PowerGetActiveScheme(nullptr, &active) != ERROR_SUCCESS) return false;
        ok &= PowerSetActiveScheme(nullptr, active) == ERROR_SUCCESS;    // takes the new values
        LocalFree(active);
        ok &= WriteProfiles(l) && Reapply();
        Limits now;
        return ok && GetLimits(&now) && now.big == l.big && now.little == l.little;
    }

    PowerMode GetMode() override
    {
        const auto get = Powrprof<OverlayGet>("PowerGetEffectiveOverlayScheme");
        GUID mode;
        if (!get || get(&mode) != ERROR_SUCCESS) return PowerMode::Unknown;
        for (int i = 0; i < 3; i++)
            if (IsEqualGUID(mode, kModes[i])) return (PowerMode)i;
        return PowerMode::Unknown;
    }

    bool SetMode(PowerMode mode) override
    {
        const auto set = Powrprof<OverlaySet>("PowerSetActiveOverlayScheme");
        Limits l;
        return set && GetLimits(&l) && WriteProfiles(l) && set(&kModes[(int)mode]) == ERROR_SUCCESS;
    }

    bool Profiles(bool on) override
    {
        bool ok = true;
        for (int i = 0; i < 8; i++) {
            const Entry e = Which(i);
            const GUID &mode = kModes[(int)e.mode];
            const auto read = i & 1 ? PowerReadDCValueIndex : PowerReadACValueIndex;
            const auto write = i & 1 ? PowerWriteDCValueIndex : PowerWriteACValueIndex;
            const wchar_t name[] = { (wchar_t)(L'0' + i), 0 };
            DWORD value = 0, size = sizeof value;
            const bool saved = RegGetValueW(HKEY_LOCAL_MACHINE, kSavedKey, name, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS;
            if (on && !saved && read(nullptr, &mode, &kProcessor, e.setting, &value) == ERROR_SUCCESS)
                ok &= RegSetKeyValueW(HKEY_LOCAL_MACHINE, kSavedKey, name, REG_DWORD, &value, sizeof value) == ERROR_SUCCESS;
            if (!on && saved) ok &= write(nullptr, &mode, &kProcessor, e.setting, value) == ERROR_SUCCESS;
        }
        if (!on && ok) RegDeleteTreeW(HKEY_LOCAL_MACHINE, kSavedKey);   // kept for another try otherwise
        Limits l;
        return ok && (!on || (GetLimits(&l) && WriteProfiles(l))) && Reapply();
    }

private:
    struct Entry { PowerMode mode; const GUID *setting; };
    static Entry Which(int i)    // the even ones plugged in, the odd ones on battery
    {
        static const GUID *const all[] = { &kMaxLittle, &kMaxBig, &kMinSpeed[0], &kMinSpeed[1] };
        return { i < 4 ? PowerMode::Powersave : PowerMode::Performance, all[i / 2] };
    }

    static bool WriteProfiles(const Limits &l)
    {
        const GUID &save = kModes[(int)PowerMode::Powersave], &fast = kModes[(int)PowerMode::Performance];
        return Write(save, kMaxLittle, LittleLimit(l.little ? min(l.little, kPowersaveTop) : kPowersaveTop)) &&
               Write(save, kMaxBig, l.big ? min(l.big, kPowersaveTop) : kPowersaveTop) &&
               // Not a flat 100: the lowest speed wins over the highest in Windows.
               Write(fast, kMinSpeed[0], l.little ? l.little * 100 / kLittleTop : 100) &&
               Write(fast, kMinSpeed[1], l.big ? l.big * 100 / kBigTop : 100);
    }

    bool Reapply()    // Windows reads a mode's values when it is set
    {
        const auto set = Powrprof<OverlaySet>("PowerSetActiveOverlayScheme");
        const PowerMode now = GetMode();
        return now == PowerMode::Unknown || (set && set(&kModes[(int)now]) == ERROR_SUCCESS);
    }

    void Add(const wchar_t *path, PDH_HCOUNTER *counter)
    {
        if (PdhAddEnglishCounterW(query_, path, 0, counter) != ERROR_SUCCESS) *counter = nullptr;
    }

    template <class F> static bool Each(PDH_HCOUNTER counter, F use)
    {
        DWORD size = 0, count = 0;
        if (!counter || PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, nullptr) != (PDH_STATUS)PDH_MORE_DATA) return false;
        auto *items = (PDH_FMT_COUNTERVALUE_ITEM_W *)malloc(size);
        const bool ok = items && PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &size, &count, items) == ERROR_SUCCESS;
        for (DWORD i = 0; ok && i < count; i++)
            if (items[i].FmtValue.CStatus == PDH_CSTATUS_VALID_DATA || items[i].FmtValue.CStatus == PDH_CSTATUS_NEW_DATA) use(items[i].szName, items[i].FmtValue.doubleValue);
        free(items);
        return ok;
    }

    static bool Times(ULONGLONG *idle, ULONGLONG *all)
    {
        FILETIME i, k, u;
        *idle = *all = 0;
        if (!GetSystemTimes(&i, &k, &u)) return false;
        const auto value = [](const FILETIME &f) { return (ULONGLONG)f.dwHighDateTime << 32 | f.dwLowDateTime; };
        *idle = value(i);
        *all = value(k) + value(u);    // the kernel's includes idle
        return true;
    }

    static bool Write(const GUID &scheme, const GUID &setting, DWORD mhz)
    {
        return PowerWriteACValueIndex(nullptr, &scheme, &kProcessor, &setting, mhz) == ERROR_SUCCESS &&
               PowerWriteDCValueIndex(nullptr, &scheme, &kProcessor, &setting, mhz) == ERROR_SUCCESS;
    }

    static HANDLE Open(DWORD access, ClockState *state)
    {
        wchar_t path[512];
        GUID guid = GUID_DEVINTERFACE_RKCLOCK;
        *state = ClockState::NoDevice;
        if (CM_Get_Device_Interface_ListW(&guid, nullptr, path, ARRAYSIZE(path), CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || !path[0])
            return INVALID_HANDLE_VALUE;
        HANDLE device = CreateFileW(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (device == INVALID_HANDLE_VALUE) *state = GetLastError() == ERROR_ACCESS_DENIED ? ClockState::NoAccess : ClockState::Failed;
        return device;
    }

    // The clocks as the chip counts them, in place of Windows' numbers. They
    // move many times a second, so the mean of a few readings.
    static void Measure(Live *live)
    {
        ClockState state;
        HANDLE device = Open(GENERIC_READ, &state);
        if (device == INVALID_HANDLE_VALUE) return;
        DWORD sum[RKCLOCK_CLUSTERS] = {}, count[RKCLOCK_CLUSTERS] = {};
        for (int n = 0; n < 5; n++) {
            RKCLOCK_CPU cpu;
            DWORD done = 0;
            if (n) Sleep(40);
            if (!DeviceIoControl(device, IOCTL_RKCLOCK_CPU, nullptr, 0, &cpu, sizeof cpu, &done, nullptr) || done != sizeof cpu) break;
            for (int i = 0; i < RKCLOCK_CLUSTERS; i++)
                if (cpu.Mhz[i]) sum[i] += cpu.Mhz[i], count[i]++;
        }
        CloseHandle(device);
        const auto mean = [&](int i) { return count[i] ? (sum[i] + count[i] / 2) / count[i] : 0; };
        const DWORD little = mean(0), big = max(mean(1), mean(2));
        if (!little || !big) return;    // an older driver
        live->littleMhz = little, live->bigMhz = big, live->measured = true;
    }

    static ClockState Status(Live *live)
    {
        ClockState state;
        HANDLE device = Open(GENERIC_READ, &state);
        if (device == INVALID_HANDLE_VALUE) return state;
        DWORD done = 0;
        const BOOL ok = DeviceIoControl(device, IOCTL_RKCLOCK_STATUS, nullptr, 0, &live->status, sizeof live->status, &done, nullptr);
        DWORD told = 0;
        if (!DeviceIoControl(device, IOCTL_RKCLOCK_HEAT, nullptr, 0, &live->heat, sizeof live->heat, &told, nullptr) || told != sizeof live->heat) live->heat = {};
        DWORD busy;
        live->npuAutomatic = DeviceIoControl(device, IOCTL_RKCLOCK_LOAD, nullptr, 0, &busy, sizeof busy, &told, nullptr) && told == sizeof busy;
        live->hasFan = DeviceIoControl(device, IOCTL_RKCLOCK_FAN, nullptr, 0, &live->fan, sizeof live->fan, &told, nullptr) && told == sizeof live->fan;
        CloseHandle(device);
        return ok && done == sizeof live->status && live->status.Size == sizeof live->status ? ClockState::Ready : ClockState::Failed;
    }

    bool big_[64] = {};
    PDH_HQUERY query_ = nullptr;
    PDH_HCOUNTER speed_ = nullptr, gpu_ = nullptr;
    ULONGLONG idle_ = 0, all_ = 0;
};

class SimulatedHardware final : public Hardware {
public:
    SimulatedHardware(bool device, bool fastNpu, bool fan) : device_(device), old_(!fastNpu), hasFan_(fan) { settings_.Want[1] = old_ ? RKCLOCK_NPU_DEFAULT : 0; }
    void Sample(Live *live) override
    {
        *live = {};
        live->clock = device_ ? ClockState::Ready : ClockState::NoDevice;
        live->cpuLoad = 37, live->gpuLoad = 62;
        live->bigMhz = Speed(limits_.big ? limits_.big : kBigTop, 1200);
        live->littleMhz = Speed(limits_.little ? limits_.little : kLittleTop, 1008);
        live->measured = device_;
        live->npuAutomatic = device_ && !old_;
        if (device_ && live->bigMhz == kBigTop) live->bigMhz = 2254;
        if (device_ && live->littleMhz == kLittleTop) live->littleMhz = 1864;
        live->hasFan = hasFan_;
        if (hasFan_) live->fan = { fan_, fan_ == RKCLOCK_FAN_ALWAYS_ON ? 100u : fan_ == RKCLOCK_FAN_PERFORMANCE ? 88u : 0u };
        live->memoryUsed = 2.4, live->memoryTotal = 3.9;
        RKCLOCK_STATUS &s = live->status;
        s.Size = sizeof s;
        s.High = settings_.High;
        live->heat = { kLittleTop, kBigTop, 85 };
        static const int heat[RKCLOCK_ZONES] = { 52300, 58100, 57200, 51000, 50400, 61500, 49500 };
        memcpy(s.MilliC, heat, sizeof heat);
        for (int i = 0; i < RKCLOCK_UNITS; i++) {
            const unsigned gpuTop = old_ ? 900u : 1000u, want = settings_.Want[i], goal = i ? want ? want : CP_NPU_IDLE : CpGpuGoal((unsigned)mode_, want, settings_.High, gpuTop);
            s.Unit[i] = { i ? old_ ? 750u : 1000u : gpuTop, want, 1000, goal, goal >= 900 ? goal - 7 : goal ? goal : 750u, i ? old_ ? 800000u : 850000u : goal == 1000 ? 850000u : goal == 900 ? 800000u : 750000u };
        }
    }
    ClockState SetClocks(const RKCLOCK_SETTINGS &s) override
    {
        if (!device_) return ClockState::NoDevice;
        settings_ = s;
        return ClockState::Ready;
    }
    bool SetFan(DWORD mode) override { fan_ = mode; return hasFan_; }
    bool GetLimits(Limits *l) override { *l = limits_; return true; }
    bool SetLimits(const Limits &l) override { limits_ = l; return true; }
    PowerMode GetMode() override { return mode_; }
    bool SetMode(PowerMode m) override { mode_ = m; return true; }
    bool Profiles(bool) override { return true; }

private:
    DWORD Speed(DWORD top, DWORD idle) const
    {
        return mode_ == PowerMode::Performance ? top : min(idle, top);
    }
    bool device_, old_, hasFan_;
    DWORD fan_ = RKCLOCK_FAN_BALANCED;
    RKCLOCK_SETTINGS settings_ = { sizeof(RKCLOCK_SETTINGS), 0, { 0, 0 } };
    Limits limits_ = { 0, 0 };
    PowerMode mode_ = PowerMode::Balanced;
};
}

Hardware *CreateWindowsHardware() { return new WindowsHardware; }
Hardware *CreateSimulatedHardware(bool device, bool fastNpu, bool fan) { return new SimulatedHardware(device, fastNpu, fan); }
