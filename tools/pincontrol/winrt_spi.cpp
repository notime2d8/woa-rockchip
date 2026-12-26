// SPDX-License-Identifier: BSD-2-Clause-Patent
// The header's SPI bus through Windows.Devices.Spi (rhproxy.sys, and the bus
// name of the firmware's \_SB.RHPX).
#include <windows.h>
#include <cfgmgr32.h>
#include <roapi.h>
#include <windows.devices.enumeration.h>
#include <windows.devices.spi.h>
#include "pins.h"

namespace spi = ABI::Windows::Devices::Spi;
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

bool DevicePresent()    // the firmware's SPI bus for the header
{
    wchar_t list[512] = L"";
    return CM_Get_Device_ID_ListW(L"ACPI\\RKCP3007", list, ARRAYSIZE(list), CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT) == CR_SUCCESS && list[0];
}

struct WindowsSpi final : SpiIo {
    spi::ISpiDeviceStatics *statics = nullptr;
    spi::ISpiConnectionSettingsFactory *settings = nullptr;
    spi::ISpiDevice *device = nullptr;
    HSTRING id = nullptr;
    SpiState state = SpiState::None;

    SpiState State() override { return state; }

    bool Info(SpiInfo *info) override
    {
        spi::ISpiBusInfo *bus = nullptr;
        INT32 selects = 0, slowest = 0, fastest = 0;
        const bool ok = id && SUCCEEDED(statics->GetBusInfo(id, &bus)) && SUCCEEDED(bus->get_ChipSelectLineCount(&selects)) &&
                        SUCCEEDED(bus->get_MinClockFrequency(&slowest)) && SUCCEEDED(bus->get_MaxClockFrequency(&fastest));
        Drop(bus);
        *info = { selects, slowest, fastest };
        return ok;
    }

    bool Open(int mode, int hz) override
    {
        Close();
        if (!id) return false;
        spi::ISpiConnectionSettings *setting = nullptr;
        // The one select line there is: Windows counts it from 0.
        if (FAILED(settings->Create(0, &setting))) return false;
        __FIAsyncOperation_1_Windows__CDevices__CSpi__CSpiDevice *operation = nullptr;
        const bool ok = SUCCEEDED(setting->put_Mode((spi::SpiMode)mode)) && SUCCEEDED(setting->put_ClockFrequency(hz)) &&
                        SUCCEEDED(setting->put_DataBitLength(8)) && SUCCEEDED(setting->put_SharingMode(spi::SpiSharingMode_Exclusive)) &&
                        SUCCEEDED(statics->FromIdAsync(id, setting, &operation)) && Await(operation, &device);
        Drop(operation);
        Drop(setting);
        return ok;
    }
    bool Both(const unsigned char *out, int outSize, unsigned char *in, int inSize) override
    {
        return device && SUCCEEDED(device->TransferFullDuplex((UINT32)outSize, (BYTE *)out, (UINT32)inSize, in));
    }
    bool Then(const unsigned char *out, int outSize, unsigned char *in, int inSize) override
    {
        return device && SUCCEEDED(device->TransferSequential((UINT32)outSize, (BYTE *)out, (UINT32)inSize, in));
    }
    bool Write(const unsigned char *out, int size) override { return device && SUCCEEDED(device->Write((UINT32)size, (BYTE *)out)); }
    void Close() override
    {
        if (!device) return;
        ABI::Windows::Foundation::IClosable *closable = nullptr;
        if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&closable)))) closable->Close();
        Drop(closable);
        Drop(device);
    }

    void Find()
    {
        devices::IDeviceInformationStatics *finder = nullptr;
        HSTRING name = nullptr, selector = nullptr;
        __FIAsyncOperation_1_Windows__CDevices__CEnumeration__CDeviceInformationCollection *operation = nullptr;
        __FIVectorView_1_Windows__CDevices__CEnumeration__CDeviceInformation *list = nullptr;
        devices::IDeviceInformation *found = nullptr;
        UINT32 count = 0;
        if (Factory(L"Windows.Devices.Spi.SpiDevice", &statics) && Factory(L"Windows.Devices.Spi.SpiConnectionSettings", &settings) &&
            Factory(L"Windows.Devices.Enumeration.DeviceInformation", &finder) && SUCCEEDED(g_create(g_board->spi, (UINT32)wcslen(g_board->spi), &name)) &&
            SUCCEEDED(statics->GetDeviceSelectorFromFriendlyName(name, &selector)) &&
            SUCCEEDED(finder->FindAllAsyncAqsFilter(selector, &operation)) && Await(operation, &list) &&
            SUCCEEDED(list->get_Size(&count)) && count == 1 && SUCCEEDED(list->GetAt(0, &found)) && SUCCEEDED(found->get_Id(&id)) && id)
            state = SpiState::Ready;
        Drop(found);
        Drop(list);
        Drop(operation);
        Drop(finder);
        g_delete(selector);
        g_delete(name);
    }
};
}

SpiIo *CreateWindowsSpi()
{
    static WindowsSpi io;
    if (!DevicePresent()) return &io;
    io.state = SpiState::NoDriver;
    HMODULE combase = LoadLibraryExW(L"combase.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!combase) return &io;
    g_initialize = (decltype(g_initialize))(void *)GetProcAddress(combase, "RoInitialize");
    g_factory = (decltype(g_factory))(void *)GetProcAddress(combase, "RoGetActivationFactory");
    g_create = (decltype(g_create))(void *)GetProcAddress(combase, "WindowsCreateString");
    g_delete = (decltype(g_delete))(void *)GetProcAddress(combase, "WindowsDeleteString");
    if (g_initialize && g_factory && g_create && g_delete && SUCCEEDED(g_initialize(RO_INIT_MULTITHREADED))) io.Find();
    return &io;
}
