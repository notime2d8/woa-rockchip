// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, Notime2d8
// UserModeDriverName of the graphics driver: four strings, for Direct3D 9, 10,
// 11 and 12. The fourth is malid3d12.dll in the driver's folder, or maliumd.dll
// for a driver without Direct3D 12. No Windows calls: hosttest/umd_test.cpp.
#pragma once
#include <stddef.h>

enum class Umd { Odd, Off, On };    // Odd: not a value this program may change

namespace umd {
constexpr wchar_t kOff[] = L"maliumd.dll", kOn[] = L"malid3d12.dll", kVulkan[] = L"malivk.json";

inline size_t Length(const wchar_t *s) { size_t n = 0; while (s[n]) n++; return n; }

inline bool Same(const wchar_t *a, const wchar_t *b)
{
    const auto low = [](wchar_t c) { return c >= L'A' && c <= L'Z' ? (wchar_t)(c + 32) : c; };
    while (*a && low(*a) == low(*b)) a++, b++;
    return low(*a) == low(*b);
}

inline const wchar_t *File(const wchar_t *path)
{
    const wchar_t *file = path;
    for (; *path; path++) if (*path == L'\\') file = path + 1;
    return file;
}

// Where the fourth string starts; 0: not exactly four strings. chars: all of the value, with its zeros.
inline size_t Fourth(const wchar_t *value, size_t chars)
{
    size_t at = 0, fourth = 0;
    int count = 0;
    while (at < chars && value[at]) {
        if (++count == 4) fourth = at;
        while (at < chars && value[at]) at++;
        if (at++ >= chars) return 0;    // not ended
    }
    for (size_t i = at; i < chars; i++) if (value[i]) return 0;    // something behind the end
    return count == 4 && at < chars ? fourth : 0;
}

inline Umd State(const wchar_t *value, size_t chars)
{
    const size_t at = Fourth(value, chars);
    if (!at) return Umd::Odd;
    if (Same(value + at, kOff)) return Umd::Off;
    const wchar_t *file = File(value + at);
    return file != value + at && Same(file, kOn) ? Umd::On : Umd::Odd;
}

// malid3d12.dll beside malivk.json, the first string of VulkanDriverName.
inline bool Beside(const wchar_t *vulkan, wchar_t *path, size_t size)
{
    const wchar_t *file = File(vulkan);
    const size_t folder = file - vulkan;
    if (folder < 4 || vulkan[1] != L':' || vulkan[2] != L'\\' || !Same(file, kVulkan) || folder + Length(kOn) >= size) return false;
    for (size_t i = 0; i < folder; i++) path[i] = vulkan[i];
    for (size_t i = 0; i <= Length(kOn); i++) path[folder + i] = kOn[i];
    return true;
}

// The value with another fourth string, in chars; 0: refused.
inline size_t Change(const wchar_t *value, size_t chars, const wchar_t *fourth, wchar_t *out, size_t size)
{
    const size_t n = Length(fourth);
    if (State(value, chars) == Umd::Odd || !n) return 0;
    const size_t at = Fourth(value, chars);
    if (at + n + 2 > size) return 0;
    for (size_t i = 0; i < at; i++) out[i] = value[i];
    for (size_t i = 0; i < n; i++) out[at + i] = fourth[i];
    out[at + n] = out[at + n + 1] = 0;
    return at + n + 2;
}
}
