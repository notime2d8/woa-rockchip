// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pin Control: the header's two I2C buses and the scan for devices.
#pragma once
#include "pins.h"

enum class Probe : unsigned char { Silent, Answered, Stuck, Refused };

// What Windows.Devices.I2c does, or a simulation of it.
struct I2cBackend {
    virtual bool Offered(int bus) = 0;            // bus: index in the board's buses
    virtual Probe Ask(int bus, int address) = 0;  // reads one byte; slow, not for the window's thread
};

constexpr int kFirstAddress = 0x08, kLastAddress = 0x77;    // the rest are reserved

struct ScanResult {
    enum State : unsigned char { None, Running, Done, Stuck, Refused } state = None;
    unsigned char found[kLastAddress + 1] = {};
    int count = 0;
};

// Asks every address once. A bus that does not move (three timeouts in all,
// each asked twice) ends it: a wire is held low. stop: checked before each
// address.
ScanResult ScanBus(I2cBackend *backend, int bus, const volatile long *stop);

// What usually has this address, or null.
const wchar_t *UsualDevice(int address);

I2cBackend *CreateWindowsI2c();
I2cBackend *CreateSimulatedI2c(bool first, bool second);
