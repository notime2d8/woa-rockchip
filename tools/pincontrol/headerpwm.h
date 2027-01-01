// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pin Control: PWM on the header.
#pragma once
#include "pins.h"

int PwmIndex(int pin);                              // in the board's PWM pins, or -1

// None: the firmware offers no PWM. NoDriver: it does, Windows does not.
// Either way the pins are GPIOs.
enum class PwmState : unsigned char { None, NoDriver, Ready };
enum class PwmResult : unsigned char { Ok, Busy, Failed };

// Every channel is a controller with one pin. Closing one stops it, and the
// header pin is a GPIO again.
struct PwmIo {
    virtual PwmState State() = 0;
    virtual PwmResult Open(int index) = 0;                          // stopped
    virtual bool Period(int index, double hz, double *actual) = 0;
    virtual bool Duty(int index, double share) = 0;                 // 0 to 1
    virtual bool Invert(int index, bool low) = 0;                   // only while stopped
    virtual bool Run(int index, bool on) = 0;
    virtual void Close(int index) = 0;
};
PwmIo *CreateWindowsPwm();                          // never null
PwmIo *CreateSimulatedPwm(PwmState state);

constexpr double kPwmSlowest = 0.1, kPwmFastest = 1e6;
constexpr double kServoHz = 50;

// The page's settings of one pin, and the order of calls that never lets a
// pin give a wave nobody chose.
struct PwmSetting { bool on; double hz, share, actual; };
class PwmPanel {
public:
    explicit PwmPanel(PwmIo *io) : io_(io) { for (PwmSetting &s : set_) s = { false, 1000, 0, 0 }; }
    PwmState State() const { return io_->State(); }
    const PwmSetting &Get(int index) const { return set_[index]; }
    PwmResult Start(int index);
    void Stop(int index);
    bool SetHz(int index, double hz);               // false: out of range, or the pin was lost and stopped
    bool SetShare(int index, double share);
    void StopAll();
private:
    PwmIo *io_;
    PwmSetting set_[kMostPwm];
};
bool ParseHz(const wchar_t *text, double *hz);      // "50", "1.5k", "20 kHz", "1 MHz"
void FormatHz(double hz, wchar_t *text, int size);
