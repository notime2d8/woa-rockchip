/* The driver's arithmetic and order of writes against a simulated channel:
 *   cc -Wall -Wextra -o /tmp/t hosttest/test.c && /tmp/t
 * SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <stdio.h>
#include <math.h>
struct Chan { unsigned reg[4], livePeriod, liveDuty; int stall, torn, writes, out, pulses; };
static unsigned Rd(void *c, unsigned o) { return ((struct Chan *)c)->reg[o / 4]; }
static void Wr(void *c, unsigned o, unsigned v)
{
    struct Chan *h = c; unsigned was = h->reg[3];
    h->reg[o / 4] = v; h->writes++;
    /* As measured on the RK3588: the output follows the polarity bits when the channel is enabled
       or being stopped; a channel that is stopped already ignores them. */
    if (o == 0xC && (v & 1)) { const int rest = v >> 4 & 1, now = h->reg[2] ? !rest : rest; h->pulses += now != rest; h->out = now; }
    else if (o == 0xC && (was & 1)) h->out = v >> 4 & 1;
    int running = was & 1, locked = was & 0x40;
    if (o != 0xC && running && !locked) h->torn++;                    /* a running wave would see half a change */
    if (o == 0xC && locked && !(v & 0x40) && !h->stall) h->torn++;    /* unlocked before the lock took hold */
    if (o == 0xC && (v & 0x40)) h->stall = 0;
    if (o == 0xC && (v & 1) && !(v & 0x40)) { h->livePeriod = h->reg[1]; h->liveDuty = h->reg[2]; }
}
static struct Chan ch;
#define PWM_RD(c, o) Rd(c, o)
#define PWM_WR(c, o, v) Wr(c, o, v)
#define PWM_STALL_US(us) (ch.stall += (us))
#include "../pwm_hw.h"
static int bad;
static void T(int ok, const char *what) { printf("%s  %s\n", ok ? "PASS" : "FAIL", what); bad += !ok; }
int main(void)
{
    const unsigned rates[] = { 24000, 49500, 50000, 99000, 100000 };
    int period = 1, duty = 1, ends = 1, mono = 1, idem = 1;
    for (int r = 0; r < 5; r++)
        for (double hz = 0.1; hz <= 1.0000001e6; hz *= 1.037) {
            unsigned long long ps = (unsigned long long)(1e12 / hz);
            if (ps < PWM_MIN_PERIOD_PS) ps = PWM_MIN_PERIOD_PS;
            if (ps > PWM_MAX_PERIOD_PS) ps = PWM_MAX_PERIOD_PS;
            const unsigned c = PwmPeriodCycles(ps, rates[r]);
            const long double exact = (long double)ps * rates[r] / 1e9L;
            period &= fabsl(c - exact) <= 0.5000001L && c >= 24;
            const unsigned long long back = PwmCyclesToPs(c, rates[r]);
            period &= fabsl((long double)back - (long double)c * 1e9L / rates[r]) <= 0.51L;
            idem &= back < PWM_MIN_PERIOD_PS || PwmPeriodCycles(back, rates[r]) == c;
            ends &= PwmDutyCycles(0, c) == 0 && PwmDutyCycles(~0ull, c) == c;
            unsigned last = 0;
            for (int p = 0; p <= 1000; p++) {
                const unsigned long long pct = p == 1000 ? ~0ull : (unsigned long long)(18446744073709551616.0L * p / 1000);
                const unsigned d = PwmDutyCycles(pct, c);
                duty &= fabsl(d - (long double)c * p / 1000) <= 0.76L && d <= c;
                mono &= d >= last; last = d;
            }
        }
    T(period, "periods from 0.1 Hz to 1 MHz: nearest cycle at five clocks, no overflow");
    T(idem, "the period the driver reports can be set again");
    T(duty, "duty: within a cycle, never more than the period");
    T(ends, "0 % is no cycle, 100 % is all of them");
    T(mono, "more duty never gives less");

    PWM_WAVE w = { 20000000000ull, ~0ull / 4, 0 };                    /* 50 Hz, 25 % */
    PwmHwPrepare(&ch, &w, 24000);
    T(!(ch.reg[3] & 1) && ch.reg[3] == 0x0A && ch.reg[1] == 480000 && ch.reg[2] == 120000, "prepared: 50 Hz, 25 %, not running, rests low");
    PwmHwEnable(&ch, &w);
    T(ch.reg[3] == 0x0B && ch.livePeriod == 480000 && ch.liveDuty == 120000 && !ch.torn, "enabled: high first");
    w.PeriodPs = 1000000000ull; w.Percentage = ~0ull / 2;
    PwmHwUpdate(&ch, &w, 24000);
    T(ch.livePeriod == 24000 && ch.liveDuty == 12000 && !ch.torn && ch.reg[3] == 0x0B, "changed while running: locked, waited, both at once");
    PwmHwDisable(&ch, &w);
    T(ch.reg[3] == 0x0A, "stopped: rests low");
    w.ActiveLow = 1; PwmHwPrepare(&ch, &w, 24000); PwmHwEnable(&ch, &w);
    T(ch.reg[3] == 0x13, "active low: low first"); PwmHwDisable(&ch, &w);
    T(ch.reg[3] == 0x12 && ch.out == 1, "active low, stopped: rests high");
    ch.pulses = 0; w.ActiveLow = 0; PwmHwRest(&ch, &w);
    T(ch.out == 0 && !(ch.reg[3] & 1) && !ch.pulses, "polarity changed while stopped: rests low, no pulse");
    w.ActiveLow = 1; PwmHwRest(&ch, &w);
    T(ch.out == 1 && !(ch.reg[3] & 1) && !ch.pulses, "and back: rests high, no pulse");
    w.ActiveLow = 0; PwmHwPrepare(&ch, &w, 24000);
    T(ch.out == 0 && !ch.pulses && ch.reg[1] == 24000 && ch.reg[2] == 12000, "prepared after an inverted program: rests low before the pin is switched");
    printf("%s\n", bad ? "FAILED" : "all passed");
    return bad != 0;
}
