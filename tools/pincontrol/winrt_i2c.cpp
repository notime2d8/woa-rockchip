// SPDX-License-Identifier: BSD-2-Clause-Patent
// The header's I2C buses through Windows.Devices.I2c (rhproxy.sys, and the
// bus names of the firmware's \_SB.RHPX).
#include <windows.h>
#include <roapi.h>
#include <windows.devices.enumeration.h>
#include <windows.devices.i2c.h>
#include "i2c.h"

namespace i2c = ABI::Windows::Devices::I2c;
namespace devices = ABI::Windows::Devices::Enumeration;

namespace {
template <class T> void Drop(T *&p) { if (p) p->Release(); p = nullptr; }

decltype(&RoInitialize) g_initialize;
decltype(&RoGetActivationFactory) g_factory;
decltype(&WindowsCreateString) g_create;
decltype(&WindowsDeleteString) g_delete;

template <class T> bool Factory(const wchar_t *name, T **result)
{
    HSTRING string = nullptr;
    if (FAILED(g_create(name, (UINT32)wcslen(name), &string))) return false;
    const HRESULT hr = g_factory(string, IID_PPV_ARGS(result));
    g_delete(string);
    return SUCCEEDED(hr);
}

// Waits for an operation, at most five seconds.
template <class Operation, class Result> bool Await(Operation *operation, Result **result)
{
    IAsyncInfo *info = nullptr;
    if (FAILED(operation->QueryInterface(IID_PPV_ARGS(&info)))) return false;
    AsyncStatus status = AsyncStatus::Started;
    const ULONGLONG start = GetTickCount64();
    while (SUCCEEDED(info->get_Status(&status)) && status == AsyncStatus::Started && GetTickCount64() - start < 5000) Sleep(1);
    if (status == AsyncStatus::Started) info->Cancel();
    Drop(info);
    return status == AsyncStatus::Completed && SUCCEEDED(operation->GetResults(result)) && *result;
}

struct WindowsI2c final : I2cBackend {
    i2c::II2cDeviceStatics *statics = nullptr;
    i2c::II2cConnectionSettingsFactory *settings = nullptr;
    HSTRING ids[kBusCount] = {};

    bool Offered(int bus) override { return ids[bus] != nullptr; }

    Probe Ask(int bus, int address) override
    {
        thread_local const HRESULT ready = g_initialize(RO_INIT_MULTITHREADED);
        if (FAILED(ready) && ready != RPC_E_CHANGED_MODE) return Probe::Refused;
        i2c::II2cConnectionSettings *setting = nullptr;
        if (FAILED(settings->Create(address, &setting))) return Probe::Refused;
        setting->put_BusSpeed(i2c::I2cBusSpeed_StandardMode);
        setting->put_SharingMode(i2c::I2cSharingMode_Exclusive);
        __FIAsyncOperation_1_Windows__CDevices__CI2c__CI2cDevice *operation = nullptr;
        i2c::II2cDevice *device = nullptr;
        const bool open = SUCCEEDED(statics->FromIdAsync(ids[bus], setting, &operation)) && Await(operation, &device);
        Drop(operation);
        Drop(setting);
        if (!open) return Probe::Refused;

        BYTE byte = 0;
        i2c::I2cTransferResult result = { i2c::I2cTransferStatus_UnknownError, 0 };
        const ULONGLONG start = GetTickCount64();
        const HRESULT hr = device->ReadPartial(1, &byte, &result);
        const ULONGLONG took = GetTickCount64() - start;
        ABI::Windows::Foundation::IClosable *closable = nullptr;
        if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&closable)))) closable->Close();
        Drop(closable);
        Drop(device);
        if (SUCCEEDED(hr) && result.Status == i2c::I2cTransferStatus_FullTransfer) return Probe::Answered;
        // No answer takes a fraction of a millisecond. The driver gives up
        // on a bus that does not move after 100 ms.
        if (took >= 60 || (SUCCEEDED(hr) && result.Status == i2c::I2cTransferStatus_ClockStretchTimeout)) return Probe::Stuck;
        return Probe::Silent;
    }

    void Find(devices::IDeviceInformationStatics *finder, int bus)
    {
        HSTRING name = nullptr, selector = nullptr;
        __FIAsyncOperation_1_Windows__CDevices__CEnumeration__CDeviceInformationCollection *operation = nullptr;
        __FIVectorView_1_Windows__CDevices__CEnumeration__CDeviceInformation *list = nullptr;
        devices::IDeviceInformation *device = nullptr;
        UINT32 count = 0;
        if (SUCCEEDED(g_create(g_board->buses[bus].name, (UINT32)wcslen(g_board->buses[bus].name), &name)) &&
            SUCCEEDED(statics->GetDeviceSelectorFromFriendlyName(name, &selector)) &&
            SUCCEEDED(finder->FindAllAsyncAqsFilter(selector, &operation)) && Await(operation, &list) &&
            SUCCEEDED(list->get_Size(&count)) && count == 1 && SUCCEEDED(list->GetAt(0, &device)))
            device->get_Id(&ids[bus]);
        Drop(device);
        Drop(list);
        Drop(operation);
        g_delete(selector);
        g_delete(name);
    }
};
}

I2cBackend *CreateWindowsI2c()
{
    static WindowsI2c backend;
    HMODULE combase = LoadLibraryExW(L"combase.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!combase) return nullptr;
    g_initialize = (decltype(g_initialize))(void *)GetProcAddress(combase, "RoInitialize");
    g_factory = (decltype(g_factory))(void *)GetProcAddress(combase, "RoGetActivationFactory");
    g_create = (decltype(g_create))(void *)GetProcAddress(combase, "WindowsCreateString");
    g_delete = (decltype(g_delete))(void *)GetProcAddress(combase, "WindowsDeleteString");
    if (!g_initialize || !g_factory || !g_create || !g_delete || FAILED(g_initialize(RO_INIT_MULTITHREADED))) return nullptr;
    devices::IDeviceInformationStatics *finder = nullptr;
    const bool ok = Factory(L"Windows.Devices.I2c.I2cDevice", &backend.statics) &&
                    Factory(L"Windows.Devices.I2c.I2cConnectionSettings", &backend.settings) &&
                    Factory(L"Windows.Devices.Enumeration.DeviceInformation", &finder);
    if (ok)
        for (int bus = 0; bus < kBusCount; bus++) backend.Find(finder, bus);
    Drop(finder);
    return ok ? &backend : nullptr;
}
