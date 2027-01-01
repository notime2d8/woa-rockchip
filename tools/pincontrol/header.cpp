// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "pins.h"

Header::Header(Backend *backend, bool first, bool second, bool serial, bool spi) : backend_(backend), count_(backend ? backend->Count() : 0), bus_{ first, second }, serial_(serial), spi_(spi) {}

// The buses are known by name and the fan pin is the only other pin that can
// be missing, so a wrong idea of either never passes.
bool Header::CountOk() const
{
    const int count = count_ + 2 * bus_[0] + 2 * bus_[1];
    return count == g_board->appPins || (g_board->fanPin && count == g_board->appPins + 1);
}

int Header::BusOf(int pin) const
{
    for (int i = 0; i < kBusCount; i++)
        if (bus_[i] && (pin == g_board->buses[i].sda || pin == g_board->buses[i].scl)) return i;
    return -1;
}

int Header::App(int pin) const
{
    int app = g_board->header[pin - 1].app;
    for (int i = 0; i < kBusCount; i++)
        if (bus_[i] && g_board->header[g_board->buses[i].sda - 1].app < g_board->header[pin - 1].app) app -= 2;
    return app;
}

bool Header::Usable(int pin) const
{
    if (pin < 1 || pin > kHeaderPins || !CountOk()) return false;
    const HeaderPin &p = g_board->header[pin - 1];
    return p.kind == Kind::Gpio && BusOf(pin) < 0 && !Serial(pin) && !Spi(pin) && App(pin) < count_;
}

// An input again before the handle goes: the firmware asks Windows to leave
// a closed pin as it is, and an output must not stay one.
void Header::Release(int pin)
{
    State &s = state_[pin - 1];
    if (s.mode == Mode::Off) return;
    if (s.mode == Mode::Output) backend_->SetOutput(App(pin), false);
    backend_->Close(App(pin));
    s = {};
}

void Header::Lose(int pin)
{
    Release(pin);
    lost_ = pin;
}

OpenResult Header::SetMode(int pin, Mode mode)
{
    if (!Usable(pin)) return OpenFailed;
    State &s = state_[pin - 1];
    const int app = App(pin);
    if (s.mode == mode) return OpenOk;
    if (mode == Mode::Off) {
        Release(pin);
        return OpenOk;
    }
    if (s.mode == Mode::Off) {
        const int result = backend_->Open(app);
        if (result != OpenOk) return (OpenResult)result;
        s.mode = Mode::Input;
        if (!backend_->Read(app, &s.high)) {
            Release(pin);
            return OpenFailed;
        }
    }
    if (mode == Mode::Output) {
        // The output starts at the level the wire has now, and the level is
        // set before the direction, so nothing on the wire jumps.
        bool high = false;
        if (!backend_->Read(app, &high) || !backend_->Write(app, high) || !backend_->SetOutput(app, true)) {
            Release(pin);
            return OpenFailed;
        }
        s.mode = Mode::Output;
        s.high = high;
        if (!backend_->Write(app, high)) {
            Release(pin);
            return OpenFailed;
        }
    } else if (s.mode == Mode::Output) {
        if (!backend_->SetOutput(app, false) || !backend_->Read(app, &s.high)) {
            Release(pin);
            return OpenFailed;
        }
        s.mode = Mode::Input;
    }
    if (lost_ == pin) lost_ = 0;
    return OpenOk;
}

bool Header::SetLevel(int pin, bool high)
{
    if (!Usable(pin) || GetMode(pin) != Mode::Output) return false;
    if (!backend_->Write(App(pin), high)) {
        Lose(pin);
        return false;
    }
    state_[pin - 1].high = high;
    return true;
}

bool Header::Poll()
{
    bool changed = false;
    for (int pin = 1; pin <= kHeaderPins; pin++) {
        State &s = state_[pin - 1];
        if (s.mode != Mode::Input) continue;
        bool high = false;
        if (!backend_->Read(App(pin), &high)) {
            Lose(pin);
            changed = true;
        } else if (high != s.high) {
            s.high = high;
            changed = true;
        }
    }
    return changed;
}

void Header::ReleaseAll()
{
    for (int pin = 1; pin <= kHeaderPins; pin++) Release(pin);
}
