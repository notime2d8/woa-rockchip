// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, Notime2d8
#include "graphics.h"
#include "umdname.h"
#include <shellapi.h>
#include <initializer_list>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

namespace {
const wchar_t kGlobal[] = L"SOFTWARE\\VitaMali\\Graphics\\Global", kApps[] = L"SOFTWARE\\VitaMali\\Graphics\\Apps",
              kSeen[] = L"Software\\VitaMali\\Seen",
              kDxvk[] = L"SOFTWARE\\DxvkSwap",
              kD3d12[] = L"SOFTWARE\\D3d12Games", kD3d12Apps[] = L"SOFTWARE\\D3d12Games\\Apps", kD3d12Games[] = L"SOFTWARE\\D3d12Games\\Games",
              kDevice[] = L"SYSTEM\\CurrentControlSet\\Enum\\ACPI\\RKCP7410";    // the RK3588's GPU
const wchar_t kSet[] = L"--graphics-set", kRetry[] = L"--wddm-retry", kRange[] = L"--black-level", kState[] = L"--d3d12-state";
const wchar_t *const kRangeName[(int)Screen::Count] = { L"HdmiRange", L"DpRange" };
// The driver's version.c: what it keeps of a version that did not start.
const wchar_t kParameters[] = L"SYSTEM\\CurrentControlSet\\Services\\maliwddm\\Parameters";
constexpr REGSAM kView = KEY_WOW64_64KEY;

void Path(const wchar_t *program, wchar_t (&path)[MAX_PATH + 64])
{
    if (*program) swprintf_s(path, L"%ls\\%ls", kApps, program);
    else wcscpy_s(path, kGlobal);
}

// DxvkSwap.exe or D3d12Games.exe, by the registry's Program Files: the environment is the user's, and the first runs as administrator.
bool Helper(const wchar_t *name, wchar_t (&path)[MAX_PATH])
{
    wchar_t files[MAX_PATH - 32];
    DWORD size = sizeof files;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion", L"ProgramFilesDir", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY,
                     nullptr, files, &size) != ERROR_SUCCESS) return false;
    swprintf_s(path, L"%ls\\%ls\\%ls.exe", files, name, name);
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

DWORD Run(const wchar_t *path, wchar_t *line, DWORD seconds, DWORD late)    // its exit code; late: when it takes longer
{
    STARTUPINFOW start = { sizeof start };
    PROCESS_INFORMATION run;
    if (!CreateProcessW(path, line, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &start, &run)) return 1;
    DWORD code = 1;
    if (WaitForSingleObject(run.hProcess, seconds * 1000) != WAIT_OBJECT_0) code = late;
    else if (!GetExitCodeProcess(run.hProcess, &code)) code = 1;
    CloseHandle(run.hThread);
    CloseHandle(run.hProcess);
    return code;
}

bool TurnDxvk(bool on)
{
    wchar_t path[MAX_PATH], line[MAX_PATH + 16];
    if (!Helper(L"DxvkSwap", path)) return false;
    swprintf_s(line, L"\"%ls\" --%ls", path, on ? L"on" : L"off");
    return Run(path, line, 45, 1) == 0;
}

// The Direct3D 12 changes, as this user. D3d12Games.exe asks by itself where a game's folder needs an administrator.
Applied TurnD3d12(const GraphicsChange *changes, int count)
{
    static wchar_t line[32768];
    wchar_t path[MAX_PATH];
    if (!Helper(L"D3d12Games", path)) return Applied::Failed;
    swprintf_s(line, L"\"%ls\"", path);
    bool any = false;
    for (int i = 0; i < count; i++) {
        const GraphicsChange &c = changes[i];
        if (!kGraphics[c.option].user) continue;
        wchar_t one[2 * MAX_PATH + 32];
        if (*c.program && !ProgramName(c.program)) return Applied::Failed;
        swprintf_s(one, L" --set \"%ls\" %ls", *c.program ? c.program : L"*", c.value == Switch::Off ? L"off" : c.value == Switch::On && *c.program ? L"on" : L"default");
        if (*c.path) {
            wcscat_s(one, L" \"");
            wcscat_s(one, c.path);
            wcscat_s(one, L"\"");
        }
        if (wcslen(line) + wcslen(one) >= ARRAYSIZE(line)) return Applied::Failed;
        wcscat_s(line, one);
        any = true;
    }
    if (!any) return Applied::Yes;
    switch (Run(path, line, 90, 3)) {
    case 0: return Applied::Yes;
    case 3: case 4: return Applied::Later;    // 4: this program runs as administrator, the task does it
    case 5: return Applied::NoFiles;
    default: return Applied::Failed;
    }
}

