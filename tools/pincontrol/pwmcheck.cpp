// SPDX-License-Identifier: BSD-2-Clause-Patent
// pwmcheck: the header's PWM without a wire. It starts each channel and
// watches the header pin itself as a GPIO: frequency, duty cycle, polarity,
// the resting level, and that the pin is a GPIO again afterwards, also when
// the program that used it was killed. Connect nothing to the pins during
// the test. Exit code 0: passed.
#include <windows.h>
#include <stdio.h>
#include <math.h>
#include <initializer_list>
#include "headerpwm.h"
#include "pins.h"
#include "winrt_pwm.h"

static int g_bad;
static void Result(bool ok, const char *what) { printf("%s  %s\n", ok ? "PASS" : "FAIL", what); fflush(stdout); g_bad += !ok; }

static LARGE_INTEGER g_second;
struct Wave {
    double hz, share; int looks, rises, slowestUs, highs; bool read;
    bool Rests(double level) const { return read && looks > 10 && highs == (level != 0 ? looks : 0); }    // in every single look
};

// Looks at the pin as fast as it can. Time-weighted, so uneven looks do not
// bend the duty cycle.
static Wave Watch(Backend *pins, int app, int ms)
{
    Wave w = { 0, 0, 0, 0, 0, 0, true };
    LARGE_INTEGER start, last, now;
    LONGLONG high = 0, firstRise = 0, lastRise = 0, highAtFirst = 0, highAtLast = 0, slowest = 0;
    bool before = false, level = false;
    QueryPerformanceCounter(&start);
    last = start;
    const LONGLONG until = g_second.QuadPart * ms / 1000;
    do {
        w.read = w.read && pins->Read(app, &level);
        QueryPerformanceCounter(&now);
        const LONGLONG step = now.QuadPart - last.QuadPart;
        if (w.looks) {
            slowest = max(slowest, step);
            if (before && level) high += step;
            else if (before != level) high += step / 2;
            if (!before && level) {
                if (!w.rises++) firstRise = now.QuadPart, highAtFirst = high;
                lastRise = now.QuadPart;
                highAtLast = high;
            }
        }
        w.highs += level;
        before = level;
        last = now;
        w.looks++;
    } while (w.read && now.QuadPart - start.QuadPart < until);
    w.slowestUs = (int)(slowest * 1000000 / g_second.QuadPart);
    if (w.rises > 1) {    // whole periods only
        w.hz = (w.rises - 1) * (double)g_second.QuadPart / (double)(lastRise - firstRise);
        w.share = (double)(highAtLast - highAtFirst) / (double)(lastRise - firstRise);
    } else
        w.share = (double)high / (double)max(1LL, now.QuadPart - start.QuadPart);
    return w;
}

static bool Near(double a, double b, double by) { return fabs(a - b) <= by; }

struct Look { Backend *pins; int app, ms; Wave wave; };
static void During(void *context)
{
    Look *l = (Look *)context;
    Sleep(25);
    l->wave = Watch(l->pins, l->app, l->ms);
}

