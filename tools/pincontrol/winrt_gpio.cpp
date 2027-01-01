// SPDX-License-Identifier: BSD-2-Clause-Patent
// The pins through Windows.Devices.Gpio (Windows' rhproxy.sys and the
// firmware's \_SB.RHPX). combase.dll is loaded by hand, so that a Windows
// without the API gives the program's own message.
#include <windows.h>
#include <roapi.h>
#include <windows.devices.gpio.h>
#include "pins.h"

namespace gpio = ABI::Windows::Devices::Gpio;

namespace {
template <class T> void Drop(T *&p) { if (p) p->Release(); p = nullptr; }

struct WindowsPins final : Backend {
    gpio::IGpioController *controller = nullptr;
    gpio::IGpioPin *pins[kMostAppPins] = {};

    int Count() override
    {
        INT32 count = 0;
        return SUCCEEDED(controller->get_PinCount(&count)) ? count : 0;
    }
    int Open(int app) override
    {
        gpio::GpioOpenStatus status = gpio::GpioOpenStatus_UnknownError;
        boolean ok = FALSE;
        gpio::IGpioPin *pin = nullptr;
        // Exclusive: two programs on one wire would surprise both.
        const HRESULT hr = controller->TryOpenPin(app, gpio::GpioSharingMode_Exclusive, &pin, &status, &ok);
        if (FAILED(hr) || !ok || !pin) {
            Drop(pin);
            return SUCCEEDED(hr) && status == gpio::GpioOpenStatus_SharingViolation ? OpenBusy : OpenFailed;
        }
        pins[app] = pin;
        if (FAILED(pin->SetDriveMode(gpio::GpioPinDriveMode_Input))) {
            Close(app);
            return OpenFailed;
        }
        return OpenOk;
    }
    bool SetOutput(int app, bool on) override
    {
        return pins[app] && SUCCEEDED(pins[app]->SetDriveMode(on ? gpio::GpioPinDriveMode_Output : gpio::GpioPinDriveMode_Input));
    }
    bool Write(int app, bool high) override
    {
        return pins[app] && SUCCEEDED(pins[app]->Write(high ? gpio::GpioPinValue_High : gpio::GpioPinValue_Low));
    }
    bool Read(int app, bool *high) override
    {
        gpio::GpioPinValue value = gpio::GpioPinValue_Low;
        if (!pins[app] || FAILED(pins[app]->Read(&value))) return false;
        *high = value == gpio::GpioPinValue_High;
        return true;
    }
    void Close(int app) override
    {
        if (!pins[app]) return;
        ABI::Windows::Foundation::IClosable *closable = nullptr;
        if (SUCCEEDED(pins[app]->QueryInterface(IID_PPV_ARGS(&closable)))) {
            closable->Close();
            Drop(closable);
        }
        Drop(pins[app]);
    }
};
}

Backend *CreateWindowsBackend()
{
    static WindowsPins backend;
    HMODULE combase = LoadLibraryExW(L"combase.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!combase) return nullptr;
    const auto initialize = (decltype(&RoInitialize))(void *)GetProcAddress(combase, "RoInitialize");
    const auto factory = (decltype(&RoGetActivationFactory))(void *)GetProcAddress(combase, "RoGetActivationFactory");
    const auto create = (decltype(&WindowsCreateString))(void *)GetProcAddress(combase, "WindowsCreateString");
    const auto destroy = (decltype(&WindowsDeleteString))(void *)GetProcAddress(combase, "WindowsDeleteString");
    if (!initialize || !factory || !create || !destroy || FAILED(initialize(RO_INIT_MULTITHREADED))) return nullptr;

    static const wchar_t name[] = L"Windows.Devices.Gpio.GpioController";
    HSTRING string = nullptr;
    if (FAILED(create(name, ARRAYSIZE(name) - 1, &string))) return nullptr;
    gpio::IGpioControllerStatics *statics = nullptr;
    const HRESULT hr = factory(string, IID_PPV_ARGS(&statics));
    destroy(string);
    if (FAILED(hr)) return nullptr;
    const HRESULT got = statics->GetDefault(&backend.controller);
    Drop(statics);
    return SUCCEEDED(got) && backend.controller ? &backend : nullptr;
}
