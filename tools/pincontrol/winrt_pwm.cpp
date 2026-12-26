// SPDX-License-Identifier: BSD-2-Clause-Patent
// For pwmcheck: the same channels as other programs reach them, through
// Windows.Devices.Pwm by name.
#include <windows.h>
#include <roapi.h>
#include <windows.devices.enumeration.h>
#include <windows.devices.pwm.h>
#include <stdio.h>
#include "winrt_pwm.h"

namespace pwm = ABI::Windows::Devices::Pwm;
namespace devices = ABI::Windows::Devices::Enumeration;

namespace {
template <class T> void Drop(T *&p) { if (p) p->Release(); p = nullptr; }
decltype(&RoInitialize) g_initialize;
decltype(&RoGetActivationFactory) g_factory;
decltype(&WindowsCreateString) g_create;
decltype(&WindowsDeleteString) g_delete;

template <class T> HRESULT Factory(const wchar_t *name, T **result)
{
    HSTRING string = nullptr;
    HRESULT hr = g_create(name, (UINT32)wcslen(name), &string);
    if (SUCCEEDED(hr)) hr = g_factory(string, IID_PPV_ARGS(result));
    g_delete(string);
    return hr;
}
template <class Operation, class Result> HRESULT Await(Operation *operation, Result **result)
{
    IAsyncInfo *info = nullptr;
    HRESULT hr = operation->QueryInterface(IID_PPV_ARGS(&info));
    if (FAILED(hr)) return hr;
    AsyncStatus status = AsyncStatus::Started;
    const ULONGLONG start = GetTickCount64();
    while (SUCCEEDED(info->get_Status(&status)) && status == AsyncStatus::Started && GetTickCount64() - start < 5000) Sleep(1);
    if (status == AsyncStatus::Error) info->get_ErrorCode(&hr);
    else if (status != AsyncStatus::Completed) hr = E_ABORT;
    Drop(info);
    if (SUCCEEDED(hr)) hr = operation->GetResults(result);
    return SUCCEEDED(hr) && !*result ? E_POINTER : hr;
}
void Shut(IUnknown *object)
{
    ABI::Windows::Foundation::IClosable *closable = nullptr;
    if (object && SUCCEEDED(object->QueryInterface(IID_PPV_ARGS(&closable)))) closable->Close();
    Drop(closable);
}
}

bool WinrtPwm(const wchar_t *name, double hz, double share, void (*during)(void *), void *context, char *words, int size)
{
    const char *step = "loading Windows.Devices.Pwm";
    HRESULT hr = E_FAIL;
    HMODULE combase = LoadLibraryExW(L"combase.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (combase) {
        g_initialize = (decltype(g_initialize))(void *)GetProcAddress(combase, "RoInitialize");
        g_factory = (decltype(g_factory))(void *)GetProcAddress(combase, "RoGetActivationFactory");
        g_create = (decltype(g_create))(void *)GetProcAddress(combase, "WindowsCreateString");
        g_delete = (decltype(g_delete))(void *)GetProcAddress(combase, "WindowsDeleteString");
    }
    pwm::IPwmControllerStatics3 *statics = nullptr;
    pwm::IPwmController *controller = nullptr;
    pwm::IPwmPin *pin = nullptr;
    devices::IDeviceInformationStatics *finder = nullptr;
    devices::IDeviceInformation *found = nullptr;
    __FIAsyncOperation_1_Windows__CDevices__CEnumeration__CDeviceInformationCollection *search = nullptr;
    __FIVectorView_1_Windows__CDevices__CEnumeration__CDeviceInformation *list = nullptr;
    __FIAsyncOperation_1_Windows__CDevices__CPwm__CPwmController *opening = nullptr;
    HSTRING text = nullptr, selector = nullptr, id = nullptr;
    UINT32 count = 0;
    INT32 pins = 0;
    double slowest = 0, fastest = 0, actual = 0;
    boolean started = FALSE;
    if (g_initialize && g_factory && g_create && g_delete) {
        g_initialize(RO_INIT_MULTITHREADED);
        const auto Do = [&](const char *what, HRESULT result) { step = what; hr = result; return SUCCEEDED(result); };
        if (Do("the class", Factory(L"Windows.Devices.Pwm.PwmController", &statics)) &&
            Do("the device finder", Factory(L"Windows.Devices.Enumeration.DeviceInformation", &finder)) &&
            Do("the name", g_create(name, (UINT32)wcslen(name), &text)) &&
            Do("the selector", statics->GetDeviceSelectorFromFriendlyName(text, &selector)) &&
            Do("the search", finder->FindAllAsyncAqsFilter(selector, &search)) && Do("the search", Await(search, &list)) &&
            Do("the count", list->get_Size(&count)) && Do("one device by that name", count == 1 ? S_OK : E_NOT_SET) &&
            Do("the device", list->GetAt(0, &found)) && Do("its id", found->get_Id(&id)) &&
            Do("opening the controller", statics->FromIdAsync(id, &opening)) && Do("opening the controller", Await(opening, &controller)) &&
            Do("its pins", controller->get_PinCount(&pins)) && Do("its slowest", controller->get_MinFrequency(&slowest)) &&
            Do("its fastest", controller->get_MaxFrequency(&fastest)) && Do("setting the frequency", controller->SetDesiredFrequency(hz, &actual)) &&
            Do("opening the pin", controller->OpenPin(0, &pin)) && Do("setting the duty cycle", pin->SetActiveDutyCyclePercentage(share)) &&
            Do("starting", pin->Start()) && Do("asking", pin->get_IsStarted(&started))) {
            during(context);
            Do("stopping", pin->Stop());
        }
    }
    Shut(pin);
    Shut(controller);
    Drop(pin); Drop(controller); Drop(opening); Drop(found); Drop(list); Drop(search); Drop(finder); Drop(statics);
    if (g_delete) { g_delete(text); g_delete(selector); g_delete(id); }
    if (FAILED(hr)) sprintf_s(words, (size_t)size, "%s failed, 0x%08lX (%u found)", step, (unsigned long)hr, count);
    else sprintf_s(words, (size_t)size, "%d pin, %.3g to %.3g Hz, set to %.3f Hz, started %d", pins, slowest, fastest, actual, started);
    return SUCCEEDED(hr) && pins == 1 && started && actual > hz * 0.999 && actual < hz * 1.001 && fastest > 999999 && slowest < 0.1001;
}