// The first device under ACPI\RKCP7410: there is one GPU.
bool Device(wchar_t (&path)[MAX_PATH])
{
    HKEY key;
    wchar_t name[128];
    DWORD size = ARRAYSIZE(name);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kDevice, 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    const LSTATUS r = RegEnumKeyExW(key, 0, name, &size, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(key);
    if (r != ERROR_SUCCESS) return false;
    swprintf_s(path, L"%ls\\%ls", kDevice, name);
    return true;
}

// The driver's own Direct3D 12. Odd: this driver has none, or its value is not as expected; then nothing is written.
struct DriverD3d12 {
    wchar_t key[MAX_PATH], file[MAX_PATH], value[2048];
    size_t chars;
};

Umd ReadDriverD3d12(DriverD3d12 &d)
{
    wchar_t device[MAX_PATH], driver[128], vulkan[2048];
    DWORD size = sizeof driver;
    if (!Device(device) || RegGetValueW(HKEY_LOCAL_MACHINE, device, L"Driver", RRF_RT_REG_SZ, nullptr, driver, &size) != ERROR_SUCCESS) return Umd::Odd;
    swprintf_s(d.key, L"SYSTEM\\CurrentControlSet\\Control\\Class\\%ls", driver);
    size = sizeof vulkan;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, d.key, L"VulkanDriverName", RRF_RT_REG_MULTI_SZ, nullptr, vulkan, &size) != ERROR_SUCCESS ||
        !umd::Beside(vulkan, d.file, ARRAYSIZE(d.file))) return Umd::Odd;
    const DWORD attributes = GetFileAttributesW(d.file);
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) return Umd::Odd;
    size = sizeof d.value;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, d.key, L"UserModeDriverName", RRF_RT_REG_MULTI_SZ, nullptr, d.value, &size) != ERROR_SUCCESS) return Umd::Odd;
    d.chars = size / sizeof(wchar_t);
    return umd::State(d.value, d.chars);
}

bool TurnDriverD3d12(bool on)
{
    DriverD3d12 d;
    wchar_t value[2048 + MAX_PATH];
    HKEY key;
    const Umd now = ReadDriverD3d12(d);
    if (now == Umd::Odd) return false;
    if (now == (on ? Umd::On : Umd::Off)) return true;
    const size_t chars = umd::Change(d.value, d.chars, on ? d.file : umd::kOff, value, ARRAYSIZE(value));
    if (!chars || RegOpenKeyExW(HKEY_LOCAL_MACHINE, d.key, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return false;
    const LSTATUS r = RegSetValueExW(key, L"UserModeDriverName", 0, REG_MULTI_SZ, (const BYTE *)value, (DWORD)(chars * sizeof *value));
    RegCloseKey(key);
    return r == ERROR_SUCCESS;
}

bool Write(const wchar_t *program, int option, Switch value)
{
    if (kGraphics[option].restart) return TurnDriverD3d12(value != Switch::Off);
    if (kGraphics[option].everywhere) return TurnDxvk(value != Switch::Off);
    wchar_t path[MAX_PATH + 64];
    HKEY key;
    Path(program, path);
    if (value == Switch::On && !*program) value = Switch::Unset;    // for all programs the default needs no value
    if (value == Switch::Unset) {
        LSTATUS r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_SET_VALUE | kView, &key);
        if (r == ERROR_FILE_NOT_FOUND) return true;
        if (r != ERROR_SUCCESS) return false;
        r = RegDeleteValueW(key, kGraphics[option].name);
        RegCloseKey(key);
        return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
    }
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, path, 0, nullptr, 0, KEY_SET_VALUE | kView, nullptr, &key, nullptr) != ERROR_SUCCESS) return false;
    const wchar_t *text = value == Switch::Off ? L"0" : L"";
    const LSTATUS r = RegSetValueExW(key, kGraphics[option].name, 0, REG_SZ, (const BYTE *)text, (DWORD)(wcslen(text) + 1) * sizeof(wchar_t));
    RegCloseKey(key);
    return r == ERROR_SUCCESS;
}

