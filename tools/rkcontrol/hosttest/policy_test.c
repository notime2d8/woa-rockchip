/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <stdio.h>
#define __inline inline
#include "../../../drivers/power/rkclock/clock_policy.h"
static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("line %d: %s\n", __LINE__, #c); } } while (0)
int main(void)
{
    CP_HEAT h; int mc;
    for (unsigned m = 0; m < 1200; m++) {
        int is = m == 0 || m == 300 || m == 400 || m == 600 || m == 750 || m == 800 || m == 900 || m == 1000;
        CHECK(CpAllowed(1, m, 1) == is && CpAllowed(1, m, 0) == (is && m <= 900) && CpAllowed(0, m, 2) == is && CpAllowed(0, m, 0) == (is && m <= 800));
        CHECK(CpAllowed(1, m, 2) == (is && m <= 900) && CpAllowed(0, m, 1) == (is && m <= 800) && CpAllowed(1, m, 3) == is && CpAllowed(0, m, 3) == is);
    }
    for (unsigned w = 0; w < 8; w++) for (int hi = 0; hi < 2; hi++) for (int m = 0; m < 4; m++) {
        static const unsigned all[] = { 0, 300, 400, 600, 750, 800, 900, 1000 }, top[] = { 750, 800, 900, 1000 };
        if (!CpAllowed(1, all[w], hi)) continue;
        unsigned s = CpGpuGoal(CP_POWERSAVE, all[w], hi, top[m]), b = CpGpuGoal(CP_BALANCED, all[w], hi, top[m]), p = CpGpuGoal(CP_PERFORMANCE, all[w], hi, top[m]);
        CHECK(s == (all[w] == 300 ? 300u : 400u)); CHECK(b == (all[w] && all[w] < top[m] ? all[w] : !all[w] && top[m] > 900 ? 900 : top[m]));
        CHECK(p == (all[w] || !hi ? b : top[m]));
        CHECK(CpAllowed(1, s, hi) && CpAllowed(1, b, hi) && CpAllowed(1, p, hi) && p <= top[m]);
    }
    CHECK(CpGpuGoal(CP_BALANCED, 0, 3, 1000) == 900 && CpGpuGoal(CP_PERFORMANCE, 0, 2, 1000) == 900 && CpGpuGoal(CP_PERFORMANCE, 0, 3, 900) == 900 && CpGpuGoal(CP_PERFORMANCE, 0, 3, 1000) == 1000);
    CHECK(CpGpuGoal(CP_PERFORMANCE, 0, 3, CP_PLL_MAX) == 750 && CpGpuGoal(CP_BALANCED, 0, 0, CP_PLL_MAX) == 750 && CpGpuGoal(CP_POWERSAVE, 0, 0, CP_PLL_MAX) == 400);
    CHECK(CpLimit(1, 0) == 900 && CpLimit(1, 2) == 900 && CpLimit(1, 1) == 1000 && CpLimit(0, 0) == 800 && CpLimit(0, 1) == 800 && CpLimit(0, 2) == 1000);
    /* cool: always what was asked for */
    for (int i = 0; i < 6; i++) { CpHeatReset(&h); for (int t = 0; t < 50; t++) CHECK(CpHeatStep(&h, CpRates[i], 1, 60000) == CpRates[i]); }
    /* 85 C: down one step every two seconds, from the speed it runs at, to the slowest */
    CpHeatReset(&h);
    { unsigned want[] = { 750, 600, 600, 400, 400, 300, 300, 300 }; for (int t = 0; t < 8; t++) CHECK(CpHeatStep(&h, 750, 1, 86000) == want[t]); }
    /* between cool and warm nothing moves; below 78 C one step up every ten seconds */
    for (int t = 0; t < 100; t++) CHECK(CpHeatStep(&h, 750, 1, 80000) == 300);
    for (int t = 1; t <= 30; t++) { unsigned r = CpHeatStep(&h, 750, 1, 70000); CHECK(r == (t < 10 ? 300u : t < 20 ? 400u : t < 30 ? 600u : 750u)); }
    /* the first step starts from the speed it runs at, not from the table's top */
    CpHeatReset(&h); CpHeatStep(&h, 900, 1, 86000); CHECK(CpHeatStep(&h, 900, 1, 86000) == 800);
    CpHeatReset(&h); CpHeatStep(&h, 1000, 1, 86000); CHECK(CpHeatStep(&h, 1000, 1, 86000) == 900);
    /* the GPU's: what the firmware says, 900 when it does not */
    CHECK(CpGpuMax(0) == 900 && CpGpuMax(1000) == 1000 && CpGpuMax(900) == 900 && CpGpuMax(800) == 800 && CpGpuMax(594) == 900 && CpGpuMax(1100) == 900 && CpGpuMax(0xFFFFFFFF) == 900);
    /* the NPU's supply says how fast it may be */
    CHECK(CpNpuMax(0) == 750 && CpNpuMax(800000) == 750 && CpNpuMax(849999) == 750 && CpNpuMax(850000) == 1000);
    /* a ring that stopped, and one that runs as asked */
    CHECK(CpMoved(1000, 0) && CpMoved(800, 0) && CpMoved(1000, 594) && !CpMoved(1000, 992) && CpAsAsked(1000, 992) && !CpAsAsked(1000, 1121) && !CpAsAsked(1000, 0));
    /* 95 C: the slowest at once */
    CpHeatReset(&h); CHECK(CpHeatStep(&h, 900, 1, 95000) == 300);
    /* no temperature: at most 600 after five seconds, back up once it reads again */
    CpHeatReset(&h);
    for (int t = 0; t < 10; t++) CHECK(CpHeatStep(&h, 900, 0, 0) == (t < 5 ? 900u : 600u));
    for (int t = 0; t < 40; t++) CpHeatStep(&h, 900, 1, 50000);
    CHECK(CpHeatStep(&h, 900, 1, 50000) == 900);
    /* a one-second spike does nothing */
    CpHeatReset(&h); CHECK(CpHeatStep(&h, 900, 1, 86000) == 900 && CpHeatStep(&h, 900, 1, 80000) == 900 && CpHeatStep(&h, 900, 1, 86000) == 900);
    CHECK(!CpMoved(750, 750) && !CpMoved(600, 594) && !CpMoved(300, 297) && !CpMoved(400, 396));
    CHECK(CpMoved(300, 750) && CpMoved(900, 750) && CpMoved(900, 594) && !CpMoved(900, 871) && !CpMoved(800, 812) && CpMoved(600, 310));
    CHECK(CpAsAsked(900, 892) && CpAsAsked(600, 594) && CpAsAsked(750, 750) && !CpAsAsked(900, 970) && !CpAsAsked(800, 864) && !CpAsAsked(800, 0));
    CHECK(CpAsAsked(1000, 1018) && CpAsAsked(900, 916) && CpAsAsked(800, 806) && CpAsAsked(1000, 1050) && !CpAsAsked(1000, 1051) && !CpAsAsked(900, 946));
    CHECK(!CpTsadc(0, &mc) && !CpTsadc(512, &mc) && CpTsadc(285, &mc) && mc == 25000 && CpTsadc(350, &mc) && mc == 85000 && CpTsadc(395, &mc) && mc == 125000);
    /* the processor's clock: the ring's count, or 1188 divided as TF-A sets it */
    for (unsigned c = 200; c <= 3000; c++) CHECK(CpBigMhz(2u << 13, c | 0xABCD4000u) == c && CpLittleMhz(0, 2u << 5, c) == c);
    CHECK(!CpBigMhz(2u << 13, 0) && !CpBigMhz(2u << 13, 199) && !CpBigMhz(2u << 13, 3001) && !CpBigMhz(1u << 13, 2000) && !CpLittleMhz(0, 1u << 5, 1500) && !CpBigMhz(3u << 13, 2000));
    CHECK(CpBigMhz(1u << 6 | 1u << 8, 2000) == 594 && CpBigMhz(1u << 6 | 2u << 8, 2000) == 396 && CpBigMhz(0, 2000) == 24 && !CpBigMhz(2u << 6, 2000));
    CHECK(CpLittleMhz(1u << 14, 1, 1800) == 594 && CpLittleMhz(1u << 14, 2u | 2u << 7, 1800) == 396 && CpLittleMhz(0, 0, 1800) == 24 && !CpLittleMhz(2u << 14, 0, 1800));
    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
