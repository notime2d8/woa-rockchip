/* SPDX-License-Identifier: BSD-3-Clause
 * rk3588_cppc.c on the PC, with its heat limit: simulated timer, sensors,
 * regulators and clocks. After every clock or supply write each cluster must
 * build_cppc.c is made from rk3588_cppc.c by run.sh.
 * have the voltage its rate needs, and no write may be outside the lock. */
#include <stdio.h>
#include <stdlib.h>
#include "build_cppc.c"
uint8_t share[0x2000] __attribute__((aligned(4096)));
uint64_t cnt = 24000000;
int locked, checks, failures, dead_rail, poll_on;
static uint32_t mhz[3], uv[3] = { 950000, 1000000, 1000000 }, code[7], mbox[64], sel[2] = { 0x80, 0x80 };
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("line %d: %s\n", __LINE__, #c); } } while (0)
void spin_lock(int *l) { (void)l; CHECK(!locked); locked = 1; }
void spin_unlock(int *l) { (void)l; CHECK(locked); locked = 0; }
void udelay(uint32_t us) { cnt += us * 24ull; }
static uint32_t need(int d)
{ const struct cppc_opp *o = d ? cpub_opps : cpul_opps; uint32_t n = d ? 7 : 5; for (uint32_t i = 0; i < n; i++) if (o[i].mhz >= mhz[d]) return o[i].uv; return 9999999; }
static void safe(void) { CHECK(locked); for (int d = 0; d < 3; d++) { checks++; if (mhz[d] && uv[d] < need(d)) { failures++; printf("unsafe: domain %d %u MHz at %u uV\n", d, mhz[d], uv[d]); } } }
uint32_t mmio_read_32(uintptr_t a)
{
    if (a >= (uintptr_t)share && a < (uintptr_t)share + sizeof share) return *(uint32_t *)a;
    if (a >= 0xfec0002cu && a < 0xfec00048u) return code[(a - 0xfec0002cu) / 4];
    if (a >= MAILBOX0_BASE && a < MAILBOX0_BASE + 0x100) return mbox[(a - MAILBOX0_BASE) / 4];
    if (a >= NSTIMER0_BASE && a < NSTIMER0_BASE + 0x20) return 0;
    printf("bad read %lx\n", (unsigned long)a); exit(2);
}
void mmio_write_32(uintptr_t a, uint32_t v)
{
    if (a >= (uintptr_t)share && a < (uintptr_t)share + sizeof share) *(uint32_t *)a = v;
    else if (a >= MAILBOX0_BASE && a < MAILBOX0_BASE + 0x100) mbox[(a - MAILBOX0_BASE) / 4] = v;
    else if (a >= NSTIMER0_BASE && a < NSTIMER0_BASE + 0x20) { if (a == NSTIMER0_BASE + 0x10) poll_on = v != 0; }
    else { printf("bad write %lx\n", (unsigned long)a); exit(2); }
}
int rk3588_board_rk806_set_voltage(uint32_t id, uint32_t v) { (void)id; if (dead_rail) return -19; uv[0] = v; safe(); return 0; }
int rk_i2c_read_reg(uintptr_t b, uint8_t a, uint8_t r, uint8_t *v)
{ (void)b; if (dead_rail) return -19; *v = r == RK860X_ID1 ? 10 : sel[a & 1]; return 0; }
int rk_i2c_write_reg(uintptr_t b, uint8_t a, uint8_t r, uint8_t v)
{ (void)b; (void)r; if (dead_rail) return -19; sel[a & 1] = v; uv[1 + (a & 1)] = 500000 + v * 6250; safe(); return 0; }
static int set_rate(rk_scmi_clock_t *c, unsigned long r) { mhz[c->id] = (uint32_t)(r / MHZ); safe(); return 0; }
static unsigned long get_rate(rk_scmi_clock_t *c) { return mhz[c->id] * MHZ; }
static const struct rk_ops ops = { set_rate, get_rate };
static rk_scmi_clock_t clks[3] = { { &ops, 0 }, { &ops, 1 }, { &ops, 2 } };
rk_scmi_clock_t *rockchip_scmi_get_clock(int a, uint32_t id) { (void)a; return &clks[id]; }

static uint32_t c2code(int c) { return c <= 25 ? 215 + (uint32_t)(c + 40) * 70 / 65 : c <= 85 ? 286 + (uint32_t)(c - 25) * 65 / 60 : 351 + (uint32_t)(c - 85) * 45 / 40; }
static void temp(int l, int b0, int b1) { code[0] = code[4] = code[5] = code[6] = c2code(124); code[3] = c2code(l); code[1] = c2code(b0); code[2] = c2code(b1); }
static void run(int ms) { for (int i = 0; i < ms / 2; i++) { cnt += 48000; rk3588_cppc_poll_tick(); } }
static void ask(uint32_t l, uint32_t b0, uint32_t b1)
{
    mmio_write_32(DOM_BLOCK(0), l); mmio_write_32(DOM_BLOCK(1), b0); mmio_write_32(DOM_BLOCK(2), b1);
    mmio_write_16(CPPC_PCC_BASE + PCC_HDR_STATUS, 0); mmio_write_16(CPPC_PCC_BASE + PCC_HDR_COMMAND, PCC_CMD_WRITE); run(2);
    CHECK(mmio_read_16(CPPC_PCC_BASE + PCC_HDR_STATUS) & 1);
}
#define IS(l, b0, b1) CHECK(mhz[0] == (l) && mhz[1] == (b0) && mhz[2] == (b1))
int main(void)
{
    uint64_t x, y, z; uint32_t l, b, t; int32_t mc;
    for (int c = 41; c < 124; c++) { CHECK(cpu_heat_mc(c2code(c), &mc) && abs(mc - c * 1000) < 1900); }
    CHECK(!cpu_heat_mc(0, &mc) && !cpu_heat_mc(214, &mc) && cpu_heat_mc(396, &mc) && mc == 125000);
    CHECK(rk3588_cpu_heat_get(&l, &b, &t) == RK_SIP_E_NOT_SUPPORTED);
    mhz[0] = 1800; mhz[1] = mhz[2] = 2256; temp(50, 50, 50);
    CHECK(rk3588_cppc_enable(0x40, 0x41, 0, &x, &y, &z) == 0 && poll_on);
    run(20000); IS(1800, 2256, 2256);                                       /* cool: nothing touched before the OS asks */
    ask(1800, 2400, 2400); IS(1800, 2400, 2400);
    temp(80, 84, 82); run(20000); IS(1800, 2400, 2400);                     /* warm is not hot; other sensors at 124 C do not count */
    temp(50, 87, 50); run(502); IS(1800, 2208, 2400);                       /* only the hot cluster, at once */
    run(1000); IS(1800, 2016, 2400); run(1000); IS(1800, 1800, 2400);       /* a step a second */
    CHECK(rk3588_cpu_heat_get(&l, &b, &t) == 0 && l == 1800 && b == 1800 && t == 85);
    ask(1008, 1200, 1200); IS(1008, 1200, 1200);                            /* the OS may still go slower */
    mmio_write_32(DOM_BLOCK(1) + 4, 0); ask(1800, 2400, 2400);
    CHECK(mhz[0] == 1800 && mhz[1] <= 1800 && mhz[2] == 2400 && (mmio_read_32(DOM_BLOCK(1) + 4) & 1));   /* but not faster, and is told */
    run(20000); IS(1800, 1200, 2400);                                       /* all the way down while it stays hot */
    temp(50, 81, 50); run(20000); IS(1800, 1200, 2400);                     /* cooler, not yet cool */
    temp(50, 70, 50); run(4000); IS(1800, 1200, 2400); run(1100); IS(1800, 1416, 2400);
    run(30000); IS(1800, 2400, 2400);                                       /* and back */
    temp(97, 97, 97); run(502); IS(1008, 1200, 1200);                       /* far too hot: the slowest at once */
    temp(50, 50, 50); run(40000); IS(1800, 2400, 2400);
    { uint64_t r0, d0, r1, d1; ask(1800, 2400, 2400); memcpy(&r0, (void *)(DOM_BLOCK(1) + 8), 8); memcpy(&d0, (void *)(DOM_BLOCK(1) + 16), 8);
      temp(50, 97, 50); run(20000); ask(1800, 2400, 2400); memcpy(&r1, (void *)(DOM_BLOCK(1) + 8), 8); memcpy(&d1, (void *)(DOM_BLOCK(1) + 16), 8);
      double f = 2400.0 * (double)(d1 - d0) / (double)(r1 - r0); CHECK(f > 1200 && f < 1240); }           /* the OS sees the real speed */
    temp(50, 50, 50); run(40000);
    code[1] = 0; run(4900); IS(1800, 2400, 2400); run(700); IS(1800, 1608, 2400);                          /* a dead sensor */
    temp(50, 50, 50); run(20000); IS(1800, 2400, 2400);
    CHECK(rk3588_cpu_heat_trip(86) != 0 && rk3588_cpu_heat_trip(29) != 0 && rk3588_cpu_heat_trip(45) == 0);  /* only lower */
    run(10000); IS(1008, 1200, 1200);
    CHECK(rk3588_cpu_heat_trip(85) == 0); run(40000); IS(1800, 2400, 2400);
    dead_rail = 1; temp(90, 90, 90); run(20000); IS(1008, 1200, 1200);      /* no regulator answers: the clock alone still goes down */
    for (int i = 0; i < 20000; i++) {                                       /* anything at all, with the rails back */
        dead_rail = 0; temp(20 + rand() % 90, 20 + rand() % 90, 20 + rand() % 90); if (!(rand() % 9)) code[1 + rand() % 3] = (uint32_t)rand() % 512;
        ask((uint32_t)rand() % 2600, (uint32_t)rand() % 2600, (uint32_t)rand() % 2600); run(rand() % 700);
        for (int d = 0; d < 3; d++) CHECK(mhz[d] <= dom_cap(&domains[d])->mhz);
    }
    printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
