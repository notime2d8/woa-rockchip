/* SPDX-License-Identifier: BSD-3-Clause
 * rk3588_perf.c on the PC: simulated CRU, GRF and PMIC. After every single
 * register or supply write the clock must be within what the supply allows. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "stubs.h"
#include "rk3588_perf.h"

uint32_t R158 = (1u << 5) | 1, R73 = (1u << 7) | (1u << 2), R74, REPAIR = 7;
uint32_t gpu_uv = 750000, mem_uv = 750000, G[11] = { [9] = 0x140c, 0x0c };	/* GPU GRF */
int chip = 970, dead;	/* the ring at its shortest and 800 mV, MHz: this chip */
uint32_t N[7] = { 0x0c, 0x0c, 0x0c }, NS, R29 = 0xffff, npu_supply = 850000;	/* NPU GRF, its gates */
int gstuck, nchip = 1121, ndead, nstuck, nlazy, nload;	/* the NPU's ring at its shortest; margin registers that do not take a write */
int fail_supply, checks, failures, supply_writes, two_rails;
uint32_t TS = 303;	/* the GPU's temperature: 41 C */
int level = 2;		/* and how fast this chip is, by the vendor's limits */

#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("line %d: %s\n", __LINE__, #c); } } while (0)

static uint32_t need_uv(uint32_t mhz)
{ return mhz <= 600 ? 675000 : mhz <= 700 ? 700000 : mhz <= 800 ? 750000 : mhz <= 900 ? 800000 : mhz <= 1000 ? 850000 : 9999999; }
/* the GPU's: less on a faster chip, but 700 mV at least. Its 750 MHz counts as the vendor's 800; the ring needs no more than its own length. */
static uint32_t opp_uv(uint32_t mhz)
{ uint32_t uv = need_uv(mhz <= 600 ? 800 : mhz) - level * 12500; return uv < 700000 ? 700000 : uv; }
static uint32_t gpu_mhz(void);
static uint32_t gpu_need(void)
{ if (R158 >> 14 & 1) return (G[1] & 63) < 12 ? 9999999 : 675000; return gpu_mhz() <= 600 ? 675000 : gpu_mhz() <= 750 ? opp_uv(800) : 9999999; }
/* as measured on the Nova: 970 at 800 mV, 865 at 750, less with every step of length */
static uint32_t ring(void)
{ uint32_t l = G[1] & 63; if (dead || (G[0] & 3) != 3 || !l) return 0; return (uint32_t)(chip * (1 + ((int)gpu_uv - 800000) * 2.2e-6) * 17 / (l + 5)); }
static uint32_t rate(uint32_t sel, int mux, int div)
{ uint32_t m = sel >> mux & 7, d = (sel >> div & 31) + 1; return (m == 0 ? 1188 : m == 1 ? 1500 : 99999) / d; }
static uint32_t gpu_mhz(void) { return R158 >> 14 & 1 ? ring() : rate(R158, 5, 0); }
static uint32_t nring(void)
{ uint32_t l = N[4] & 63; if (ndead || (N[3] & 3) != 3 || !l) return 0; return (uint32_t)(nchip * 17 / (l + 5)); }
/* the count follows 1000 us after a change; until then it is the last one, or with nlazy == 2 nothing */
uint32_t now_us, nchanged, nshown;
static uint32_t ncount(void)
{ if (now_us - nchanged >= 1000) nshown = nring(); else if (nlazy == 2) return 0; return nshown + ((R74 & 1) ? nload : 0); }
static uint32_t npu_mhz(void) { return R74 & 1 ? nring() : rate(R73, 7, 2); }
static uint32_t margin(uint32_t uv) { return uv >= 765000 ? 2 : 3; }
static void safe(int line)
{
    uint32_t gm = margin(two_rails && mem_uv < gpu_uv ? mem_uv : gpu_uv), a = G[9] >> 2 & 7, b = G[10] >> 2 & 7;
    checks++;
    if (a < gm || b < gm || (gpu_mhz() > 750 && (a != gm || b != gm)) || gpu_need() > gpu_uv || (two_rails && gpu_need() > mem_uv) || need_uv(npu_mhz()) > npu_supply ||
        ((R74 & 1) && ((N[0] & N[1] & N[2]) >> 2 & 7) != margin(npu_supply))) {
        failures++; printf("line %d: unsafe: GPU %u MHz at %u/%u uV, margins %u %u, NPU %u MHz\n", line, gpu_mhz(), gpu_uv, mem_uv, a, b, npu_mhz());
    }
}
static uint32_t *reg(uintptr_t a)
{
    if (a == CRU_BASE + CRU_CLKSEL_CON(158)) return &R158;
    if (a == CRU_BASE + CRU_CLKSEL_CON(73)) return &R73;
    if (a == CRU_BASE + CRU_CLKSEL_CON(74)) return &R74;
    if (a == 0xfd8d8290u) return &REPAIR;
    if (a == 0xfec00040u) return &TS;
    if (a >= GPUGRF_BASE && a < GPUGRF_BASE + 0x10u) return &G[(a - GPUGRF_BASE) / 4];
    if (a == GPUGRF_BASE + 0x24u || a == GPUGRF_BASE + 0x28u) return &G[(a - GPUGRF_BASE) / 4];
    if (a == GPUGRF_BASE + 0x18u) { G[6] = ring(); return &G[6]; }
    if (a == CRU_BASE + 0x800u + 29 * 4) return &R29;
    if (a >= NPUGRF_BASE && a < NPUGRF_BASE + 0x54u) {
        if (!(REPAIR & 4) || (R29 & 0x2010)) { printf("the NPU's registers without power or clock\n"); exit(2); }
        if (a == NPUGRF_BASE + 0x50u) { NS = ncount(); return &NS; }
        if (a < NPUGRF_BASE + 0x1cu) return &N[(a - NPUGRF_BASE) / 4];
    }
    printf("bad address %lx\n", (unsigned long)a); exit(2);
}
uint32_t mmio_read_32(uintptr_t a) { return *reg(a); }
void mmio_write_32(uintptr_t a, uint32_t v)
{ uint32_t *r = reg(a), m = v >> 16; if (r == &TS) { printf("the temperature is only read\n"); exit(2); } if (a >= NPUGRF_BASE && a < NPUGRF_BASE + 0xcu) { if (!nstuck) *r = v; safe(__LINE__); return; } if (a == GPUGRF_BASE + 0x24u || a == GPUGRF_BASE + 0x28u) { if (!gstuck) *r = v; safe(__LINE__); return; } if (a == GPUGRF_BASE + 8u || a == NPUGRF_BASE + 0x14u) { *r = v; return; } *r = (*r & ~m) | (v & m); if (a >= NPUGRF_BASE && a < NPUGRF_BASE + 0x1cu) nchanged = now_us; safe(__LINE__); }
void udelay(uint32_t us) { now_us += us; }
int rk3588_board_rk806_set_voltage(uint32_t id, uint32_t uv)
{
    if (fail_supply) return -5;
    supply_writes++;
    if (id == 0) gpu_uv = uv; else if (id == 4) mem_uv = uv; else { printf("bad rail\n"); exit(2); }
    safe(__LINE__); return 0;
}
/* What the vendor kernel says of a chip whose ring counts this at 750 mV */
static int vendor(int mhz, int c)
{
    static const int from[] = { 816, 836, 861, 886, 911 };
    int l = 0;
    mhz += (c - 25) * -135 / 1000;
    while (l < 5 && mhz >= from[l]) l++;
    return l;
}
/* One chip from its start: its supplies are the vendor's or a step more, its rates near what was asked */
static int one_chip(int mhz, uint32_t code, int c)
{
    static const uint32_t at[] = { 300, 800, 900, 1000, 750, 600 };
    uint32_t s, n, uv;
    int found, cold = c < 15;
    chip = (int)(mhz / 0.89 + 0.5); TS = code;
    G[0] = 3; G[1] = 12; level = vendor((int)ring(), c); G[0] = G[1] = 0;
    CHECK(rk3588_perf_enable(0, 0xffffffff, 750000, 800000) == 0 && rk3588_perf_set(0, 300) == 0 && gpu_mhz() == 297);
    CHECK(rk3588_perf_set(0, 1000) == 0);
    found = (850000 - gpu_uv) / 12500;
    CHECK(found == level || found == level - 1);
    if (found != level) CHECK(vendor((int)(chip * 0.89) - 12, c) < level);	/* only near a limit */
    level = found;
    for (int i = 0; i < 6; i++) {
        uint32_t want = opp_uv(at[i]);
        CHECK(rk3588_perf_set(0, at[i]) == 0 && gpu_uv == (cold && want < 750000 ? 750000 : want));
        CHECK(rk3588_perf_get(0, &s, &n, &uv) == 0 && s == at[i] && uv == gpu_uv && n <= at[i] + at[i] / 20);
        if (at[i] > 750 && level > 0) CHECK(n + at[i] / 25 >= at[i]);
        if (at[i] <= 750) CHECK(n + 6 >= at[i] && n <= at[i]);
    }
    return failures != 0;
}
static void levels(void)
{
    static const struct { uint32_t code; int c; } T[] = { { 268, 9 }, { 280, 20 }, { 303, 41 }, { 340, 75 }, { 0, 25 }, { 511, 125 } };
    int seen = 0;
    for (int mhz = 700; mhz <= 1040; mhz++) for (int i = 0; i < 6; i++) {
        int st; pid_t p; fflush(stdout);
        if ((p = fork()) == 0) { checks = failures = 0; one_chip(mhz, T[i].code, T[i].c); _exit(failures ? 1 : 0); }
        waitpid(p, &st, 0); CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0); seen |= 1 << vendor(mhz, T[i].c);
    }
    CHECK(seen == 63);
}
int main(int argc, char **argv)
{
    static const uint32_t ok[] = { 300, 400, 600, 750, 800, 900, 1000 };
    uint32_t s, n, uv;
    if (argc == 1) levels();
    two_rails = argc > 1; if (argc > 1) npu_supply = (uint32_t)atoi(argv[1]) * 1000; nlazy = argc > 2 ? 2 : 1;
    CHECK(rk3588_perf_set(0, 750) == RK_SIP_E_NOT_SUPPORTED);
    CHECK(rk3588_perf_get(0, &s, &n, &uv) == RK_SIP_E_NOT_SUPPORTED);
    CHECK(rk3588_perf_enable(0x10, 0xffffffff, 750000, 800000) == RK_SIP_E_INVALID_PARAM);  /* an LDO */
    CHECK(rk3588_perf_enable(0x100, 0xffffffff, 750000, 800000) == RK_SIP_E_INVALID_PARAM); /* the second PMIC */
    CHECK(rk3588_perf_enable(10, 0xffffffff, 750000, 800000) == RK_SIP_E_INVALID_PARAM);
    CHECK(rk3588_perf_enable(0, 0xffffffff, 900000, 800000) == RK_SIP_E_INVALID_PARAM);
    CHECK(rk3588_perf_enable(0, two_rails ? 4 : 0xffffffff, 750000, npu_supply) == 0);
    CHECK(rk3588_perf_enable(1, 0xffffffff, 750000, 800000) == RK_SIP_E_INVALID_PARAM);     /* only once */
    CHECK(rk3588_perf_get(0, &s, &n, &uv) == 0 && s == 0 && n == 750 && uv == 750000);
    CHECK(rk3588_perf_get(1, &s, &n, &uv) == 0 && s == 0 && n == 750 && uv == npu_supply);
    CHECK(rk3588_perf_set(2, 750) == RK_SIP_E_NOT_SUPPORTED);
    for (uint32_t m = 0; m < 2000; m++) {
        int offered = 0;
        for (int i = 0; i < 7; i++) offered |= ok[i] == m;
        if (!offered) { CHECK(rk3588_perf_set(0, m) == RK_SIP_E_INVALID_PARAM); CHECK(rk3588_perf_set(1, m) == RK_SIP_E_INVALID_PARAM); }
    }
    CHECK(supply_writes == 0);
    /* every rate to every rate, on both, with the graphics driver's own 750 MHz in between now and then */
    CHECK(rk3588_perf_get(0 | RK3588_PERF_FASTEST, &s, &n, &uv) == 0 && s == 1000 && rk3588_perf_get(1 | RK3588_PERF_FASTEST, &s, &n, &uv) == 0 && s == 1000);
    CHECK(rk3588_perf_get(2 | RK3588_PERF_FASTEST, &s, &n, &uv) == RK_SIP_E_NOT_SUPPORTED && rk3588_perf_set(0 | RK3588_PERF_FASTEST, 300) == RK_SIP_E_NOT_SUPPORTED);
    for (int i = 0; i < 7; i++) for (int j = 0; j < 7; j++) {	/* the NPU */
        int a = need_uv(ok[i]) <= npu_supply, b = need_uv(ok[j]) <= npu_supply; uint32_t t;
        CHECK((rk3588_perf_set(1, ok[i]) == 0) == a); t = now_us; CHECK((rk3588_perf_set(1, ok[j]) == 0) == b);
        if (!b) continue;
        CHECK(now_us - t < 40000);
        CHECK(rk3588_perf_get(1, &s, &n, &uv) == 0 && s == ok[j] && n <= ok[j] && n + (ok[j] > 750 ? 75 : 6) >= ok[j] && uv == npu_supply && (R74 & 1) == (ok[j] > 750));
    }
    for (int i = 0; i < 7; i++) for (int j = 0; j < 7; j++) for (int own = 0; own < 3; own++) {
        CHECK(rk3588_perf_set(0, ok[i]) == 0);
        if (own) { /* maliwddm at start: divider, mux, off the PVTPLL; then its 85 C drop */
            mmio_write_32(CRU_BASE + CRU_CLKSEL_CON(158), (0x1fu << 16) | 1);
            mmio_write_32(CRU_BASE + CRU_CLKSEL_CON(158), (0xe0u << 16) | (1 << 5));
            mmio_write_32(CRU_BASE + CRU_CLKSEL_CON(158), 1u << 30);
            if (own == 2) mmio_write_32(CRU_BASE + CRU_CLKSEL_CON(158), (0xffu << 16) | 1);
        }
        CHECK(rk3588_perf_set(0, ok[j]) == 0);
        CHECK(gpu_uv == opp_uv(ok[j]) && (!two_rails || mem_uv == gpu_uv) && (G[9] >> 2 & 7) == margin(gpu_uv) && (G[10] >> 2 & 7) == margin(gpu_uv) && G[9] >> 5 == 0x140c >> 5);
        CHECK(rk3588_perf_get(0, &s, &n, &uv) == 0 && s == ok[j] && n <= ok[j] + (ok[j] > 750 ? 25 : 0) && n + (ok[j] > 750 ? 0 : 6) >= ok[j] && uv == gpu_uv);
    }
    /* the supply refuses: the clock must not go up */
    CHECK(rk3588_perf_set(0, 750) == 0); fail_supply = 1;
    CHECK(rk3588_perf_set(0, 900) != 0 && gpu_mhz() == 594 && gpu_uv == 725000); fail_supply = 0;
    CHECK(rk3588_perf_get(0, &s, &n, &uv) == 0 && s == 600 && uv == 725000);
    /* slower and faster chips; a ring that does not run */
    for (chip = 700; chip <= 2000; chip += 7) for (uint32_t m = 800; m <= 1000; m += 100) {
        CHECK(rk3588_perf_set(0, m) == 0 && gpu_mhz() <= m + m / 20 && (R158 >> 14 & 1));
        CHECK((G[1] & 63) == 12 || gpu_mhz() + 75 >= m);
    }
    for (nchip = 600; nchip <= 2000; nchip += 7) for (uint32_t m = 800; m <= 1000 && need_uv(m) <= npu_supply; m += 100) {
        CHECK(rk3588_perf_set(1, m) == 0 && npu_mhz() + 8 <= m && (R74 & 1));
        CHECK((N[4] & 63) == 12 || npu_mhz() + 75 >= m);
    }
    nchip = 1121; nload = 40;	/* faster once the NPU is on it: it must go back */
    CHECK(rk3588_perf_set(1, 800) != 0 && !(R74 & 1) && npu_mhz() == 594); nload = 0;
    ndead = 1; R74 &= ~1u;
    now_us += 2000; (void)ncount(); CHECK(rk3588_perf_set(1, 800) != 0 && npu_mhz() == 594 && !(R74 & 1)); ndead = 0;
    CHECK(rk3588_perf_get(1, &s, &n, &uv) == 0 && s == 600 && n == 594);
    N[1] = 0; nstuck = 1; CHECK(rk3588_perf_set(1, 800) != 0 && !(R74 & 1)); nstuck = 0;
    CHECK(rk3588_perf_set(1, 800) == 0 && (R74 & 1) && rk3588_perf_set(1, 300) == 0 && npu_mhz() == 297);
    chip = 970; CHECK(rk3588_perf_set(0, 300) == 0); gstuck = 1;	/* a margin that does not take: no ring, but the PLL's rates */
    CHECK(rk3588_perf_set(0, 1000) != 0 && !(R158 >> 14 & 1) && gpu_mhz() == 594 && rk3588_perf_set(0, 750) == 0 && gpu_mhz() == 750); gstuck = 0;
    CHECK(rk3588_perf_set(0, 1000) == 0 && gpu_mhz() > 900 && gpu_uv == 825000);
    dead = 1; R158 &= ~(1u << 14);
    CHECK(rk3588_perf_set(0, 900) != 0 && gpu_mhz() == 594); dead = 0;
    CHECK(rk3588_perf_set(0, 300) == 0 && gpu_mhz() == 297 && gpu_uv == 725000);
    /* the supply ended lower than said; a second call cannot raise it again */
    if (npu_supply > 800000) {
        npu_supply = 800000; CHECK(rk3588_perf_enable(~0u, ~0u, ~0u, 800000) == 0);
        CHECK(rk3588_perf_set(1, 1000) == RK_SIP_E_INVALID_PARAM && rk3588_perf_set(1, 900) == 0);
        CHECK(rk3588_perf_enable(~0u, ~0u, ~0u, 850000) == 0 && rk3588_perf_set(1, 1000) == RK_SIP_E_INVALID_PARAM);
        CHECK(rk3588_perf_get(1, &s, &n, &uv) == 0 && uv == 800000 && rk3588_perf_get(0, &s, &n, &uv) == 0 && uv == gpu_uv);
    }
    CHECK(rk3588_perf_set(1, 300) == 0);
    /* no power: nothing is touched */
    REPAIR = 0; n = R158; s = R73;
    CHECK(rk3588_perf_set(0, 300) != 0 && rk3588_perf_set(1, 300) != 0 && R158 == n && R73 == s);
    CHECK(rk3588_perf_enable(~0u, ~0u, ~0u, 0) == 0 && rk3588_perf_set(1, 300) == RK_SIP_E_NOT_SUPPORTED);
    printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
