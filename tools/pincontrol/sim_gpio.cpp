// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pins without a board (PinControl.exe --simulate).
#include <windows.h>
#include "i2c.h"

namespace {
struct Simulated final : Backend {
    explicit Simulated(int count) : count_(count) {}
    int Count() override { return count_; }
    int Open(int app) override
    {
        if (app == 20) return OpenBusy;    // a pin in use elsewhere: 37 on the Nova, 36 on the M2
        pins_[app] = {};
        pins_[app].open = true;
        return OpenOk;
    }
    bool SetOutput(int app, bool on) override { pins_[app].output = on; return pins_[app].open; }
    bool Write(int app, bool high) override { pins_[app].latch = high; return pins_[app].open; }
    bool Read(int app, bool *high) override
    {
        if (!pins_[app].open) return false;
        if (pins_[app].output) *high = pins_[app].latch;
        else if (app == 1) *high = (GetTickCount64() / 700) & 1;    // header pin 8: something blinking
        else
            for (int i = 0; i < kHeaderPins; i++)
                if (g_board->header[i].app == app) *high = g_board->header[i].pull == Pull::Up;
        return true;
    }
    void Close(int app) override { pins_[app] = {}; }
    struct Pin { bool open, output, latch; };
    Pin pins_[kMostAppPins] = {};
    int count_;
};
}

namespace {
struct SimulatedI2c final : I2cBackend {
    bool on[kBusCount];
    bool Offered(int bus) override { return on[bus]; }
    Probe Ask(int bus, int address) override
    {
        Sleep(5);
        if (bus == 1) return Probe::Stuck;
        return address == 0x3C || address == 0x68 || address == 0x76 ? Probe::Answered : Probe::Silent;
    }
};
}

I2cBackend *CreateSimulatedI2c(bool first, bool second)
{
    static SimulatedI2c backend;
    backend.on[0] = first;
    backend.on[1] = second;
    return &backend;
}

Backend *CreateSimulatedBackend(int count)
{
    static Simulated backend(count);
    return &backend;
}