int wmain(int argc, wchar_t **argv)
{
    ChooseBoard();
    PwmIo *io = CreateWindowsPwm();
    double actual = 0;
    if (argc > 2 && !wcscmp(argv[1], L"hold")) {    // a program that is killed while it uses a pin
        const int i = _wtoi(argv[2]);
        if (i < 0 || i >= g_board->pwmCount || io->Open(i) != PwmResult::Ok || !io->Period(i, 100, &actual) || !io->Invert(i, g_board->header[g_board->pwm[i].pin - 1].pull == Pull::Down) ||
            !io->Duty(i, 0) || !io->Run(i, true)) return 2;
        Sleep(20000);
        return 0;
    }
    char words[260];
    if (io->State() != PwmState::Ready) {
        printf("FAIL  %s\n", io->State() == PwmState::None ? "no PWM in the firmware's tables" : "Windows does not offer all five channels (driver rk3xpwm?)");
        return 1;
    }
    Backend *pins = CreateWindowsBackend();
    if (!pins) { printf("FAIL  Windows offers no header pins to watch\n"); return 1; }
    QueryPerformanceFrequency(&g_second);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, ARRAYSIZE(self));

    for (int i = 0; i < g_board->pwmCount; i++) {
        const HeaderPin &p = g_board->header[g_board->pwm[i].pin - 1];
        const int app = p.app;    // below the I2C pairs, so always Windows' number
        printf("--    pin %d, %ls\n", p.number, g_board->pwm[i].name);
        if (pins->Open(app) != OpenOk) { Result(false, "the pin can be watched"); continue; }
        const double idle = p.pull == Pull::Up ? 1 : 0;
        Wave w = Watch(pins, app, 20);
        sprintf_s(words, "before: a GPIO at its pull, %s", idle ? "high" : "low");
        Result(w.Rests(idle), words);

        Result(io->Open(i) == PwmResult::Ok, "opens");
        w = Watch(pins, app, 20);
        Result(w.Rests(idle), "open but never started: the pin is still untouched");
        const struct { double hz, share; int ms; } waves[] = { { 20, 0.25, 260 }, { 50, 0.075, 160 }, { 200, 0.5, 80 }, { 977, 0.3, 80 } };
        bool running = false;
        for (const auto &want : waves) {
            bool ok = io->Period(i, want.hz, &actual) && io->Duty(i, want.share);
            if (!running) ok = ok && io->Run(i, true), running = true;
            Sleep(55);    // the change waits for the end of a period
            for (int attempt = 0; attempt < 4; attempt++) {
                w = Watch(pins, app, want.ms);
                if (Near(w.hz, want.hz, want.hz * 0.02) && Near(w.share, want.share, 0.02)) break;    // Windows may look away
            }
            sprintf_s(words, "%.0f Hz, %.1f %%: measured %.2f Hz, %.1f %% (%d looks, slowest %d us)", want.hz, want.share * 100, w.hz, w.share * 100, w.looks, w.slowestUs);
            Result(ok && w.read && Near(w.hz, want.hz, want.hz * 0.02) && Near(w.share, want.share, 0.02), words);
        }
        bool ok = io->Period(i, 19700, &actual) && io->Duty(i, 0.4);
        w = Watch(pins, app, 60);
        sprintf_s(words, "19.7 kHz, 40 %%: high %.1f %% of the time", w.share * 100);
        Result(ok && Near(w.share, 0.4, 0.06), words);
        ok = io->Period(i, 100, &actual) && io->Duty(i, 1);
        Sleep(15);
        const Wave full = Watch(pins, app, 40);
        ok = ok && io->Duty(i, 0);
        Sleep(15);
        const Wave none = Watch(pins, app, 40);
        sprintf_s(words, "100 %% stays high, 0 %% stays low: %d of %d looks and %d of %d", full.highs, full.looks, none.highs, none.looks);
        Result(ok && full.Rests(1) && none.Rests(0), words);
        ok = io->Duty(i, 0.5) && !io->Invert(i, true) && io->Run(i, false);
        w = Watch(pins, app, 40);
        Result(ok && w.Rests(0), "stopped: rests low, and the polarity could not change before");
        ok = io->Invert(i, true);
        w = Watch(pins, app, 20);
        const bool rests = w.Rests(1);
        ok = ok && io->Duty(i, 0.25) && io->Run(i, true);
        Sleep(15);
        w = Watch(pins, app, 105);
        sprintf_s(words, "inverted, 25 %%: %s, high %.1f %% of the time", rests ? "rests high" : "does NOT rest high", w.share * 100);
        Result(ok && rests && Near(w.share, 0.75, 0.02), words);
        double unused = 0;
        Result(!io->Period(i, 0.05, &unused) && !io->Period(i, 2e6, &unused), "0.05 Hz and 2 MHz are refused");
        ok = io->Run(i, false);
        if (p.pull == Pull::Up) ok = ok && io->Invert(i, false);
        const bool rest = Watch(pins, app, 20).Rests(1 - idle);    // the opposite of the pull
        io->Close(i);
        w = Watch(pins, app, 20);
        Result(ok && rest && w.Rests(idle), "stopped at the other level, then closed: a GPIO at its pull again");

        Look look = { pins, app, 110, {} };
        ok = WinrtPwm(g_board->pwm[i].name, 100, 0.6, During, &look, words, sizeof words);
        printf("info  Windows.Devices.Pwm: %s\n", words);
        sprintf_s(words, "Windows.Devices.Pwm by name, 100 Hz, 60 %%: measured %.2f Hz, %.1f %%", look.wave.hz, look.wave.share * 100);
        Result(ok && Near(look.wave.hz, 100, 2) && Near(look.wave.share, 0.6, 0.02) && Watch(pins, app, 20).Rests(idle), words);

        wchar_t line[MAX_PATH + 20];
        swprintf_s(line, L"\"%ls\" hold %d", self, i);
        STARTUPINFOW si = { sizeof si };
        PROCESS_INFORMATION child = {};
        ok = CreateProcessW(nullptr, line, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &child);
        bool held = false;
        if (ok) {
            for (int wait = 0; wait < 100 && !held; wait++) Sleep(20), held = Watch(pins, app, 5).Rests(1 - idle);
            const bool busy = io->Open(i) == PwmResult::Busy;
            io->Close(i);
            Result(held && busy, "used by another program: refused here");
            TerminateProcess(child.hProcess, 1);
            WaitForSingleObject(child.hProcess, 5000);
            Sleep(20);
            ok = Watch(pins, app, 20).Rests(idle) && io->Open(i) == PwmResult::Ok;
            io->Close(i);
            CloseHandle(child.hThread);
            CloseHandle(child.hProcess);
        }
        Result(ok, "that program was killed: the pin is a GPIO again and free");
        pins->Close(app);
    }
    printf("%s\n", g_bad ? "FAILED" : "all passed");
    return g_bad != 0;
}
