// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "i2c.h"

ScanResult ScanBus(I2cBackend *backend, int bus, const volatile long *stop)
{
    ScanResult r;
    int stuck = 0;
    for (int address = kFirstAddress; address <= kLastAddress; address++) {
        if (*stop) return {};
        Probe answer = backend->Ask(bus, address);
        if (answer == Probe::Stuck) answer = backend->Ask(bus, address);
        if (answer == Probe::Refused) { r.state = ScanResult::Refused; return r; }
        if (answer == Probe::Stuck && ++stuck == 3) { r.state = ScanResult::Stuck; return r; }
        if (answer == Probe::Answered) {
            r.found[address] = 1;
            r.count++;
        }
    }
    r.state = ScanResult::Done;
    return r;
}

const wchar_t *UsualDevice(int address)
{
    switch (address) {
    case 0x1E: return L"compass";
    case 0x20: case 0x21: case 0x22: case 0x23: return L"pin expander or light sensor";
    case 0x27: case 0x3F: return L"text display";
    case 0x29: return L"distance or light sensor";
    case 0x38: return L"touch screen or humidity sensor";
    case 0x3C: case 0x3D: return L"small OLED display";
    case 0x40: return L"power, humidity or servo board";
    case 0x44: case 0x45: return L"humidity sensor";
    case 0x48: case 0x49: case 0x4A: case 0x4B: return L"analog input or temperature";
    case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57: return L"memory (EEPROM)";
    case 0x5A: return L"infrared thermometer or touch";
    case 0x68: case 0x69: return L"clock or motion sensor";
    case 0x76: case 0x77: return L"pressure sensor";
    default: return nullptr;
    }
}
