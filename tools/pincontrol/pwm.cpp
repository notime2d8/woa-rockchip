// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <stdio.h>
#include <wchar.h>
#include "headerpwm.h"

int PwmIndex(int pin)
{
    for (int i = 0; i < g_board->pwmCount; i++)
        if (g_board->pwm[i].pin == pin) return i;
    return -1;
}

PwmResult PwmPanel::Start(int index)
{
    PwmSetting &s = set_[index];
    if (s.on) return PwmResult::Ok;
    const PwmResult opened = io_->Open(index);
    if (opened != PwmResult::Ok) return opened;
    // All settings first: the wave starts as chosen.
    if (!io_->Period(index, s.hz, &s.actual) || !io_->Duty(index, s.share) || !io_->Run(index, true)) {
        io_->Close(index);
        return PwmResult::Failed;
    }
    s.on = true;
    return PwmResult::Ok;
}

void PwmPanel::Stop(int index)
{
    if (!set_[index].on) return;
    io_->Close(index);
    set_[index].on = false;
    set_[index].share = 0;    // the next start is at rest again
}

bool PwmPanel::SetHz(int index, double hz)
{
    PwmSetting &s = set_[index];
    if (!(hz >= kPwmSlowest && hz <= kPwmFastest)) return false;
    if (s.on && !io_->Period(index, hz, &s.actual)) {
        Stop(index);
        return false;
    }
    s.hz = hz;
    return true;
}

bool PwmPanel::SetShare(int index, double share)
{
    PwmSetting &s = set_[index];
    if (!(share >= 0 && share <= 1)) return false;
    if (s.on && !io_->Duty(index, share)) {
        Stop(index);
        return false;
    }
    s.share = share;
    return true;
}

void PwmPanel::StopAll()
{
    for (int i = 0; i < g_board->pwmCount; i++) Stop(i);
}

bool ParseHz(const wchar_t *text, double *hz)
{
    wchar_t *end = nullptr;
    double value = wcstod(text, &end);
    if (end == text) return false;
    while (*end == L' ') end++;
    if (*end == L'k' || *end == L'K') value *= 1e3, end++;
    else if (*end == L'M' || *end == L'm') value *= 1e6, end++;
    while (*end == L' ') end++;
    if ((end[0] == L'h' || end[0] == L'H') && (end[1] == L'z' || end[1] == L'Z')) end += 2;
    while (*end == L' ') end++;
    if (*end || !(value >= kPwmSlowest && value <= kPwmFastest)) return false;
    *hz = value;
    return true;
}

void FormatHz(double hz, wchar_t *text, int size)
{
    if (hz >= 999999.5) swprintf(text, (size_t)size, L"%.4g MHz", hz / 1e6);
    else if (hz >= 999.95) swprintf(text, (size_t)size, L"%.4g kHz", hz / 1e3);
    else swprintf(text, (size_t)size, L"%.4g Hz", hz);
}

namespace {
struct Simulated final : PwmIo {
    PwmState state;
    PwmState State() override { return state; }
    PwmResult Open(int) override { return PwmResult::Ok; }
    bool Period(int, double hz, double *actual) override { *actual = 24e6 / (double)(long long)(24e6 / hz + 0.5); return true; }
    bool Duty(int, double) override { return true; }
    bool Invert(int, bool) override { return true; }
    bool Run(int, bool) override { return true; }
    void Close(int) override {}
};
}

PwmIo *CreateSimulatedPwm(PwmState state)
{
    static Simulated io;
    io.state = state;
    return &io;
}