DWORD Parameter(const wchar_t *name)
{
    DWORD value = 0, size = sizeof value;
    return RegGetValueW(HKEY_LOCAL_MACHINE, kParameters, name, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS ? value : 0;
}

bool ForgetFallBack()    // as wddm-probe.cmd default
{
    HKEY key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kParameters, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return false;
    bool done = true;
    for (const wchar_t *name : { L"WddmProbe", L"WddmProbeArmed", L"WddmProbeHardMisses", L"WddmProbeSoftMisses", L"WddmProbeFellBackBoot",
                                 L"WddmProbeFellBackBuild", L"WddmProbeFellBackReason", L"WddmProbeFellBack" }) {
        const LSTATUS r = RegDeleteValueW(key, name);
        done &= r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
    }
    RegCloseKey(key);
    return done;
}

bool DeviceParameters(wchar_t (&path)[MAX_PATH])
{
    return Device(path) && !wcscat_s(path, L"\\Device Parameters");
}

bool WriteRange(int screen, DWORD range)
{
    wchar_t path[MAX_PATH];
    HKEY key;
    if (!DeviceParameters(path) || RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return false;
    LSTATUS r = range ? RegSetValueExW(key, kRangeName[screen], 0, REG_DWORD, (const BYTE *)&range, sizeof range) : RegDeleteValueW(key, kRangeName[screen]);
    if (!range && r == ERROR_FILE_NOT_FOUND) r = ERROR_SUCCESS;
    RegCloseKey(key);
    return r == ERROR_SUCCESS;
}

Applied Elevated(HWND window, const wchar_t *arguments)
{
    wchar_t self[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, self, ARRAYSIZE(self));
    if (!n || n >= ARRAYSIZE(self)) return Applied::Failed;
    SHELLEXECUTEINFOW run = { sizeof run };
    run.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    run.hwnd = window;
    run.lpVerb = L"runas";
    run.lpFile = self;
    run.lpParameters = arguments;
    if (!ShellExecuteExW(&run)) return GetLastError() == ERROR_CANCELLED ? Applied::Refused : Applied::Failed;
    if (!run.hProcess) return Applied::Failed;
    DWORD code = 1;
    if (WaitForSingleObject(run.hProcess, 60000) != WAIT_OBJECT_0 || !GetExitCodeProcess(run.hProcess, &code)) code = 1;
    CloseHandle(run.hProcess);
    return code ? Applied::Failed : Applied::Yes;
}

class WindowsGraphics final : public Graphics {
public:
    int Programs(wchar_t (*names)[MAX_PATH], int most) override
    {
        int count = 0;
        const auto add = [&](HKEY root, const wchar_t *path) {
            HKEY key;
            if (RegOpenKeyExW(root, path, 0, KEY_READ | kView, &key) != ERROR_SUCCESS) return;
            wchar_t name[MAX_PATH];
            DWORD size;
            LSTATUS r;
            for (DWORD i = 0; count < most && (size = ARRAYSIZE(name), r = RegEnumKeyExW(key, i, name, &size, nullptr, nullptr, nullptr, nullptr)) != ERROR_NO_MORE_ITEMS; i++) {
                if (r != ERROR_SUCCESS) break;
                bool known = !ProgramName(name) || !_wcsicmp(name, L"RkControl.exe");
                for (int k = 0; k < count && !known; k++) known = !_wcsicmp(names[k], name);
                if (!known) wcscpy_s(names[count++], MAX_PATH, name);
            }
            RegCloseKey(key);
        };
        add(HKEY_LOCAL_MACHINE, kApps);    // those with settings are never left out
        add(HKEY_CURRENT_USER, kD3d12Apps);
        add(HKEY_CURRENT_USER, kSeen);
        // The Direct3D 12 games found, started or not: per game a stamp, "ok", then its programs, "+" for Direct3D 12.
        HKEY key;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kD3d12Games, 0, KEY_READ, &key) == ERROR_SUCCESS) {
            static wchar_t text[32768 + 2];
            wchar_t game[MAX_PATH];
            for (DWORD i = 0, length, size; length = ARRAYSIZE(game), size = sizeof text - 4, RegEnumValueW(key, i, game, &length, nullptr, nullptr, (BYTE *)text, &size) != ERROR_NO_MORE_ITEMS && i < 1024; i++) {
                if (size > sizeof text - 4) continue;    // too long for this list
                text[size / 2] = text[size / 2 + 1] = 0;
                for (const wchar_t *at = text; *at; at += wcslen(at) + 1) {
                    const wchar_t *slash = wcsrchr(at, L'\\'), *name = slash ? slash + 1 : at + 1;
                    bool known = *at != L'+' || count >= most || !ProgramName(name);
                    for (int k = 0; k < count && !known; k++) known = !_wcsicmp(names[k], name);
                    if (!known) wcscpy_s(names[count++], MAX_PATH, name);
                }
            }
            RegCloseKey(key);
        }
        qsort(names, count, sizeof *names, [](const void *a, const void *b) { return _wcsicmp((const wchar_t *)a, (const wchar_t *)b); });
        return count;
    }

    Switch Get(const wchar_t *program, int option) override
    {
        if (kGraphics[option].restart) {
            DriverD3d12 d;
            return !*program && ReadDriverD3d12(d) == Umd::Off ? Switch::Off : Switch::Unset;
        }
        if (kGraphics[option].everywhere) {
            DWORD on = 1, size = sizeof on;    // missing: on
            if (*program || RegGetValueW(HKEY_LOCAL_MACHINE, kDxvk, L"D3dDxvk", RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY, nullptr, &on, &size) != ERROR_SUCCESS) return Switch::Unset;
            return on ? Switch::Unset : Switch::Off;
        }
        wchar_t path[MAX_PATH + 64], value[16];
        if (kGraphics[option].user) {
            DWORD on = 0, size = sizeof on;
            if (*program) swprintf_s(path, L"%ls\\%ls", kD3d12Apps, program);
            else wcscpy_s(path, kD3d12);
            if (RegGetValueW(HKEY_CURRENT_USER, path, L"On", RRF_RT_REG_DWORD, nullptr, &on, &size) != ERROR_SUCCESS) return Switch::Unset;
            return !on ? Switch::Off : *program ? Switch::On : Switch::Unset;
        }
        HKEY key;
        Path(program, path);
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ | kView, &key) != ERROR_SUCCESS) return Switch::Unset;
        DWORD size = sizeof value, type = 0, number = 0;
        const LSTATUS r = RegGetValueW(key, nullptr, kGraphics[option].name, RRF_RT_REG_SZ | RRF_RT_REG_DWORD, &type, value, &size);
        RegCloseKey(key);
        if (r == ERROR_FILE_NOT_FOUND) return Switch::Unset;
        if (r != ERROR_SUCCESS) return Switch::Other;
        if (type == REG_DWORD) {
            memcpy(&number, value, sizeof number);
            swprintf_s(value, L"%lu", number);
        }
        return !wcscmp(value, L"0") ? Switch::Off : !*value ? *program ? Switch::On : Switch::Unset : !wcscmp(value, L"1") ? Switch::On : Switch::Other;
    }

    Applied Apply(HWND window, const GraphicsChange *changes, int count) override
    {
        static wchar_t text[16384];
        int others = 0;
        for (int i = 0; i < count; i++) others += !kGraphics[changes[i].option].user;
        // These first: when they are refused, nothing is saved.
        const Applied done = !others ? Applied::Yes : GraphicsCommandLine(changes, count, text, ARRAYSIZE(text)) ? Elevated(window, text) : Applied::Failed;
        return done == Applied::Yes ? TurnD3d12(changes, count) : done;
    }

    bool Driver() override
    {
        HKEY key;
        const bool here = RegOpenKeyExW(HKEY_LOCAL_MACHINE, kDevice, 0, KEY_READ, &key) == ERROR_SUCCESS;
        if (here) RegCloseKey(key);
        return here;
    }

    Wddm Version(unsigned *wddm) override
    {
        *wddm = 0;
        HKEY key;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kDevice, 0, KEY_READ, &key) != ERROR_SUCCESS) return Wddm::Normal;
        wchar_t name[128], path[256];
        DWORD size = ARRAYSIZE(name), value = 0, bytes = sizeof value;
        if (RegEnumKeyExW(key, 0, name, &size, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
            swprintf_s(path, L"%ls\\Device Parameters\\maliwddm", name);
            if (RegGetValueW(key, path, L"WddmVersion", RRF_RT_REG_DWORD, nullptr, &value, &bytes) == ERROR_SUCCESS) *wddm = value;
        }
        RegCloseKey(key);
        if (!*wddm || *wddm >= 0x2400) return Wddm::Normal;
        const DWORD probe = Parameter(L"WddmProbe");
        if (Parameter(L"WddmProbeFellBack") || (probe && probe < 0x2400)) return Wddm::Lower;
        return Parameter(L"WddmProbeFloor") ? Wddm::Restart : Wddm::Normal;    // Normal: an older driver, 2.0 is its default
    }

    Applied RetryWddm(HWND window) override { return Elevated(window, kRetry); }

    unsigned Range(Screen screen) override
    {
        wchar_t path[MAX_PATH];
        DWORD value = 0, size = sizeof value;
        if (!DeviceParameters(path) || RegGetValueW(HKEY_LOCAL_MACHINE, path, kRangeName[(int)screen], RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS) return 0;
        return value < kRanges ? value : 0;    // as the driver
    }

    Applied SetRange(HWND window, Screen screen, unsigned range) override
    {
        wchar_t text[64];
        swprintf_s(text, L"%ls %d %u", kRange, (int)screen, range);
        return Elevated(window, text);
    }

    bool Has(int option) override
    {
        wchar_t path[MAX_PATH];
        DriverD3d12 d;
        if (kGraphics[option].restart) return ReadDriverD3d12(d) != Umd::Odd;
        return kGraphics[option].user ? Helper(L"D3d12Games", path) : !kGraphics[option].everywhere || Helper(L"DxvkSwap", path);
    }
};

