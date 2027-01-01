// SPDX-License-Identifier: BSD-2-Clause-Patent
// The header's PWM channels through Windows' own PWM interface (pwm.h; the
// driver is rk3xpwm). Windows.Devices.Pwm uses the same one.
#include <windows.h>
#include <initguid.h>
#include <devpkey.h>
#include <cfgmgr32.h>
#include <initializer_list>
#include <stdint.h>
#include <pwm.h>
#include "headerpwm.h"

namespace {
struct WindowsPwm final : PwmIo {
    PwmState state = PwmState::None;
    wchar_t path[kMostPwm][200] = {};
    HANDLE controller[kMostPwm], pin[kMostPwm];

    WindowsPwm() { for (int i = 0; i < g_board->pwmCount; i++) controller[i] = pin[i] = INVALID_HANDLE_VALUE; }
    PwmState State() override { return state; }

    static bool Call(HANDLE file, DWORD code, const void *in, DWORD inSize, void *out = nullptr, DWORD outSize = 0)
    {
        DWORD done = 0;
        return DeviceIoControl(file, code, (void *)in, inSize, out, outSize, &done, nullptr) && done == outSize;
    }

    PwmResult Open(int index) override
    {
        Close(index);
        if (!path[index][0]) return PwmResult::Failed;
        wchar_t name[210];
        wcscpy_s(name, path[index]);
        controller[index] = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (controller[index] != INVALID_HANDLE_VALUE) {
            wcscat_s(name, L"\\0");
            pin[index] = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        }
        if (pin[index] != INVALID_HANDLE_VALUE) return PwmResult::Ok;
        const PwmResult result = GetLastError() == ERROR_SHARING_VIOLATION ? PwmResult::Busy : PwmResult::Failed;
        Close(index);
        return result;
    }
    bool Period(int index, double hz, double *actual) override
    {
        PWM_CONTROLLER_SET_DESIRED_PERIOD_INPUT in = { (PWM_PERIOD)(1e12 / hz + 0.5) };
        PWM_CONTROLLER_SET_DESIRED_PERIOD_OUTPUT out = {};
        if (!Call(controller[index], IOCTL_PWM_CONTROLLER_SET_DESIRED_PERIOD, &in, sizeof in, &out, sizeof out) || !out.ActualPeriod) return false;
        *actual = 1e12 / (double)out.ActualPeriod;
        return true;
    }
    bool Duty(int index, double share) override
    {
        PWM_PIN_SET_ACTIVE_DUTY_CYCLE_PERCENTAGE_INPUT in = { share >= 1 ? UINT64_MAX : (PWM_PERCENTAGE)(share * 18446744073709551616.0) };
        return Call(pin[index], IOCTL_PWM_PIN_SET_ACTIVE_DUTY_CYCLE_PERCENTAGE, &in, sizeof in);
    }
    bool Invert(int index, bool low) override
    {
        PWM_PIN_SET_POLARITY_INPUT in = { low ? PWM_ACTIVE_LOW : PWM_ACTIVE_HIGH };
        return Call(pin[index], IOCTL_PWM_PIN_SET_POLARITY, &in, sizeof in);
    }
    bool Run(int index, bool on) override { return Call(pin[index], on ? IOCTL_PWM_PIN_START : IOCTL_PWM_PIN_STOP, nullptr, 0); }
    void Close(int index) override
    {
        for (HANDLE *file : { &pin[index], &controller[index] }) {    // the pin first: it stops at once
            if (*file != INVALID_HANDLE_VALUE) CloseHandle(*file);
            *file = INVALID_HANDLE_VALUE;
        }
    }

    void Find()
    {
        wchar_t list[512] = L"";
        if (CM_Get_Device_ID_ListW(L"ACPI\\RKCP3008", list, ARRAYSIZE(list), CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT) != CR_SUCCESS || !list[0]) return;
        state = PwmState::NoDriver;
        static wchar_t names[4096];
        GUID type = GUID_DEVINTERFACE_PWM_CONTROLLER;
        if (CM_Get_Device_Interface_ListW(&type, nullptr, names, ARRAYSIZE(names), CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS) return;
        int found = 0;
        for (const wchar_t *link = names; *link; link += wcslen(link) + 1) {
            wchar_t name[32] = L"";
            DEVPROPTYPE kind = 0;
            ULONG size = sizeof name;
            if (CM_Get_Device_Interface_PropertyW(link, &DEVPKEY_DeviceInterface_SchematicName, &kind, (BYTE *)name, &size, 0) != CR_SUCCESS || kind != DEVPROP_TYPE_STRING) continue;
            for (int i = 0; i < g_board->pwmCount; i++)
                if (!wcscmp(name, g_board->pwm[i].name) && !path[i][0] && wcslen(link) < ARRAYSIZE(path[i])) {
                    wcscpy_s(path[i], link);
                    found++;
                }
        }
        if (found == g_board->pwmCount) state = PwmState::Ready;
    }
};
}

PwmIo *CreateWindowsPwm()
{
    static WindowsPwm io;
    if (io.state == PwmState::None) io.Find();
    return &io;
}
