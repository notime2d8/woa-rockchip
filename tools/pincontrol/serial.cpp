// SPDX-License-Identifier: BSD-2-Clause-Patent
// The header's serial port: finding it, opening it, and the wire test.
#include "serial.h"
#include <initguid.h>
#include <devpkey.h>
#include <cfgmgr32.h>
#include <ntddser.h>
#include <string.h>
#include <wchar.h>

DEFINE_GUID(kComPorts, 0x86E0D1E0, 0x8089, 0x11D0, 0x9C, 0xE4, 0x08, 0x00, 0x3E, 0x30, 0x1F, 0x73);    // GUID_DEVINTERFACE_COMPORT
static const wchar_t kDevice[] = L"ACPI\\RKCP3006";    // the firmware's UART for the header

static void FindComName(wchar_t *name, DWORD count)
{
    HKEY key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DEVICEMAP\\SERIALCOMM", 0, KEY_READ, &key)) return;
    for (DWORD i = 0;; i++) {
        wchar_t device[64], value[16] = L"";
        DWORD deviceSize = ARRAYSIZE(device), size = sizeof value - sizeof(wchar_t), type = 0;
        const LSTATUS status = RegEnumValueW(key, i, device, &deviceSize, nullptr, &type, (BYTE *)value, &size);
        if (status == ERROR_NO_MORE_ITEMS) break;
        if (status == ERROR_SUCCESS && type == REG_SZ && !wcsncmp(device, L"\\Device\\RkUart", 14)) wcsncpy_s(name, count, value, _TRUNCATE);
    }
    RegCloseKey(key);
}

SerialPort FindSerialPort()
{
    SerialPort port;
    const ULONG present = CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT;
    static wchar_t list[4096];
    ULONG size = 0;
    if (CM_Get_Device_ID_List_SizeW(&size, kDevice, present) != CR_SUCCESS || size < 2 || size > ARRAYSIZE(list) ||
        CM_Get_Device_ID_ListW(kDevice, list, size, present) != CR_SUCCESS || !list[0]) return port;
    port.state = SerialState::NoDriver;
    if (CM_Get_Device_Interface_List_SizeW(&size, (GUID *)&kComPorts, list, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || size < 2) return port;
    wchar_t paths[1024];
    wchar_t id[MAX_DEVICE_ID_LEN];
    wcsncpy_s(id, list, _TRUNCATE);
    if (size > ARRAYSIZE(paths) ||
        CM_Get_Device_Interface_ListW((GUID *)&kComPorts, id, paths, size, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || !paths[0]) return port;
    if (wcsncpy_s(port.path, paths, _TRUNCATE)) return port;
    FindComName(port.name, ARRAYSIZE(port.name));
    port.state = SerialState::Ready;
    return port;
}

namespace {
struct WindowsSerial final : SerialIo {
    HANDLE port = INVALID_HANDLE_VALUE;
    ~WindowsSerial() override { if (port != INVALID_HANDLE_VALUE) CloseHandle(port); }

    bool SetSpeed(int speed) override
    {
        DCB dcb = { sizeof dcb };
        if (!GetCommState(port, &dcb)) return false;
        dcb.BaudRate = (DWORD)speed;
        dcb.fBinary = TRUE;
        dcb.fParity = dcb.fOutxCtsFlow = dcb.fOutxDsrFlow = dcb.fDsrSensitivity = dcb.fOutX = dcb.fInX = dcb.fErrorChar = dcb.fNull = dcb.fAbortOnError = FALSE;
        dcb.fDtrControl = DTR_CONTROL_ENABLE;
        dcb.fRtsControl = RTS_CONTROL_ENABLE;
        dcb.ByteSize = 8;
        dcb.Parity = NOPARITY;
        dcb.StopBits = ONESTOPBIT;
        // Reads return with what is there, or after 30 ms.
        COMMTIMEOUTS times = { MAXDWORD, MAXDWORD, 30, 0, 5000 };
        return SetCommState(port, &dcb) && SetCommTimeouts(port, &times);
    }
    int Read(unsigned char *data, int size) override
    {
        DWORD done = 0;
        return ReadFile(port, data, (DWORD)size, &done, nullptr) ? (int)done : -1;
    }
    bool Write(const unsigned char *data, int size) override
    {
        DWORD done = 0;
        return WriteFile(port, data, (DWORD)size, &done, nullptr) && done == (DWORD)size;
    }
    void Purge() override { PurgeComm(port, PURGE_RXCLEAR | PURGE_TXCLEAR | PURGE_RXABORT | PURGE_TXABORT); }
    bool Loop(bool on) override
    {
        ULONG lines = on ? 0x13 : 0x03;    // the UART's MCR: loop, RTS, DTR
        DWORD done = 0;
        return DeviceIoControl(port, IOCTL_SERIAL_SET_MODEM_CONTROL, &lines, sizeof lines, nullptr, 0, &done, nullptr);
    }
};

struct SimulatedSerial final : SerialIo {
    unsigned char held[4096];
    int count = 0;
    bool SetSpeed(int) override { return true; }
    int Read(unsigned char *data, int size) override
    {
        if (!count) { Sleep(30); return 0; }
        const int n = size < count ? size : count;
        memcpy(data, held, n);
        memmove(held, held + n, count - n);
        count -= n;
        return n;
    }
    bool Write(const unsigned char *data, int size) override
    {
        if (size > (int)sizeof held - count) return false;
        memcpy(held + count, data, size);
        count += size;
        return true;
    }
    void Purge() override { count = 0; }
    bool Loop(bool) override { return true; }
};
}

SerialIo *OpenSerial(const SerialPort &port, DWORD *error)
{
    auto *io = new WindowsSerial;
    io->port = CreateFileW(port.path, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    *error = io->port == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
    if (*error) {
        delete io;
        return nullptr;
    }
    return io;
}

SerialIo *CreateSimulatedSerial() { return new SimulatedSerial; }

WireTest TestWire(SerialIo *io, int speed)
{
    unsigned char sent[256], got[256] = {}, junk[64];
    for (int i = 0; i < 256; i++) sent[i] = (unsigned char)(i * 167 + 85);    // odd factor: every value once
    io->Purge();
    for (int i = 0; i < 10 && io->Read(junk, sizeof junk) > 0; i++) {}
    if (!io->Write(sent, sizeof sent)) return { WireTest::Failed, 0 };
    // Ten bits a byte, and half a second to spare.
    const ULONGLONG end = GetTickCount64() + 500 + 256 * 10 * 1000 / speed;
    int count = 0;
    while (count < 256) {
        const int n = io->Read(got + count, 256 - count);
        if (n < 0) return { WireTest::Failed, count };
        count += n;
        if (!n && GetTickCount64() >= end) break;
    }
    if (!count) return { WireTest::Nothing, 0 };
    if (memcmp(sent, got, count)) return { WireTest::Different, count };
    return { count == 256 ? WireTest::Same : WireTest::Short, count };
}

WireTest TestInside(SerialIo *io, int speed)
{
    if (!io->Loop(true)) return { WireTest::Failed, 0 };
    const WireTest test = TestWire(io, speed);
    io->Loop(false);
    return test;
}