class SimulatedGraphics final : public Graphics {
public:
    explicit SimulatedGraphics(bool fellBack) : wddm_(fellBack ? Wddm::Lower : Wddm::Normal) {}
    int Programs(wchar_t (*names)[MAX_PATH], int most) override
    {
        int n = 0;
        for (const wchar_t *name : { L"dolphin.exe", L"game.exe", L"vlc.exe" })
            if (n < most) wcscpy_s(names[n++], MAX_PATH, name);
        return n;
    }
    Switch Get(const wchar_t *program, int option) override
    {
        for (int i = count_; i--;)
            if (!_wcsicmp(set_[i].program, program) && set_[i].option == option) return set_[i].value;
        return Switch::Unset;
    }
    Applied Apply(HWND, const GraphicsChange *changes, int count) override
    {
        for (int i = 0; i < count && count_ < (int)ARRAYSIZE(set_); i++) set_[count_++] = changes[i];
        return Applied::Yes;
    }
    bool Driver() override { return true; }
    bool Has(int) override { return true; }
    Wddm Version(unsigned *wddm) override { *wddm = wddm_ == Wddm::Normal ? 0x2400 : 0x2000; return wddm_; }
    Applied RetryWddm(HWND) override { wddm_ = Wddm::Restart; return Applied::Yes; }
    unsigned Range(Screen screen) override { return range_[(int)screen]; }
    Applied SetRange(HWND, Screen screen, unsigned range) override { range_[(int)screen] = range; return Applied::Yes; }

private:
    GraphicsChange set_[64] = {};
    int count_ = 0;
    Wddm wddm_;
    unsigned range_[(int)Screen::Count] = {};
};
}

