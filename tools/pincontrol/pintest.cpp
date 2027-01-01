// SPDX-License-Identifier: BSD-2-Clause-Patent
// Checks of header.cpp and the map (x64, for Wine): the order of the calls
// that reach a pin, and what happens when one fails.
#include <stdio.h>
#include <string>
#include "headerpwm.h"
#include "i2c.h"
#include "serial.h"

struct Recorder final : Backend {
    std::string log;
    int count = g_board->appPins, failAfter = -1;
    bool wire = true, output = false, open = false;
    bool Step(const char *what) { log += what; log += ' '; return failAfter < 0 || failAfter-- > 0; }
    int Count() override { return count; }
    int Open(int) override { if (!Step("open")) return OpenFailed; open = true; return OpenOk; }
    bool SetOutput(int, bool on) override { const bool ok = Step(on ? "OUT" : "in"); if (ok) output = on; return ok; }
    bool Write(int, bool high) override { return Step(high ? "w1" : "w0"); }
    bool Read(int, bool *high) override { *high = wire; return Step("r"); }
    void Close(int) override { log += "close "; open = false; }
};

struct FakeBus final : I2cBackend {
    Probe normal = Probe::Silent;
    int asked = 0, stuckOnce = 0;
    bool Offered(int) override { return true; }
    Probe Ask(int, int address) override
    {
        asked++;
        if (address == 0x20 && !stuckOnce++) return Probe::Stuck;    // one late answer is not a stuck bus
        return address == 0x08 || address == 0x77 ? Probe::Answered : normal;
    }
};

static int failures;
static void Check(const char *name, bool ok, const std::string &detail = "")
{
    printf("%s  %s%s%s\n", ok ? "PASS" : "FAIL", name, detail.empty() ? "" : ": ", detail.c_str());
    failures += !ok;
}

static void CheckMap(int pins)
{
    bool seen[kMostAppPins] = {}, map = true;
    for (int i = 0; i < kHeaderPins; i++) {
        const HeaderPin &p = g_board->header[i];
        map &= p.number == i + 1;
        if (p.kind != Kind::Gpio) { map &= p.app == -1; continue; }
        map &= p.app >= 0 && p.app < pins && !seen[p.app];
        if (map) seen[p.app] = true;
    }
    for (int i = 0; i < pins; i++) map &= seen[i];
    Check("every Windows pin once", map);
}

