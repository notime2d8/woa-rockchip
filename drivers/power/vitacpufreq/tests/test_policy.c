// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for vitacpufreq's policy, voltage math and SCMI framing.
//   cc -std=c11 -Wall -Wextra -I.. test_policy.c ../policy.c && ./a.out
#include <stdio.h>
#include <string.h>
#include "policy.h"

static int failures, checks;
#define CHECK(cond, ...) do { ++checks; if (!(cond)) { ++failures; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void step(const cf_config *cfg, cf_state *st, uint32_t l, uint32_t b, uint32_t temp, uint32_t want[2])
{
    uint32_t load[2] = { l, b }, temps[2] = { temp, temp };
    cf_step(cfg, st, load, temps, want);
    st->idx[0] = want[0];
    st->idx[1] = want[1];
}

int main(void)
{
    // Selector math: 500 mV + 6.25 mV/step, rounding up, never past 159.
    CHECK(cf_vsel_for_uv(700000) == 32, "700 mV -> %u", cf_vsel_for_uv(700000));
    CHECK(cf_vsel_for_uv(750000) == 40, "750 mV -> 0x28 as the firmware reads BUCK5");
    CHECK(cf_vsel_for_uv(712500) == 34, "712.5 mV");
    CHECK(cf_vsel_for_uv(712501) == 35, "rounds up");
    CHECK(cf_vsel_for_uv(950000) == 72, "950 mV");
    CHECK(cf_vsel_for_uv(400000) == 0, "below base");
    CHECK(cf_vsel_for_uv(2000000) == 159, "clamp");
    CHECK(cf_uv_for_vsel(56) == 850000, "0x38 = 850 mV");

    cf_config cfg;
    cf_default_config(&cfg, false);
    cfg.flat_mhz = 0;   // the load rule by itself; the 1.0.0.23 floor has its own block below
    CHECK(cfg.max_idx[CF_LITTLE] == 7 && cfg.max_idx[CF_BIG] == 7, "1800 MHz top by default");
    CHECK(cf_tables[CF_LITTLE].opp[CF_SAFE_IDX].mhz == 1200 && cf_tables[CF_BIG].opp[CF_SAFE_IDX].mhz == 1200, "safe index is 1200 MHz");
    // Every rail the governor can set is at or above 712.5 mV, Android's lowest.
    for (int c = 0; c < 2; ++c) {
        for (uint32_t i = 0; i < cf_tables[c].count; ++i) {
            uint32_t uv = cf_rail_uv(&cfg, c, i);
            CHECK(uv >= 712500 && uv <= CF_RAIL_MAX_UV, "rail %d/%u = %u", c, i, uv);
            CHECK(uv == cf_tables[c].opp[i].uv, "rail is the table voltage for %d/%u", c, i);
        }
    }
    // 1.0.0.5: points above 1800 MHz (A53 2016; A72 2016, 2208), reached only with HighSpeeds.
    CHECK(cf_tables[CF_LITTLE].count == 9 && cf_tables[CF_BIG].count == 10, "tables have 9 and 10 points");
    CHECK(cf_tables[CF_LITTLE].opp[8].mhz == 2016 && cf_tables[CF_LITTLE].opp[8].uv == 875000, "A53 2016 MHz at 875 mV");
    CHECK(cf_tables[CF_BIG].opp[8].mhz == 2016 && cf_tables[CF_BIG].opp[8].uv == 837500, "A72 2016 MHz at 837.5 mV (L5)");
    CHECK(cf_tables[CF_BIG].opp[9].mhz == 2208 && cf_tables[CF_BIG].opp[9].uv == 900000, "A72 2208 MHz at 900 mV (L5)");
    CHECK(cf_idx_for_mhz(CF_LITTLE, 2208) == 8 && cf_idx_for_mhz(CF_BIG, 2208) == 9, "the firmware's Max rates map to the top points");
    for (int c = 0; c < 2; ++c) {
        CHECK(cf_max_idx(c, 0, false) == 7 && cf_max_idx(c, 0, true) == 7, "no value: 1800 MHz, with or without HighSpeeds (%d)", c);
        CHECK(cf_max_idx(c, 2208, false) == 7 && cf_max_idx(c, 2016, false) == 7, "above 1800 without HighSpeeds: 1800 (%d)", c);
        CHECK(cf_max_idx(c, 1416, false) == 5 && cf_max_idx(c, 1416, true) == 5, "a lower value caps either way (%d)", c);
        CHECK(cf_max_idx(c, 2016, true) == 8, "2016 with HighSpeeds (%d)", c);
    }
    CHECK(cf_max_idx(CF_BIG, 2208, true) == 9 && cf_max_idx(CF_LITTLE, 2208, true) == 8, "2208 with HighSpeeds: A72 2208, A53 2016");
    {
        // At the top with HighSpeeds: a jump goes to 2208; warm (85 C) drops to 1800 at once (1.0.0.15).
        cf_config hi;
        cf_state hs = { { 7, 7 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, 0, { 0, 0 }, { 0, 0 }, { 0, 0 } };
        uint32_t busy[2] = { 100, 100 }, w[2], t60[2] = { cf_dk_from_c(60), cf_dk_from_c(60) }, t86[2] = { cf_dk_from_c(86), cf_dk_from_c(86) };
        cf_default_config(&hi, false);
        hi.max_idx[CF_LITTLE] = cf_max_idx(CF_LITTLE, 2016, true);
        hi.max_idx[CF_BIG] = cf_max_idx(CF_BIG, 2208, true);
        cf_step(&hi, &hs, busy, t60, w);
        CHECK(w[CF_LITTLE] == 8 && w[CF_BIG] == 9, "full load with HighSpeeds: 2016/2208 (%u/%u)", w[CF_LITTLE], w[CF_BIG]);
        hs.idx[CF_LITTLE] = 8; hs.idx[CF_BIG] = 9;
        cf_step(&hi, &hs, busy, t86, w);
        CHECK(w[CF_LITTLE] == 7 && w[CF_BIG] == 7, "warm at the top: down to 1800 at once (%u/%u)", w[CF_LITTLE], w[CF_BIG]);
        hs.warm_cap1[0] = hs.warm_cap1[1] = 0; hs.warm_ticks[0] = hs.warm_ticks[1] = 0;
        // Started by the firmware at Max without HighSpeeds: down to 1800 on the first tick.
        cf_default_config(&hi, false);
        hs.idx[CF_LITTLE] = 8; hs.idx[CF_BIG] = 9; hs.thermal_level[0] = hs.thermal_level[1] = 0;
        cf_step(&hi, &hs, busy, t60, w);
        CHECK(w[CF_LITTLE] == 7 && w[CF_BIG] == 7, "firmware Max without HighSpeeds: 1800 at once (%u/%u)", w[CF_LITTLE], w[CF_BIG]);
    }
    // 1.0.0.4: Android's voltages, no margin.
    {
        static const uint32_t lit[8] = { 712500, 712500, 712500, 712500, 712500, 712500, 750000, 812500 };
        static const uint32_t big[8] = { 712500, 712500, 712500, 712500, 712500, 712500, 725000, 775000 };
        for (uint32_t i = 0; i < 8; ++i) {
            CHECK(cf_rail_uv(&cfg, CF_LITTLE, i) == lit[i], "little idx %u = %u", i, cf_rail_uv(&cfg, CF_LITTLE, i));
            CHECK(cf_rail_uv(&cfg, CF_BIG, i) == big[i], "big idx %u = %u", i, cf_rail_uv(&cfg, CF_BIG, i));
        }
    }
    cf_config top;
    cf_default_config(&top, true);
    CHECK(top.max_idx[CF_LITTLE] == 7 && top.max_idx[CF_BIG] == 7, "the top-OPP flag does not raise the top");

    // 1.0.0.6: the GPU's points (Android's on the RG Vita Pro).
    CHECK(cf_gpu_table.count == 7 && cf_gpu_table.opp[0].mhz == 300 && cf_gpu_table.opp[6].mhz == 900, "GPU: 300 to 900 MHz");
    for (uint32_t i = 0; i < cf_gpu_table.count; ++i) {
        uint32_t uv = cf_gpu_table.opp[i].uv;
        CHECK(uv >= 712500 && uv <= CF_GPU_RAIL_MAX_UV && cf_uv_for_vsel(cf_vsel_for_uv(uv)) == uv, "GPU rail %u is a real step in range", uv);
        CHECK(i == 0 || uv >= cf_gpu_table.opp[i - 1].uv, "GPU voltages never fall with the rate (%u)", i);
    }
    CHECK(cf_gpu_table.opp[4].uv == 712500 && cf_gpu_table.opp[5].uv == 750000 && cf_gpu_table.opp[6].uv == 812500, "GPU 700/800/900 MHz at 712.5/750/812.5 mV (L6)");
    CHECK(cf_gpu_idx_for_mhz(0) == CF_GPU_NONE && cf_gpu_idx_for_mhz(299) == CF_GPU_NONE, "GPU: nothing at or below 0 / 299");
    CHECK(cf_gpu_idx_for_mhz(300) == 0 && cf_gpu_idx_for_mhz(702) == 4 && cf_gpu_idx_for_mhz(900) == 6 && cf_gpu_idx_for_mhz(950) == 6, "GPU: highest point at or below the value");
    {
        cf_config g;
        cf_default_config(&g, false);
        CHECK(g.gpu_warm_dk == cf_dk_from_c(90) && g.gpu_release_dk == cf_dk_from_c(85), "GPU limits default to 90 / 85 C (1.0.0.14)");
        {
            uint32_t s0 = 0, c0 = 6;
            for (int i = 0; i < 20; ++i) c0 = cf_gpu_next_cap(&g, c0, 6, 0, cf_dk_from_c(86), &s0);
            CHECK(c0 == 6, "GPU at 86 C keeps 900 MHz with the 1.0.0.14 limits (got %u)", c0);
            for (int i = 0; i < 20; ++i) c0 = cf_gpu_next_cap(&g, c0, 6, 0, cf_dk_from_c(88), &s0);
            CHECK(c0 == 4, "GPU at 88 C gives up only the speeds above 700 MHz (got %u)", c0);
            for (int i = 0; i < 4; ++i) c0 = cf_gpu_next_cap(&g, c0, 6, 0, cf_dk_from_c(91), &s0);
            CHECK(c0 == 2, "GPU at 91 C steps on below 700 MHz (got %u)", c0);
            for (int i = 0; i < 20; ++i) c0 = cf_gpu_next_cap(&g, c0, 6, 0, cf_dk_from_c(86), &s0);
            CHECK(c0 == 2, "GPU at 86 C holds: above its 85 C release (got %u)", c0);
            for (int i = 0; i < 10; ++i) c0 = cf_gpu_next_cap(&g, c0, 6, 0, cf_dk_from_c(84), &s0);
            CHECK(c0 == 3, "GPU below 85 C climbs one point per 10 s (got %u)", c0);
        }
        g.gpu_warm_dk = g.warm_dk;          // the cases below were written for 85 / 80 C
        g.gpu_release_dk = g.release_dk;
        uint32_t secs = 0, cap = 6;
        uint32_t c81 = cf_dk_from_c(81), c83 = cf_dk_from_c(83), c79 = cf_dk_from_c(79);
        cap = cf_gpu_next_cap(&g, cap, 6, 0, c81, &secs);
        CHECK(cap == 6, "GPU cap: 81 C holds");
        cap = cf_gpu_next_cap(&g, cap, 6, 0, c83, &secs);
        CHECK(cap == 6, "GPU cap: first second at 83 C holds");
        cap = cf_gpu_next_cap(&g, cap, 6, 0, c83, &secs);
        CHECK(cap == 5, "GPU cap: 900 to 800 after 2 s at 83 C, before the CPU's 85 C cap");
        for (int i = 0; i < 4; ++i) {
            cap = cf_gpu_next_cap(&g, cap, 6, 1, cf_dk_from_c(86), &secs);
        }
        CHECK(cap == 3, "GPU cap: one point every 2 s while warm (got %u)", cap);
        cap = cf_gpu_next_cap(&g, cap, 6, 0, c81, &secs);
        CHECK(cap == 3 && secs == 0, "GPU cap: holds between release and 82 C");
        for (int i = 0; i < 9; ++i) {
            cap = cf_gpu_next_cap(&g, cap, 6, 0, c79, &secs);
        }
        CHECK(cap == 3, "GPU cap: 9 s below release is not yet a step up");
        cap = cf_gpu_next_cap(&g, cap, 6, 0, c79, &secs);
        CHECK(cap == 4, "GPU cap: up one point after 10 s below release");
        for (int i = 0; i < 100; ++i) {
            cap = cf_gpu_next_cap(&g, cap, 6, 0, c79, &secs);
        }
        CHECK(cap == 6, "GPU cap: never above what was asked");
        CHECK(cf_gpu_next_cap(&g, 6, 6, 2, cf_dk_from_c(96), &secs) == 0, "GPU cap: hot is 300 MHz at once");
        CHECK(cf_gpu_next_cap(&g, 6, 2, 0, c79, &secs) == 2, "GPU cap: follows a lower setting");
        CHECK(cf_gpu_next_cap(&g, 4, 6, 0, 0, &secs) == 4, "GPU cap: unknown temperature holds");
        for (int i = 0; i < 40; ++i) {
            cap = cf_gpu_next_cap(&g, cap, 6, 1, cf_dk_from_c(86), &secs);
        }
        CHECK(cap == 0, "GPU cap: warm on its own sensor keeps stepping down, to 300 MHz (1.0.0.13)");
        cap = 2;
        for (int i = 0; i < 40; ++i) {
            cap = cf_gpu_next_cap(&g, cap, 6, 1, c83, &secs);
        }
        CHECK(cap == 2, "GPU cap: warm level but 83 C holds below 700 MHz, no further down");
        cap = 6;
        for (int i = 0; i < 40; ++i) {
            cap = cf_gpu_next_cap(&g, cap, 6, 0, c83, &secs);
        }
        CHECK(cap == 4, "GPU cap: 83 C stops at 700 MHz");
        secs = 0;
        CHECK(cf_gpu_next_cap(&g, 2, 2, 1, cf_dk_from_c(86), &secs) == 2 && cf_gpu_next_cap(&g, 2, 2, 1, cf_dk_from_c(86), &secs) == 1, "GPU cap: a setting under 600 MHz also gives way when the GPU is warm");
    }
    {
        cf_gpu_scale_state s = { 0, 0 };
        CHECK(cf_gpu_scale(0, 6, 0, 90, &s) == 6, "GPU scale: 90 %% busy goes straight to the cap");
        CHECK(cf_gpu_scale(0, 4, 0, 100, &s) == 4, "GPU scale: never above the cap");
        CHECK(cf_gpu_scale(6, 4, 0, 10, &s) == 4, "GPU scale: above the cap comes down at once");
        CHECK(cf_gpu_scale(0, 6, 2, 10, &s) == 2, "GPU scale: below the minimum goes up to it");
        CHECK(cf_gpu_scale(1, 0, 3, 10, &s) == 0, "GPU scale: the cap beats the minimum");
        uint32_t cur = 6;
        for (int i = 0; i < 4; ++i) {
            cur = cf_gpu_scale(cur, 6, 0, 30, &s);
        }
        CHECK(cur == 6, "GPU scale: four low samples are not yet a step down");
        cur = cf_gpu_scale(cur, 6, 0, 30, &s);
        CHECK(cur == 4, "GPU scale: 30 %% at 900 MHz fits 700 MHz (got %u)", cur);
        for (int i = 0; i < 5; ++i) {
            cur = cf_gpu_scale(cur, 6, 0, i == 2 ? 30 : 5, &s);
        }
        CHECK(cur == 3, "GPU scale: the highest answer of the five wins (30 %% at 700 -> 600; got %u)", cur);
        for (int i = 0; i < 5; ++i) {
            cur = cf_gpu_scale(cur, 6, 0, 2, &s);
        }
        CHECK(cur == 0, "GPU scale: idle goes to 300 MHz");
        CHECK(cf_gpu_scale(0, 6, 0, 45, &s) == 1, "GPU scale: 45 %% at 300 MHz steps up to 400");
        CHECK(cf_gpu_scale(0, 4, 0, 60, &s) == 4, "GPU scale: 60 %% at 300 MHz goes to the cap (the VLC case)");
        CHECK(cf_gpu_scale(3, 4, 0, 48, &s) == 4, "GPU scale: a step up stops at the cap");
        cur = 6;
        for (int i = 0; i < 4; ++i) {
            cur = cf_gpu_scale(cur, 6, 0, 10, &s);
        }
        cur = cf_gpu_scale(cur, 6, 0, 45, &s);
        for (int i = 0; i < 4; ++i) {
            cur = cf_gpu_scale(cur, 6, 0, 10, &s);
        }
        CHECK(cur == 6, "GPU scale: a busy sample restarts the count");
        for (int i = 0; i < 50; ++i) {
            cur = cf_gpu_scale(cur, 6, 0, 38, &s);
        }
        CHECK(cur == 6, "GPU scale: 38 %% holds");
        for (int i = 0; i < 50; ++i) {
            cur = cf_gpu_scale(cur, 6, 4, 0, &s);
        }
        CHECK(cur == 4, "GPU scale: stops at the minimum");
    }
    CHECK(cf_gpu_handback_mhz(300) == 700 && cf_gpu_handback_mhz(702) == 700 && cf_gpu_handback_mhz(800) == 800, "GPU: handed back at 700 MHz at least");
    CHECK(cf_gpu_nearest_mhz(702) == 700 && cf_gpu_nearest_mhz(594) == 600 && cf_gpu_nearest_mhz(1188) == 900 && cf_gpu_nearest_mhz(100) == 300, "GPU: nearest table rate");

    CHECK(cf_ramp_us(725000, 950000) == 36 + 1000, "ramp %u", cf_ramp_us(725000, 950000));
    CHECK(cf_ramp_us(900000, 725000) == 0, "no wait going down");

    // Idle: from the 1200 MHz boot rate down to 408 after three quiet ticks.
    cf_state st = { { CF_SAFE_IDX, CF_SAFE_IDX }, { 0, 0 }, { 0, 0 }, { 0, 0 }, 0, { 0, 0 }, { 0, 0 }, { 0, 0 } };
    uint32_t want[2];
    step(&cfg, &st, 2, 2, cf_dk_from_c(45), want);
    CHECK(want[0] == CF_SAFE_IDX && want[1] == CF_SAFE_IDX, "no drop on the first quiet tick");
    step(&cfg, &st, 2, 2, cf_dk_from_c(45), want);
    step(&cfg, &st, 2, 2, cf_dk_from_c(45), want);
    CHECK(want[0] == 0 && want[1] == 0, "408 MHz after three quiet ticks: %u %u", want[0], want[1]);

    // Heavy load on the big cluster: straight to its top, little stays idle.
    step(&cfg, &st, 3, 95, cf_dk_from_c(50), want);
    CHECK(want[CF_BIG] == 7 && want[CF_LITTLE] == 0, "jump: %u %u", want[0], want[1]);

    // Moderate load at 1800: 50% of 1800 needs 1286 MHz at 70% -> 1416.
    step(&cfg, &st, 3, 50, cf_dk_from_c(50), want);
    step(&cfg, &st, 3, 50, cf_dk_from_c(50), want);
    CHECK(want[CF_BIG] == 7, "hysteresis holds for two ticks");
    step(&cfg, &st, 3, 50, cf_dk_from_c(50), want);
    CHECK(want[CF_BIG] == 5, "then 1416 MHz: %u", want[CF_BIG]);

    // Rising load steps up immediately: 60% of 1416 needs 1214 -> stays;
    // 80% of 1416 needs 1619 -> 1800.
    step(&cfg, &st, 3, 60, cf_dk_from_c(50), want);
    CHECK(want[CF_BIG] == 5, "60%% at 1416 holds: %u", want[CF_BIG]);
    step(&cfg, &st, 3, 80, cf_dk_from_c(50), want);
    CHECK(want[CF_BIG] == 7, "80%% at 1416 goes to 1800: %u", want[CF_BIG]);

    // Down window picks the highest target seen: 10%, 40%, 10% at 1800.
    step(&cfg, &st, 3, 10, cf_dk_from_c(50), want);
    step(&cfg, &st, 3, 40, cf_dk_from_c(50), want);
    step(&cfg, &st, 3, 10, cf_dk_from_c(50), want);
    CHECK(want[CF_BIG] == cf_idx_for_mhz(CF_BIG, 1200) - 0 || want[CF_BIG] == 4,
          "40%% of 1800 needs 1029 -> 1200 (idx 4): %u", want[CF_BIG]);

    // Thermal (1.0.0.15): warm steps the cap one point per down_step_ticks above 85 C, and back up one
    // point per up_step_ticks below 83 C; 95 C still caps at 1008 at once.
    st.idx[CF_BIG] = 7;
    cfg.down_step_ticks = 2; cfg.up_step_ticks = 3;
    step(&cfg, &st, 3, 100, cf_dk_from_c(86), want);
    CHECK(want[CF_BIG] == 7 && st.thermal_level[CF_BIG] == 0, "86 C: 1800 holds for the first tick (%u)", want[CF_BIG]);
    step(&cfg, &st, 3, 100, cf_dk_from_c(86), want);
    CHECK(want[CF_BIG] == 6 && st.thermal_level[CF_BIG] == 1, "86 C: one point down, 1608 (%u, level %u)", want[CF_BIG], st.thermal_level[CF_BIG]);
    step(&cfg, &st, 3, 100, cf_dk_from_c(84), want);
    step(&cfg, &st, 3, 100, cf_dk_from_c(84), want);
    step(&cfg, &st, 3, 100, cf_dk_from_c(84), want);
    step(&cfg, &st, 3, 100, cf_dk_from_c(84), want);
    CHECK(want[CF_BIG] == 6, "84 C: the cap holds at 1608 (%u)", want[CF_BIG]);
    step(&cfg, &st, 3, 100, cf_dk_from_c(86), want);
    step(&cfg, &st, 3, 100, cf_dk_from_c(86), want);
    CHECK(want[CF_BIG] == 5, "86 C again: 1416 (%u)", want[CF_BIG]);
    step(&cfg, &st, 3, 100, cf_dk_from_c(96), want);
    CHECK(st.thermal_level[CF_BIG] == 2 && want[CF_BIG] == 3, "hot cap 1008: level %u idx %u", st.thermal_level[CF_BIG], want[CF_BIG]);
    step(&cfg, &st, 3, 100, cf_dk_from_c(90), want);
    CHECK(st.thermal_level[CF_BIG] == 1 && want[CF_BIG] <= 5, "back to warm at 90 C: level %u idx %u", st.thermal_level[CF_BIG], want[CF_BIG]);
    for (int i = 0; i < 3 * 6; ++i) step(&cfg, &st, 3, 100, cf_dk_from_c(79), want);
    CHECK(st.thermal_level[CF_BIG] == 0 && want[CF_BIG] == 7, "cool: back up to 1800 a point at a time (level %u idx %u)", st.thermal_level[CF_BIG], want[CF_BIG]);
    for (int i = 0; i < 20; ++i) step(&cfg, &st, 3, 100, cf_dk_from_c(86), want);
    CHECK(want[CF_BIG] == 5, "warm without end: no lower than 1416, the fastest at the lowest voltage (%u)", want[CF_BIG]);
    for (int i = 0; i < 20; ++i) step(&cfg, &st, 3, 100, cf_dk_from_c(87), want);
    CHECK(want[CF_BIG] == 5, "87 C without end: still 1416 (%u)", want[CF_BIG]);
    for (int i = 0; i < 20; ++i) step(&cfg, &st, 3, 100, cf_dk_from_c(88), want);
    CHECK(want[CF_BIG] == 3, "88 C without end: 1008 (%u)", want[CF_BIG]);
    for (int i = 0; i < 20; ++i) step(&cfg, &st, 3, 100, cf_dk_from_c(86), want);
    CHECK(want[CF_BIG] == 3, "86 C after that: holds (%u)", want[CF_BIG]);
    for (int i = 0; i < 20; ++i) step(&cfg, &st, 3, 100, cf_dk_from_c(84), want);
    CHECK(want[CF_BIG] == 5, "84 C: back up to 1416, no further before 83 C (%u)", want[CF_BIG]);
    {
        // The game of December 25, 2026: the A53s' sensor at 85-86 C, the A72s' at 84.
        cf_config bc; cf_state bs; uint32_t bw[2], bl[2] = { 100, 100 }, bt[2] = { cf_dk_from_c(86), cf_dk_from_c(84) };
        cf_default_config(&bc, false); memset(&bs, 0, sizeof bs);
        bc.max_idx[CF_LITTLE] = 8; bc.max_idx[CF_BIG] = 9; bs.idx[CF_LITTLE] = 8; bs.idx[CF_BIG] = 9;
        for (int i = 0; i < 25 * 60; ++i) { cf_step(&bc, &bs, bl, bt, bw); bs.idx[0] = bw[0]; bs.idx[1] = bw[1]; }
        CHECK(bw[CF_LITTLE] == 5 && bw[CF_BIG] == 9, "a minute at 86/84 C: 1416/2208 (%u/%u)", bw[CF_LITTLE], bw[CF_BIG]);
    }
    for (int i = 0; i < 40; ++i) step(&cfg, &st, 3, 100, cf_dk_from_c(70), want);
    cfg.down_step_ticks = 25; cfg.up_step_ticks = 75;
    step(&cfg, &st, 3, 100, 0, want);
    CHECK(st.thermal_level[CF_BIG] == 0, "unknown temperature keeps the level");

    // 1.0.0.13: each part on its own sensor; the hottest only as fallback and backstop.
    {
        uint32_t z[CF_ZONES] = { cf_dk_from_c(60), cf_dk_from_c(70), cf_dk_from_c(65), cf_dk_from_c(62), cf_dk_from_c(61), cf_dk_from_c(86) };
        uint32_t hot = cf_dk_from_c(95);
        CHECK(cf_part_temp(z, 6, CF_ZONE_BIG, hot) == cf_dk_from_c(70), "big follows zone 1, not the hot GPU");
        CHECK(cf_part_temp(z, 6, CF_ZONE_LITTLE, hot) == cf_dk_from_c(65), "little follows zone 2");
        CHECK(cf_part_temp(z, 6, 5, hot) == cf_dk_from_c(86), "GPU follows its zone");
        CHECK(cf_part_temp(z, 3, 5, hot) == cf_dk_from_c(70), "old firmware (3 zones): GPU falls back to the hottest read");
        CHECK(cf_part_temp(z, 6, CF_ZONE_HOTTEST, hot) == cf_dk_from_c(86), "GpuSensor 6: the hottest of all");
        z[2] = 3732;
        CHECK(cf_part_temp(z, 6, CF_ZONE_LITTLE, hot) == cf_dk_from_c(86), "untrusted own zone: the hottest");
        z[2] = 0;
        CHECK(cf_part_temp(z, 6, CF_ZONE_LITTLE, hot) == cf_dk_from_c(86), "no reading in own zone: the hottest");
        z[2] = cf_dk_from_c(65); z[5] = cf_dk_from_c(96);
        CHECK(cf_part_temp(z, 6, CF_ZONE_BIG, hot) == cf_dk_from_c(96), "backstop: any zone at 95 C or more counts for every part");
        z[5] = 3732;
        CHECK(cf_part_temp(z, 6, CF_ZONE_BIG, hot) == cf_dk_from_c(70), "an untrusted 100.0 C is no backstop");
        cf_config c2; cf_state s2; uint32_t w2[2], l2[2] = { 100, 100 }, t2[2] = { cf_dk_from_c(70), cf_dk_from_c(86) };
        cf_default_config(&c2, false); memset(&s2, 0, sizeof s2); s2.idx[0] = s2.idx[1] = 7;
        c2.down_step_ticks = 1;
        cf_step(&c2, &s2, l2, t2, w2);
        CHECK(s2.thermal_level[CF_LITTLE] == 0 && s2.thermal_level[CF_BIG] == 1 && w2[CF_LITTLE] == 7 && w2[CF_BIG] == 6,
              "a warm big cluster no longer caps the little one (%u/%u)", w2[CF_LITTLE], w2[CF_BIG]);
        uint32_t lv = 0;
        {
            // No zone to trust: the hot caps from the fifth read in a row, off at the first good one.
            uint32_t reads = 0, bad[6] = { 3732, 3732, 0, 3732, 0, 3732 }, good[6] = { 3732, 0, cf_dk_from_c(50), 0, 0, 0 };
            uint32_t load[2] = { 100, 100 }, none[2] = { 0, 0 }, w3[2];
            cf_config c3;
            cf_state s3;
            cf_default_config(&c3, false);
            memset(&s3, 0, sizeof(s3));
            CHECK(!c3.blind, "a start is not blind");
            for (int i = 0; i < 4; ++i) CHECK(!cf_blind(&reads, bad, i & 1 ? 0 : 6), "read %d: not yet", i);
            CHECK(!cf_blind(&reads, good, 6) && reads == 0, "one trusted zone starts the count again");
            for (int i = 0; i < 4; ++i) CHECK(!cf_blind(&reads, bad, 0), "read %d: not yet", i);
            CHECK(cf_blind(&reads, bad, 6) && cf_blind(&reads, bad, 0), "blind from the fifth on");
            cf_step(&c3, &s3, load, none, w3);
            CHECK(w3[0] == 7 && w3[1] == 7, "no temperature, not blind: 1800");
            c3.blind = true;
            cf_step(&c3, &s3, load, none, w3);
            CHECK(w3[0] == c3.hot_cap_idx[0] && w3[1] == c3.hot_cap_idx[1], "blind: 1008 MHz");
            c3.blind = cf_blind(&reads, good, 6);
            cf_step(&c3, &s3, load, none, w3);
            CHECK(!c3.blind && w3[0] == 7 && w3[1] == 7, "read again: 1800 at once");
            CHECK(cf_gpu_table.opp[CF_GPU_BLIND_IDX].mhz == 400, "blind GPU: 400 MHz");
        }
        cf_thermal_update(&c2, &lv, cf_dk_from_c(86)); cf_thermal_update(&c2, &lv, 0);
        CHECK(lv == 1, "GPU level: no reading keeps it");
    }

    // Loads above 100 are treated as 100; min/max respected.
    cfg.min_idx[CF_LITTLE] = 2;
    st.idx[CF_LITTLE] = 2;
    step(&cfg, &st, 0, 0, cf_dk_from_c(40), want);
    step(&cfg, &st, 0, 0, cf_dk_from_c(40), want);
    step(&cfg, &st, 0, 0, cf_dk_from_c(40), want);
    CHECK(want[CF_LITTLE] == 2, "min index respected: %u", want[CF_LITTLE]);
    step(&cfg, &st, 250, 0, cf_dk_from_c(40), want);
    CHECK(want[CF_LITTLE] == 7, "load clamp + jump: %u", want[CF_LITTLE]);

    // 1.0.0.20: pin_max holds both clusters at the top allowed point whatever the load,
    // under the configured max and the heat caps; clearing it follows the load again.
    {
        cf_config pc;
        cf_state ps = { 0 };
        uint32_t pw[CF_CLUSTERS];
        cf_default_config(&pc, false);
        pc.pin_max = true;
        step(&pc, &ps, 0, 0, cf_dk_from_c(40), pw);
        CHECK(pw[CF_LITTLE] == pc.max_idx[CF_LITTLE] && pw[CF_BIG] == pc.max_idx[CF_BIG], "pin: idle goes to the top at once: %u %u", pw[CF_LITTLE], pw[CF_BIG]);
        ps.idx[CF_LITTLE] = pw[CF_LITTLE]; ps.idx[CF_BIG] = pw[CF_BIG];
        for (int i = 0; i < 10; ++i) {
            step(&pc, &ps, 0, 0, cf_dk_from_c(40), pw);
            ps.idx[CF_LITTLE] = pw[CF_LITTLE]; ps.idx[CF_BIG] = pw[CF_BIG];
        }
        CHECK(pw[CF_LITTLE] == pc.max_idx[CF_LITTLE] && pw[CF_BIG] == pc.max_idx[CF_BIG], "pin: idle stays at the top: %u %u", pw[CF_LITTLE], pw[CF_BIG]);
        pc.max_idx[CF_BIG] = 5;
        step(&pc, &ps, 0, 0, cf_dk_from_c(40), pw);
        CHECK(pw[CF_BIG] == 5, "pin: the configured max still caps it: %u", pw[CF_BIG]);
        ps.idx[CF_BIG] = pw[CF_BIG];
        step(&pc, &ps, 0, 0, cf_dk_from_c(96), pw);
        CHECK(pw[CF_LITTLE] <= pc.hot_cap_idx[CF_LITTLE] && pw[CF_BIG] <= pc.hot_cap_idx[CF_BIG], "pin: the 95 C cap still wins: %u %u", pw[CF_LITTLE], pw[CF_BIG]);
        cf_state ps2 = { 0 };
        ps2.idx[CF_LITTLE] = pc.max_idx[CF_LITTLE]; ps2.idx[CF_BIG] = pc.max_idx[CF_BIG];
        pc.pin_max = false;
        for (int i = 0; i < 4; ++i) {
            step(&pc, &ps2, 0, 0, cf_dk_from_c(40), pw);
            ps2.idx[CF_LITTLE] = pw[CF_LITTLE]; ps2.idx[CF_BIG] = pw[CF_BIG];
        }
        CHECK(pw[CF_LITTLE] == 0 && pw[CF_BIG] == 0, "pin off: idle steps down again: %u %u", pw[CF_LITTLE], pw[CF_BIG]);
    }

    // 1.0.0.21: eco keeps bursts at 1416 MHz; a load that lasts eco_up_ticks samples gets the top;
    // a quiet sample starts the count again; pin_max wins.
    {
        cf_config ec;
        cf_state es = { 0 };
        uint32_t ew[CF_CLUSTERS];
        cf_default_config(&ec, false);
        ec.eco = true;
        uint32_t e = ec.eco_idx[CF_BIG];
        CHECK(cf_tables[CF_BIG].opp[e].mhz == 1416 && cf_tables[CF_LITTLE].opp[ec.eco_idx[CF_LITTLE]].mhz == 1416, "eco point is 1416 MHz");
        for (uint32_t i = 0; i + 1 < ec.eco_up_ticks; ++i) {
            step(&ec, &es, 100, 100, cf_dk_from_c(40), ew);
            CHECK(ew[CF_LITTLE] == ec.eco_idx[CF_LITTLE] && ew[CF_BIG] == e, "eco: burst sample %u stops at 1416: %u %u", i, ew[CF_LITTLE], ew[CF_BIG]);
        }
        step(&ec, &es, 100, 100, cf_dk_from_c(40), ew);
        CHECK(ew[CF_LITTLE] == ec.max_idx[CF_LITTLE] && ew[CF_BIG] == ec.max_idx[CF_BIG], "eco: a lasting load gets the top: %u %u", ew[CF_LITTLE], ew[CF_BIG]);
        step(&ec, &es, 80, 80, cf_dk_from_c(40), ew);
        CHECK(ew[CF_BIG] == ec.max_idx[CF_BIG], "eco: 80%% busy at the top still needs the top: %u", ew[CF_BIG]);
        for (int i = 0; i < 4; ++i) {
            step(&ec, &es, 5, 5, cf_dk_from_c(40), ew);
        }
        CHECK(ew[CF_BIG] < e && es.eco_count[CF_BIG] == 0, "eco: quiet steps down and resets the count: %u", ew[CF_BIG]);
        step(&ec, &es, 100, 100, cf_dk_from_c(40), ew);
        CHECK(ew[CF_BIG] == e, "eco: the next burst stops at 1416 again: %u", ew[CF_BIG]);
        step(&ec, &es, 30, 30, cf_dk_from_c(40), ew);
        step(&ec, &es, 100, 100, cf_dk_from_c(40), ew);
        CHECK(es.eco_count[CF_BIG] == 1, "eco: a quiet sample between bursts restarts the count: %u", es.eco_count[CF_BIG]);
        ec.pin_max = true;
        step(&ec, &es, 0, 0, cf_dk_from_c(40), ew);
        CHECK(ew[CF_BIG] == ec.max_idx[CF_BIG], "eco: pin_max wins: %u", ew[CF_BIG]);
        ec.pin_max = false;
        ec.eco = false;
        cf_state ns = { 0 };
        step(&ec, &ns, 100, 100, cf_dk_from_c(40), ew);
        CHECK(ew[CF_BIG] == ec.max_idx[CF_BIG], "eco off: a burst jumps to the top at once: %u", ew[CF_BIG]);
    }

    // 1.0.0.23: real work runs at the fastest point of the lowest voltage at least.
    {
        CHECK(cf_tables[CF_LITTLE].opp[cf_flat_idx(&cf_tables[CF_LITTLE])].mhz == 1416, "flat: A53 1416");
        CHECK(cf_tables[CF_BIG].opp[cf_flat_idx(&cf_tables[CF_BIG])].mhz == 1416, "flat: A72 1416");
        CHECK(cf_gpu_table.opp[cf_flat_idx(&cf_gpu_table)].mhz == 700, "flat: GPU 700");
        cf_config fc;
        cf_default_config(&fc, false);
        fc.warm_dk = cf_dk_from_c(85); fc.hot_dk = cf_dk_from_c(95); fc.release_dk = cf_dk_from_c(80); fc.raise_dk = cf_dk_from_c(83);
        fc.down_step_ticks = 25; fc.up_step_ticks = 75;
        fc.hot_cap_idx[0] = fc.hot_cap_idx[1] = 4; fc.warm_cap_idx[0] = fc.warm_cap_idx[1] = 7;
        cf_state fs = { 0 };
        uint32_t fw[2], cool = cf_dk_from_c(40);
        step(&fc, &fs, 48, 10, cool, fw);
        CHECK(fw[CF_LITTLE] == 0 && fw[CF_BIG] == 0, "flat: light work (195 / 40 MHz) stays at 408: %u %u", fw[0], fw[1]);
        step(&fc, &fs, 50, 10, cool, fw);
        CHECK(cf_tables[CF_LITTLE].opp[fw[CF_LITTLE]].mhz == 1416 && fw[CF_BIG] == 0, "flat: 204 MHz of work goes to 1416: %u %u", fw[0], fw[1]);
        for (int i = 0; i < 20; ++i) {
            step(&fc, &fs, 15, 0, cool, fw);   // the same work at 1416: 212 MHz
        }
        CHECK(cf_tables[CF_LITTLE].opp[fw[CF_LITTLE]].mhz == 1416, "flat: the same work keeps it there: %u", fw[CF_LITTLE]);
        for (int i = 0; i < 3; ++i) {
            step(&fc, &fs, 5, 0, cool, fw);
        }
        CHECK(fw[CF_LITTLE] == 0, "flat: idle comes back down: %u", fw[CF_LITTLE]);
        step(&fc, &fs, 90, 0, cool, fw);
        CHECK(fw[CF_LITTLE] == fc.max_idx[CF_LITTLE], "flat: a jump still goes to the top: %u", fw[CF_LITTLE]);
        cf_state hs = { 0 };
        step(&fc, &hs, 60, 60, cf_dk_from_c(96), fw);
        CHECK(fw[CF_LITTLE] <= 4 && fw[CF_BIG] <= 4, "flat: the hot cap wins: %u %u", fw[0], fw[1]);
        fc.eco = true;
        cf_state es = { 0 };
        step(&fc, &es, 60, 60, cool, fw);
        CHECK(fw[CF_LITTLE] == 0, "flat: not in Best efficiency: %u", fw[CF_LITTLE]);
        fc.eco = false; fc.flat_mhz = 0;
        cf_state os = { 0 };
        step(&fc, &os, 60, 60, cool, fw);
        CHECK(fw[CF_LITTLE] == 0, "flat: 0 is the old rule: %u", fw[CF_LITTLE]);

        CHECK(cf_gpu_floor(0, 0, 14, 45) == 0, "GPU floor: 42 MHz of work: none");
        CHECK(cf_gpu_floor(0, 0, 15, 45) == 4, "GPU floor: 45 MHz of work: 700");
        CHECK(cf_gpu_floor(4, 0, 7, 45) == 4 && cf_gpu_floor(4, 0, 6, 45) == 0, "GPU floor: the same work at 700");
        CHECK(cf_gpu_floor(0, 5, 60, 45) == 5, "GPU floor: never below the minimum");
        CHECK(cf_gpu_floor(0, 1, 90, 0) == 1, "GPU floor: 0 is off");
        cf_gpu_scale_state gs = { 0 };
        uint32_t cur = 0;
        for (int i = 0; i < 20; ++i) {
            uint32_t busy = 75 * 100 / cf_gpu_table.opp[cur].mhz;   // d3dperf: 25 % at 300 MHz
            cur = cf_gpu_scale(cur, 4, cf_gpu_floor(cur, 0, busy, 45), busy, &gs);
            CHECK(cur == 4, "GPU floor: d3dperf's load holds 700 MHz (%d: %u)", i, cur);
        }
        for (int i = 0; i < 5; ++i) {
            cur = cf_gpu_scale(cur, 4, cf_gpu_floor(cur, 0, 1, 45), 1, &gs);
        }
        CHECK(cur == 0, "GPU floor: idle for a second goes to 300: %u", cur);
        CHECK(cf_gpu_scale(4, 1, cf_gpu_floor(4, 0, 50, 45), 50, &gs) == 1, "GPU floor: the heat cap wins");
    }

    // 1.0.0.26: voltage levels.
    {
        for (uint32_t lv = 0; lv < CF_UV_LEVELS; ++lv) {
            for (int c = 0; c < CF_CLUSTERS; ++c) {
                for (uint32_t i = 0; i < cf_tables[c].count; ++i) {
                    uint32_t uv = cf_cpu_uv(c, lv, i);
                    CHECK(uv >= 712500 && uv <= CF_RAIL_MAX_UV && cf_uv_for_vsel(cf_vsel_for_uv(uv)) == uv, "level %u cluster %d point %u: %u is a real step", lv, c, i, uv);
                    CHECK(i == 0 || uv >= cf_cpu_uv(c, lv, i - 1), "level %u cluster %d: never falls with the rate (%u)", lv, c, i);
                    CHECK(lv == 0 || uv <= cf_cpu_uv(c, lv - 1, i), "cluster %d point %u: level %u is no higher than the one before", c, i, lv);
                    CHECK(lv != CF_UV_DEFAULT || uv == cf_tables[c].opp[i].uv, "the default level is the table");
                }
            }
            for (uint32_t i = 0; i < cf_gpu_table.count; ++i) {
                uint32_t uv = cf_gpu_uv(lv, i);
                CHECK(uv >= 712500 && uv <= CF_GPU_RAIL_MAX_UV && cf_uv_for_vsel(cf_vsel_for_uv(uv)) == uv, "GPU level %u point %u: %u is a real step", lv, i, uv);
                CHECK(i == 0 || uv >= cf_gpu_uv(lv, i - 1), "GPU level %u never falls with the rate (%u)", lv, i);
                CHECK(lv == 0 || uv <= cf_gpu_uv(lv - 1, i), "GPU point %u: level %u is no higher than the one before", i, lv);
                CHECK(lv != CF_UV_DEFAULT || uv == cf_gpu_table.opp[i].uv, "the GPU's default level is the table");
            }
        }
        CHECK(cf_gpu_uv(2, 5) == 725000 && cf_gpu_uv(2, 6) == 762500 && cf_gpu_uv(0, 6) == 812500, "GPU: 725 / 762.5 at level 2, Android's 812.5 at 0");
        CHECK(cf_gpu_uv(9, 6) == 812500 && cf_cpu_uv(CF_BIG, 9, 9) == 900000 && cf_gpu_uv(2, 99) == 762500, "an unknown level is the default; past the end is the last");
        CHECK(cf_uv_level_now(2, 0) == 0 && cf_uv_level_now(2, 89999) == 0 && cf_uv_level_now(2, 90000) == 2, "level 2 waits 90 s after the start");
        CHECK(cf_uv_level_now(0, 0) == 0 && cf_uv_level_now(1, 0) == 1 && cf_uv_level_now(7, 200000) == 0, "the others at once");
        for (uint32_t i = 5; i <= 6; ++i) {
            CHECK(2 * cf_gpu_uv(1, i) == cf_gpu_uv(0, i) + cf_gpu_uv(2, i), "GPU point %u: level 1 is halfway", i);
        }
        for (uint32_t i = 6; i <= 8; ++i) {
            CHECK(2 * cf_cpu_uv(CF_LITTLE, 1, i) == cf_cpu_uv(CF_LITTLE, 0, i) + cf_cpu_uv(CF_LITTLE, 2, i), "A53 point %u: level 1 is halfway", i);
            CHECK(2 * cf_cpu_uv(CF_BIG, 1, i) == cf_cpu_uv(CF_BIG, 0, i) + cf_cpu_uv(CF_BIG, 2, i), "A72 point %u: level 1 is halfway", i);
        }
        cf_config vc; cf_default_config(&vc, false);
        CHECK(vc.uv_level == 0 && cf_rail_uv(&vc, CF_BIG, 9) == 900000, "default: A72 2208 at 900");
        vc.uv_level = 2; CHECK(cf_rail_uv(&vc, CF_BIG, 9) == 850000 && cf_rail_uv(&vc, CF_LITTLE, 8) == 837500, "level 2: 850 / 837.5");
        vc.margin_uv = 12500; CHECK(cf_rail_uv(&vc, CF_BIG, 9) == 862500, "the margin adds to a level");
    }

    // SCMI framing: CLOCK_RATE_SET for SCMI_ARMCLK_B at 1608 MHz.
    uint32_t hdr = cf_scmi_header(CF_SCMI_PROTO_CLOCK, CF_SCMI_CLOCK_RATE_SET, 3);
    CHECK(hdr == (0x05u | (0x14u << 10) | (3u << 18)), "header 0x%08x", hdr);
    uint32_t words[8], payload[4] = { 0, 11, 1608000000u, 0 };
    uint32_t n = cf_smt_compose(words, hdr, payload, 4);
    CHECK(n == 7 && words[0] == 0 && words[1] == 20 && words[2] == hdr && words[4] == 11 && words[5] == 1608000000u,
          "SMT layout n=%u len=%u", n, words[1]);

    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