bool ProgramName(const wchar_t *name)
{
    const size_t n = wcslen(name);
    if (n < 5 || n >= MAX_PATH || _wcsicmp(name + n - 4, L".exe")) return false;
    for (const wchar_t *c = name; *c; c++)
        if (*c < 32 || wcschr(L"\\/:*?\"<>|", *c)) return false;
    return true;
}

// --graphics-set, then "program|option=value": the program empty for all, the
// value - (none), + (on) or 0 (off)
bool GraphicsCommandLine(const GraphicsChange *changes, int count, wchar_t *text, size_t size)
{
    wcscpy_s(text, size, kSet);
    for (int i = 0; i < count; i++) {
        const GraphicsChange &c = changes[i];
        wchar_t one[MAX_PATH + 96];
        if (kGraphics[c.option].user) continue;    // not the administrator's
        if (*c.program && (!ProgramName(c.program) || kGraphics[c.option].everywhere)) return false;
        swprintf_s(one, L" \"%ls|%ls=%ls\"", c.program, kGraphics[c.option].name, c.value == Switch::Off ? L"0" : c.value == Switch::On ? L"+" : L"-");
        if (wcslen(text) + wcslen(one) >= size) return false;
        wcscat_s(text, size, one);
    }
    return true;
}

int GraphicsCommand(const wchar_t *commandLine)
{
    int count = 0, code = 0;
    wchar_t **arg = CommandLineToArgvW(commandLine, &count);
    if (!arg) return -1;
    if (count == 2 && !wcscmp(arg[1], kRetry)) {
        code = ForgetFallBack() ? 0 : 1;
    } else if (count == 2 && !wcscmp(arg[1], kState)) {
        DriverD3d12 d;
        const Umd state = ReadDriverD3d12(d);
        code = state == Umd::On ? 10 : state == Umd::Off ? 11 : 12;
    } else if (count == 4 && !wcscmp(arg[1], kRange)) {
        const wchar_t s = arg[2][0], r = arg[3][0];
        const bool good = s >= L'0' && s < L'0' + (int)Screen::Count && !arg[2][1] && r >= L'0' && r < L'0' + (int)kRanges && !arg[3][1];
        code = !good ? 2 : WriteRange(s - L'0', r - L'0') ? 0 : 1;
    } else if (count > 1 && !wcscmp(arg[1], kSet)) {
        // All are read before the first is written.
        for (int pass = 0; pass < 2 && !code; pass++)
            for (int i = 2; i < count && !code; i++) {
                wchar_t name[MAX_PATH];
                const wchar_t *bar = wcschr(arg[i], L'|'), *equal = bar ? wcschr(bar, L'=') : nullptr;
                int option = -1;
                if (equal && bar - arg[i] < MAX_PATH) {
                    wcsncpy_s(name, arg[i], bar - arg[i]);
                    for (int k = 0; k < kGraphicsCount; k++)
                        if (wcslen(kGraphics[k].name) == (size_t)(equal - bar - 1) && !wcsncmp(kGraphics[k].name, bar + 1, equal - bar - 1)) option = k;
                }
                if (option < 0 || kGraphics[option].user || (*name && (!ProgramName(name) || kGraphics[option].everywhere)) || !equal[1] || equal[2] || !wcschr(L"-+0", equal[1])) code = 2;
                else if (pass && !Write(name, option, equal[1] == L'0' ? Switch::Off : equal[1] == L'+' ? Switch::On : Switch::Unset)) code = 1;
            }
    } else
        code = -1;
    LocalFree(arg);
    return code;
}

Graphics *CreateWindowsGraphics() { return new WindowsGraphics; }
Graphics *CreateSimulatedGraphics(bool fellBack) { return new SimulatedGraphics(fellBack); }