int main()
{
    {
        Recorder b; Header h(&b);
        h.SetMode(8, Mode::Output);
        Check("output: level before direction, starts at the wire's level", b.log == "open r r w1 OUT w1 " && h.High(8), b.log);
        b.log = ""; h.SetLevel(8, false);
        Check("switch", b.log == "w0 " && !h.High(8), b.log);
        b.log = ""; h.SetMode(8, Mode::Off);
        Check("release an output: input first, then close", b.log == "in close ", b.log);
        b.log = ""; Check("no level on a pin that is no output", !h.SetLevel(8, true) && b.log.empty());
    }
    {
        Recorder b; Header h(&b);
        h.SetMode(7, Mode::Input); h.SetMode(7, Mode::Output); b.log = "";
        h.ReleaseAll();
        Check("leaving the program", b.log == "in close " && h.GetMode(7) == Mode::Off, b.log);
        h.SetMode(7, Mode::Input); b.wire = false; b.log = "";
        Check("a change on an input is seen", h.Poll() && !h.High(7) && !h.Poll());
        b.failAfter = 0;
        Check("a lost input is released", h.Poll() && h.GetMode(7) == Mode::Off && h.LostPin() == 7 && !b.open);
    }
    for (int step = 0; step < 6; step++) {
        Recorder b; b.failAfter = step; Header h(&b);
        const bool failed = h.SetMode(8, Mode::Output) == OpenFailed;
        Check("failure while becoming an output leaves nothing open or driven", failed && !b.open && !b.output && h.GetMode(8) == Mode::Off, b.log);
    }
    for (int count : { 0, 25, 28 }) {
        Recorder b; b.count = count; Header h(&b);
        bool any = false;
        for (int pin = 0; pin <= 41; pin++) any |= h.Usable(pin) || h.SetMode(pin, Mode::Output) == OpenOk;
        Check("unknown number of pins: none usable", !any && b.log.empty());
    }
    {
        Recorder b; Header h(&b); int usable = 0; bool wrong = false;
        for (int pin = 1; pin <= 40; pin++) { usable += h.Usable(pin); if (g_board->header[pin - 1].kind != Kind::Gpio && h.SetMode(pin, Mode::Input) == OpenOk) wrong = true; }
        Check("26 pins, no supply, ground, sound or fan pin", usable == 26 && !wrong && !h.Usable(g_board->fanPin) && !h.Usable(35) && b.log.empty());
        b.count = g_board->appPins + 1; Header fan(&b);
        Check("fan pin only when offered", fan.Usable(g_board->fanPin));
    }
    {
        // Windows' numbers must be the firmware's order without the pins that are buses.
        const int order[] = { 7, 8, 10, 11, 12, 13, 15, 16, 18, 19, 21, 22, 23, 24, 26, 29, 31, 32, 33, 36, 37, 40, 3, 5, 27, 28, 38 };
        bool numbers = true, refused = true;
        for (int setup = 0; setup < 8; setup++) {
            const bool a = setup & 1, b2 = setup & 2, fan = setup & 4;
            int listed[27], n = 0;
            for (int pin : order)
                if (!(a && (pin == 3 || pin == 5)) && !(b2 && (pin == 27 || pin == 28)) && (fan || pin != 38)) listed[n++] = pin;
            Recorder b; b.count = n; Header h(&b, a, b2); int usable = 0;
            for (int i = 0; i < n; i++) numbers &= h.Usable(listed[i]) && h.App(listed[i]) == i;
            for (int pin = 1; pin <= 40; pin++) usable += h.Usable(pin);
            numbers &= usable == n && (h.BusOf(3) == 0) == a && (h.BusOf(28) == 1) == b2 && h.BusOf(7) < 0;
            // A bus Windows did not name, or one that is not there: no pin at all.
            for (int belief = 0; belief < 4; belief++)
                if (belief != (setup & 3)) {
                    Header wrong(&b, belief & 1, belief & 2);
                    const bool samecount = ((belief & 1) + (belief >> 1)) == ((int)a + b2);
                    refused &= samecount || !wrong.CountOk();
                }
        }
        Check("numbers right for all 8 setups", numbers);
        Check("a missed bus: no pin usable", refused);
    }
    {
        FakeBus b; volatile long stop = 0;
        ScanResult r = ScanBus(&b, 0, &stop);
        Check("scan: every address once, both ends found", r.state == ScanResult::Done && r.count == 2 && r.found[0x08] && r.found[0x77] && b.asked == 113);
        b.normal = Probe::Stuck; b.asked = 0; r = ScanBus(&b, 0, &stop);
        Check("scan: a stuck bus ends it early", r.state == ScanResult::Stuck && b.asked == 7);
        b.normal = Probe::Refused; Check("scan: refused", ScanBus(&b, 0, &stop).state == ScanResult::Refused);
        stop = 1; b.asked = 0; Check("scan: stop", ScanBus(&b, 0, &stop).state == ScanResult::None && !b.asked);
    }
    {
        Recorder b; Header h(&b, false, false, true); bool numbers = true; int usable = 0;
        for (int pin = 1; pin <= 40; pin++) usable += h.Usable(pin);
        Header plain(&b);
        for (int pin : { 7, 11, 40, 3, 28 }) numbers &= h.App(pin) == plain.App(pin);
        Check("serial port: its two pins are not switched, the other numbers stay", usable == 24 && numbers && !h.Usable(8) && !h.Usable(10) &&
              h.SetMode(8, Mode::Output) == OpenFailed && b.log.empty());
        bool reach = true;
        for (int speed : kSpeeds) {
            const double got = 24e6 / 16 / (int)(24e6 / 16 / speed + 0.5);
            reach &= got / speed < 1.03 && got / speed > 0.97;
        }
        Check("every speed offered is within 3 % at 24 MHz", reach);
    }
    {
        struct Wire final : SerialIo {
            int mode = 0, held = 0, at = 0;
            unsigned char data[256];
            bool SetSpeed(int) override { return true; }
            void Purge() override {}
            bool loop = false, refuse = false;
            bool Loop(bool on) override { if (refuse) return false; loop = on; return true; }
            bool Write(const unsigned char *d, int n) override { if (mode == 4) return false; memcpy(data, d, n); held = mode == 1 ? 0 : mode == 3 ? 100 : n; at = 0; if (mode == 2) data[200] ^= 1; return true; }
            int Read(unsigned char *d, int n) override { int k = held - at; if (k > 7) k = 7; if (k > n) k = n; if (!k) Sleep(30); memcpy(d, data + at, k); at += k; return k; }
        } w;
        const WireTest::Result expect[] = { WireTest::Same, WireTest::Nothing, WireTest::Different, WireTest::Short, WireTest::Failed };
        bool right = true;
        for (w.mode = 0; w.mode < 5; w.mode++) { w.held = w.at = 0; right &= TestWire(&w, 115200).result == expect[w.mode]; }
        Check("wire test: passed, silent, changed, cut short, refused", right);
        w.mode = 0; const bool inside = TestInside(&w, 115200).result == WireTest::Same && !w.loop; w.refuse = true;
        Check("test inside the chip: loop off again, or refused", inside && TestInside(&w, 115200).result == WireTest::Failed);
        SerialIo *s = CreateSimulatedSerial(); Check("wire test on the simulated wire", TestWire(s, 9600).result == WireTest::Same); delete s;
    }
    {
        Recorder b, c; b.count = c.count = g_board->appPins - 2; Header h(&b, true, false, true, true), plain(&c, true);
        bool numbers = true, blocked = true; int usable = 0;
        for (int pin = 1; pin <= 40; pin++) { usable += h.Usable(pin); numbers &= !h.Usable(pin) || h.App(pin) == plain.App(pin); }
        for (int pin : { kSpiMosi, kSpiMiso, kSpiClock, g_board->spiSelect }) blocked &= !h.Usable(pin) && h.SetMode(pin, Mode::Output) == OpenFailed && h.Spi(pin) && !plain.Spi(pin);
        Check("SPI bus: its four pins are not switched, the other numbers stay", usable == 18 && numbers && blocked && b.log.empty());

        struct Bus final : SpiIo {
            int mode = 0; bool open = false;
            SpiState State() override { return SpiState::Ready; }
            bool Info(SpiInfo *) override { return false; }
            bool Open(int, int) override { open = mode != 4; return open; }
            bool Both(const unsigned char *o, int n, unsigned char *in, int) override
            {
                if (mode == 5) return false;
                for (int i = 0; i < n; i++) in[i] = mode == 1 ? 0 : mode == 2 ? 0xFF : mode == 3 ? o[i / 2] : o[i];    // 3: every byte twice
                return true;
            }
            bool Then(const unsigned char *, int, unsigned char *, int) override { return false; }
            bool Write(const unsigned char *, int) override { return false; }
            void Close() override { open = false; }
        } bus;
        const SpiTest expect[] = { SpiTest::Same, SpiTest::Nothing, SpiTest::Nothing, SpiTest::Different, SpiTest::Failed, SpiTest::Failed };
        bool right = true;
        for (bus.mode = 0; bus.mode < 6; bus.mode++) right &= TestSpiWire(&bus, 0, 1000000) == expect[bus.mode] && !bus.open;
        Check("SPI wire test: passed, silent low or high, doubled bytes, refused; always closed", right);
    }
    {
        struct Channel final : PwmIo {
            std::string log; int failAfter = -1; bool busy = false, open = false;
            bool Step(const char *what) { log += what; log += ' '; return failAfter < 0 || failAfter-- > 0; }
            PwmState State() override { return PwmState::Ready; }
            PwmResult Open(int) override { if (busy) return PwmResult::Busy; if (!Step("open")) return PwmResult::Failed; open = true; return PwmResult::Ok; }
            bool Period(int, double hz, double *actual) override { *actual = hz; return Step("period"); }
            bool Duty(int, double) override { return Step("duty"); }
            bool Invert(int, bool) override { return Step("invert"); }
            bool Run(int, bool on) override { return Step(on ? "RUN" : "stop"); }
            void Close(int) override { log += "close "; open = false; }
        } c;
        PwmPanel p(&c);
        const bool started = p.Start(3) == PwmResult::Ok;
        Check("PWM: everything set before it runs, and it starts at 0 %", started && c.log == "open period duty RUN " && p.Get(3).share == 0 && p.Get(3).hz == 1000, c.log);
        c.log = ""; bool set = p.SetHz(3, 50) && p.SetShare(3, 0.075) && c.log == "period duty " && !p.SetHz(3, 0.05) && !p.SetHz(3, 2e6) && !p.SetShare(3, 1.1);
        c.log = ""; p.StopAll();
        Check("PWM: changed, out of range refused, stopped back at 0 %", set && c.log == "close " && p.Get(3).share == 0 && p.Get(3).hz == 50 && !p.Get(3).on, c.log);
        bool clean = true;
        for (int step = 0; step < 4; step++) { c.failAfter = step; clean &= p.Start(0) == PwmResult::Failed && !c.open && !p.Get(0).on; }
        c.failAfter = -1; c.busy = true; clean &= p.Start(0) == PwmResult::Busy; c.busy = false;
        p.Start(1); c.failAfter = 0; clean &= !p.SetShare(1, 0.5) && !c.open && !p.Get(1).on; c.failAfter = -1;
        Check("PWM: any failure closes the channel", clean);
        double hz = 0; bool text = true;
        const struct { const wchar_t *t; double hz; } good[] = { { L"50", 50 }, { L"50 Hz", 50 }, { L"1.5k", 1500 }, { L"20 kHz", 20000 }, { L"1 MHz", 1e6 }, { L"0.1", 0.1 } };
        for (auto &g : good) text &= ParseHz(g.t, &hz) && hz > g.hz * 0.999999 && hz < g.hz * 1.000001;
        for (const wchar_t *b : { L"", L"abc", L"0", L"-5", L"2 MHz", L"0.05", L"50 V", L"nan", L"inf" }) text &= !ParseHz(b, &hz);
        for (double f : { 0.1, 50.0, 999.0, 1000.0, 1234.0, 25000.0, 999990.0, 1e6 }) { wchar_t t[32]; FormatHz(f, t, 32); text &= ParseHz(t, &hz) && hz / f > 0.999 && hz / f < 1.001; }
        Check("frequencies: typed and shown", text);
        bool apart = true;
        for (int i = 0; i < g_board->pwmCount; i++) { const PwmPin &q = g_board->pwm[i]; apart &= g_board->header[q.pin - 1].kind == Kind::Gpio && !IsSpiPin(q.pin) && q.pin != g_board->fanPin && q.pin != 8 && q.pin != 10 && q.pin != 3 && q.pin != 5 && PwmIndex(q.pin) >= 0; }
        Check("PWM pins are GPIOs and no bus or fan pin", apart && PwmIndex(7) < 0);
    }
    CheckMap(27);

    g_board = &kOdroidM2;
    {
        const int order[] = { 7, 8, 10, 11, 12, 13, 15, 16, 18, 19, 21, 22, 23, 24, 26, 29, 31, 32, 33, 35, 36, 3, 5, 27, 28 };
        bool numbers = true, refused = true;
        for (int setup = 0; setup < 4; setup++) {
            const bool a = setup & 1, b2 = setup & 2;
            int listed[25], n = 0;
            for (int pin : order)
                if (!(a && (pin == 3 || pin == 5)) && !(b2 && (pin == 27 || pin == 28))) listed[n++] = pin;
            Recorder b; b.count = n; Header h(&b, a, b2); int usable = 0;
            for (int i = 0; i < n; i++) numbers &= h.Usable(listed[i]) && h.App(listed[i]) == i;
            for (int pin = 1; pin <= 40; pin++) usable += h.Usable(pin);
            numbers &= usable == n;
            for (int extra : { -1, 1, 2 }) { Recorder c; c.count = n + extra; refused &= !Header(&c, a, b2).CountOk(); }
        }
        Check("ODROID-M2: numbers right for all 4 setups", numbers);
        Check("ODROID-M2: any other number of pins refused", refused);
        Recorder b; b.count = 23; Header h(&b, true, false, true, true); int usable = 0;
        for (int pin = 1; pin <= 40; pin++) usable += h.Usable(pin);
        Check("ODROID-M2: buses and serial port are not switched, no analog pin is", usable == 17 && h.Spi(11) && !h.Spi(26) && h.Usable(26) && !h.Usable(37) && !h.Usable(38) && !h.Usable(40));
        bool apart = true;
        for (int i = 0; i < g_board->pwmCount; i++) { const int pin = g_board->pwm[i].pin; apart &= h.Usable(pin) && PwmIndex(pin) == i; }
        Check("ODROID-M2: PWM pins are GPIOs and no bus", apart);
    }
    CheckMap(25);
    printf("%s\n", failures ? "FAILED" : "all passed");
    return failures != 0;
}
