// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "policy.h"

// The CPU voltages, from the Rockchip 6.1 kernel's rk3576.dtsi tables
// (opp-supported-hw 0xf9, the rows Android uses on the RG Vita Pro). Our
// chip measures A53 pvtm-volt-sel 6 and A72 5, and these are those rows as
// Android runs them (read over adb 2026-12-07). From 1.0.0.16 to 1.0.0.25
// the A72s and the GPU ran the L7 rows; since 1.0.0.26 lower voltages are
// levels to choose (cf_cpu_uv, cf_gpu_uv). The points above 1800 MHz are
// used only with the HighSpeeds parameter set.
static const cf_opp opp_little[] = {
    { 408, 712500 }, { 600, 712500 }, { 816, 712500 }, { 1008, 712500 }, { 1200, 712500 },
    { 1416, 712500 }, { 1608, 750000 }, { 1800, 812500 }, { 2016, 875000 },
};
static const cf_opp opp_big[] = {
    { 408, 712500 }, { 600, 712500 }, { 816, 712500 }, { 1008, 712500 }, { 1200, 712500 },
    { 1416, 712500 }, { 1608, 725000 }, { 1800, 775000 }, { 2016, 837500 }, { 2208, 900000 },
};

const cf_table cf_tables[CF_CLUSTERS] = {
    { opp_little, sizeof(opp_little) / sizeof(opp_little[0]) },
    { opp_big, sizeof(opp_big) / sizeof(opp_big[0]) },
};

// The GPU's points (Android's devfreq offers 300 to 900 MHz and no 950) at
// the voltages Android runs (level L6, read 2026-12-07 from
// /sys/kernel/debug/opp/platform-27800000.gpu).
static const cf_opp opp_gpu[] = {
    { 300, 712500 }, { 400, 712500 }, { 500, 712500 }, { 600, 712500 }, { 700, 712500 },
    { 800, 750000 }, { 900, 812500 },
};
const cf_table cf_gpu_table = { opp_gpu, sizeof(opp_gpu) / sizeof(opp_gpu[0]) };

// The points from here on have a voltage of their own at each level.
#define CPU_UV_FIRST 6u
#define GPU_UV_FIRST 5u
static const uint32_t cpu_uv[CF_UV_LEVELS][CF_CLUSTERS][4] = {
    { { 750000, 812500, 875000 }, { 725000, 775000, 837500, 900000 } },
    { { 737500, 793750, 856250 }, { 718750, 750000, 812500, 875000 } },
    { { 725000, 775000, 837500 }, { 712500, 725000, 787500, 850000 } },
};
static const uint32_t gpu_uv[CF_UV_LEVELS][2] = { { 750000, 812500 }, { 737500, 787500 }, { 725000, 762500 } };

uint32_t cf_cpu_uv(int cluster, uint32_t level, uint32_t idx)
{
    const cf_table *t = &cf_tables[cluster];
    if (idx >= t->count) {
        idx = t->count - 1;
    }
    if (level >= CF_UV_LEVELS) {
        level = CF_UV_DEFAULT;
    }
    return idx < CPU_UV_FIRST ? t->opp[idx].uv : cpu_uv[level][cluster][idx - CPU_UV_FIRST];
}

uint32_t cf_gpu_uv(uint32_t level, uint32_t idx)
{
    if (idx >= cf_gpu_table.count) {
        idx = cf_gpu_table.count - 1;
    }
    if (level >= CF_UV_LEVELS) {
        level = CF_UV_DEFAULT;
    }
    return idx < GPU_UV_FIRST ? opp_gpu[idx].uv : gpu_uv[level][idx - GPU_UV_FIRST];
}

uint32_t cf_uv_level_now(uint32_t level, uint64_t uptime_ms)
{
    if (level >= CF_UV_LEVELS) {
        return CF_UV_DEFAULT;
    }
    return level == CF_UV_UNDERVOLT2 && uptime_ms < CF_UV2_AFTER_MS ? CF_UV_STANDARD : level;
}

uint32_t cf_gpu_idx_for_mhz(uint32_t mhz)
{
    uint32_t best = CF_GPU_NONE;
    for (uint32_t i = 0; i < cf_gpu_table.count; ++i) {
        if (opp_gpu[i].mhz <= mhz) {
            best = i;
        }
    }
    return best;
}

uint32_t cf_gpu_next_cap(const cf_config *cfg, uint32_t cap, uint32_t want, uint32_t thermal_level,
                         uint32_t temp_dk, uint32_t *secs)
{
    if (cap > want) {
        cap = want;
    }
    if (thermal_level >= 2) {
        *secs = 0;
        return 0;
    }
    if (temp_dk == 0) {
        return cap;
    }
    if (temp_dk + 30 >= cfg->gpu_warm_dk) {
        // From 82 C only the speeds above the usual 700 MHz give way; from warm it
        // goes on down to 300 (1.0.0.13: the GPU's own sensor, so this is the GPU's
        // own heat; 1.0.0.10-12 stopped at 600 because the CPU's heat alone could
        // take a 700 MHz GPU to 300).
        uint32_t floor = temp_dk >= cfg->gpu_warm_dk ? 0u : 4u;
        if (++*secs >= CF_GPU_DOWN_S) {
            *secs = 0;
            cap = cap > floor ? cap - 1 : cap;
        }
    } else if (temp_dk < cfg->gpu_release_dk) {
        if (cap < want && ++*secs >= CF_GPU_UP_S) {
            *secs = 0;
            ++cap;
        }
    } else {
        *secs = 0;
    }
    return cap;
}

uint32_t cf_gpu_scale(uint32_t cur, uint32_t cap, uint32_t min, uint32_t busy_pct, cf_gpu_scale_state *s)
{
    if (cap >= cf_gpu_table.count) {
        cap = cf_gpu_table.count - 1;
    }
    if (min > cap) {
        min = cap;
    }
    if (cur > cap || cur < min || busy_pct >= CF_GPU_UP_PCT) {
        s->down_count = 0;
        return cur < min ? min : cap;
    }
    uint32_t need = opp_gpu[cur].mhz * busy_pct / CF_GPU_TARGET_PCT, t = min;
    while (t < cur && opp_gpu[t].mhz < need) {
        ++t;
    }
    if (t >= cur) {
        s->down_count = 0;
        if (busy_pct > CF_GPU_TARGET_PCT) {
            // Up to the lowest point that has the time (need above cur's rate).
            while (t < cap && opp_gpu[t].mhz < need) {
                ++t;
            }
        }
        return t > cap ? cap : t;
    }
    if (s->down_count == 0 || t > s->down_target) {
        s->down_target = t;
    }
    if (++s->down_count >= CF_GPU_DOWN_SAMPLES) {
        s->down_count = 0;
        return s->down_target;
    }
    return cur;
}

uint32_t cf_flat_idx(const cf_table *t)
{
    uint32_t i = 0;
    while (i + 1 < t->count && t->opp[i + 1].uv == t->opp[0].uv) {
        ++i;
    }
    return i;
}

uint32_t cf_gpu_floor(uint32_t cur, uint32_t min, uint32_t busy_pct, uint32_t flat_mhz)
{
    if (cur >= cf_gpu_table.count) {
        cur = cf_gpu_table.count - 1;
    }
    uint32_t flat = cf_flat_idx(&cf_gpu_table);
    if (flat_mhz == 0 || opp_gpu[cur].mhz * busy_pct / 100 < flat_mhz || flat < min) {
        return min;
    }
    return flat;
}

uint32_t cf_gpu_nearest_mhz(uint32_t mhz);

uint32_t cf_gpu_handback_mhz(uint32_t found_mhz)
{
    uint32_t mhz = cf_gpu_nearest_mhz(found_mhz);
    return mhz < 700 ? 700 : mhz;
}

uint32_t cf_gpu_nearest_mhz(uint32_t mhz)
{
    uint32_t best = opp_gpu[0].mhz;
    for (uint32_t i = 1; i < cf_gpu_table.count; ++i) {
        uint32_t d = opp_gpu[i].mhz > mhz ? opp_gpu[i].mhz - mhz : mhz - opp_gpu[i].mhz;
        uint32_t b = best > mhz ? best - mhz : mhz - best;
        if (d < b) {
            best = opp_gpu[i].mhz;
        }
    }
    return best;
}

uint32_t cf_vsel_for_uv(uint32_t uv)
{
    if (uv <= CF_VSEL_BASE_UV) {
        return 0;
    }
    uint32_t sel = (uv - CF_VSEL_BASE_UV + CF_VSEL_STEP_UV - 1) / CF_VSEL_STEP_UV;
    return sel > CF_VSEL_MAX ? CF_VSEL_MAX : sel;
}

uint32_t cf_uv_for_vsel(uint32_t vsel)
{
    if (vsel > CF_VSEL_MAX) {
        vsel = CF_VSEL_MAX;
    }
    return CF_VSEL_BASE_UV + vsel * CF_VSEL_STEP_UV;
}

uint32_t cf_rail_uv(const cf_config *cfg, int cluster, uint32_t idx)
{
    const cf_table *t = &cf_tables[cluster];
    if (idx >= t->count) {
        idx = t->count - 1;
    }
    uint32_t uv = cf_cpu_uv(cluster, cfg->uv_level, idx) + cfg->margin_uv;
    uv = cf_uv_for_vsel(cf_vsel_for_uv(uv));   // round up to a real step
    return uv > CF_RAIL_MAX_UV ? CF_RAIL_MAX_UV : uv;
}

uint32_t cf_ramp_us(uint32_t from_uv, uint32_t to_uv)
{
    if (to_uv <= from_uv) {
        return 0;
    }
    // Slowest ramp the RK806 can be set to, plus a fixed 1 ms margin,
    // as CpuMaxFreq.c waits.
    return (to_uv - from_uv + CF_RAMP_UV_PER_US - 1) / CF_RAMP_UV_PER_US + 1000;
}

uint32_t cf_idx_for_mhz(int cluster, uint32_t mhz)
{
    const cf_table *t = &cf_tables[cluster];
    uint32_t best = 0;
    for (uint32_t i = 0; i < t->count; ++i) {
        if (t->opp[i].mhz <= mhz) {
            best = i;
        }
    }
    return best;
}

uint32_t cf_max_idx(int cluster, uint32_t max_mhz, bool high_speeds)
{
    if (max_mhz == 0 || (!high_speeds && max_mhz > CF_NORMAL_MAX_MHZ)) {
        max_mhz = CF_NORMAL_MAX_MHZ;
    }
    return cf_idx_for_mhz(cluster, max_mhz);
}

uint32_t cf_dk_from_c(int32_t celsius)
{
    return (uint32_t)(2732 + celsius * 10);
}

void cf_default_config(cf_config *cfg, bool top_allowed)
{
    cfg->uv_level = CF_UV_DEFAULT;
    cfg->target_load_pct = 70;
    cfg->jump_load_pct = 85;
    cfg->down_ticks = 3;
    cfg->pin_max = false;
    cfg->eco = false;
    cfg->flat_mhz = 200;
    cfg->blind = false;
    cfg->eco_up_ticks = 13;   // about half a second of 40 ms samples
    cfg->eco_idx[CF_LITTLE] = cf_idx_for_mhz(CF_LITTLE, 1416);
    cfg->eco_idx[CF_BIG] = cf_idx_for_mhz(CF_BIG, 1416);
    cfg->margin_uv = 0;
    for (int c = 0; c < CF_CLUSTERS; ++c) {
        cfg->min_idx[c] = 0;
        // 1800 MHz. top_allowed (the firmware's VitaCpuTopOpp, always 0 on
        // the Vita Pro) does not raise it; HighSpeeds with MaxMhzLittle /
        // MaxMhzBig does (cf_max_idx).
        (void)top_allowed;
        cfg->max_idx[c] = cf_max_idx(c, 0, false);
        cfg->warm_cap_idx[c] = cf_idx_for_mhz(c, 1800);   // 1.0.0.15: warm starts here and steps down
        cfg->hot_cap_idx[c] = cf_idx_for_mhz(c, 1008);
    }
    cfg->warm_dk = cf_dk_from_c(85);
    cfg->hot_dk = cf_dk_from_c(95);
    cfg->release_dk = cf_dk_from_c(80);
    cfg->raise_dk = cf_dk_from_c(83);
    cfg->down_step_ticks = 25;   // 1 s at the 40 ms period (the driver sets it from PeriodMs)
    cfg->up_step_ticks = 75;     // 3 s
    cfg->gpu_warm_dk = cf_dk_from_c(90);
    cfg->gpu_release_dk = cf_dk_from_c(85);
}

uint32_t cf_part_temp(const uint32_t zones[CF_ZONES], uint32_t count, uint32_t own, uint32_t hot_dk)
{
    uint32_t hottest = 0;
    if (count > CF_ZONES) {
        count = CF_ZONES;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (zones[i] != 3732 && zones[i] > hottest) {
            hottest = zones[i];
        }
    }
    if (own >= count || zones[own] == 0 || zones[own] == 3732 || hottest >= hot_dk) {
        return hottest;
    }
    return zones[own];
}

void cf_thermal_update(const cf_config *cfg, uint32_t *level, uint32_t temp_dk)
{
    if (temp_dk == 0) {
        return;   // no reading: keep the current level
    }
    if (temp_dk >= cfg->hot_dk) {
        *level = 2;
    } else if (temp_dk >= cfg->warm_dk) {
        *level = *level == 2 ? 2 : 1;
        if (*level == 2 && temp_dk < cfg->hot_dk - 30) {
            *level = 1;   // 3 C below hot: back to warm
        }
    } else if (temp_dk < cfg->release_dk) {
        *level = 0;
    } else if (*level == 2) {
        *level = 1;       // between release and warm: at most warm
    }
}

bool cf_blind(uint32_t *reads, const uint32_t zones[CF_ZONES], uint32_t count)
{
    if (cf_part_temp(zones, count, CF_ZONE_HOTTEST, 0) != 0) {
        *reads = 0;
    } else if (*reads < CF_BLIND_READS) {
        ++*reads;
    }
    return *reads >= CF_BLIND_READS;
}

void cf_step(const cf_config *cfg, cf_state *st, const uint32_t load_pct[CF_CLUSTERS],
             const uint32_t temp_dk[CF_CLUSTERS], uint32_t want[CF_CLUSTERS])
{
    for (int c = 0; c < CF_CLUSTERS; ++c) {
        cf_thermal_update(cfg, &st->thermal_level[c], temp_dk[c]);
    }
    for (int c = 0; c < CF_CLUSTERS; ++c) {
        const cf_table *t = &cf_tables[c];
        uint32_t lo = cfg->min_idx[c];
        uint32_t hi = cfg->max_idx[c] < t->count ? cfg->max_idx[c] : t->count - 1;
        // Warm: a cap that settles at the fastest point the part can hold below warm_dk.
        {
            uint32_t top = hi;
            uint32_t cap = st->warm_cap1[c] ? st->warm_cap1[c] - 1 : top;
            // 1.0.0.24: warm goes no lower than the fastest point at the lowest voltage (1416 MHz),
            // until CF_WARM_DEEP_DK above it: the A53s have the warmest sensor and stood at 1008 MHz
            // for minutes, for about 0.1 W, while the A72s beside them made the heat at 2208.
            uint32_t flat_pt = cf_flat_idx(t);
            uint32_t floor = temp_dk[c] >= cfg->warm_dk + CF_WARM_DEEP_DK ? cfg->hot_cap_idx[c] : flat_pt;
            if (floor > top) {
                floor = top;
            }
            if (cap > top) {
                cap = top;
            }
            if (temp_dk[c] != 0 && temp_dk[c] >= cfg->warm_dk) {
                if (cap > cfg->warm_cap_idx[c]) {
                    cap = cfg->warm_cap_idx[c] < top ? cfg->warm_cap_idx[c] : top;   // above 1800: at once
                    st->warm_ticks[c] = 0;
                } else if (++st->warm_ticks[c] >= cfg->down_step_ticks) {
                    if (cap > floor) {
                        --cap;
                    }
                    st->warm_ticks[c] = 0;
                }
            } else if (temp_dk[c] != 0 && temp_dk[c] < (cap < flat_pt ? cfg->warm_dk : cfg->raise_dk) && cap < top) {
                if (++st->warm_ticks[c] >= cfg->up_step_ticks) {
                    ++cap;
                    st->warm_ticks[c] = 0;
                }
            } else {
                st->warm_ticks[c] = 0;
            }
            st->warm_cap1[c] = cap + 1;
            if (st->thermal_level[c] != 2) {
                st->thermal_level[c] = cap < top ? 1 : 0;   // what the status shows
            }
            if (cap < hi) {
                hi = cap;
            }
        }
        if ((st->thermal_level[c] == 2 || cfg->blind) && cfg->hot_cap_idx[c] < hi) {
            hi = cfg->hot_cap_idx[c];
        }
        if (lo > hi) {
            lo = hi;
        }
        uint32_t cur = st->idx[c];
        uint32_t load = load_pct[c] > 100 ? 100 : load_pct[c];
        uint32_t target;
        if (cfg->pin_max || load >= cfg->jump_load_pct) {
            target = hi;
        } else {
            // Lowest rate that would run this load at target_load_pct busy.
            uint64_t need = (uint64_t)t->opp[cur < t->count ? cur : t->count - 1].mhz * load;
            need = (need + cfg->target_load_pct - 1) / cfg->target_load_pct;
            target = hi;
            for (uint32_t i = lo; i <= hi; ++i) {
                if (t->opp[i].mhz >= need) {
                    target = i;
                    break;
                }
            }
        }
        if (cfg->flat_mhz != 0 && !cfg->eco && t->opp[cur < t->count ? cur : t->count - 1].mhz * load / 100 >= cfg->flat_mhz) {
            uint32_t flat = cf_flat_idx(t);
            if (flat > hi) {
                flat = hi;
            }
            if (target < flat) {
                target = flat;
            }
        }
        if (cfg->eco && !cfg->pin_max) {
            // Best efficiency: short bursts stop at the efficient point; only a load that keeps
            // asking for more gets the higher speeds and their higher voltage.
            uint32_t e = cfg->eco_idx[c] < hi ? cfg->eco_idx[c] : hi;
            if (target > e) {
                if (st->eco_count[c] < cfg->eco_up_ticks) {
                    st->eco_count[c]++;
                }
                if (st->eco_count[c] < cfg->eco_up_ticks) {
                    target = e;
                }
            } else {
                st->eco_count[c] = 0;
            }
        } else {
            st->eco_count[c] = 0;
        }
        if (target < lo) {
            target = lo;
        }

        if (cur > hi) {
            // Thermal or configured cap: drop at once.
            want[c] = hi;
            st->lower_count[c] = 0;
        } else if (target > cur) {
            want[c] = target;          // up at once
            st->lower_count[c] = 0;
        } else if (target < cur) {
            // Down only after down_ticks quieter samples, to the highest of
            // the targets seen meanwhile.
            if (st->lower_count[c] == 0 || target > st->lower_target[c]) {
                st->lower_target[c] = target;
            }
            if (++st->lower_count[c] >= cfg->down_ticks) {
                want[c] = st->lower_target[c];
                st->lower_count[c] = 0;
            } else {
                want[c] = cur;
            }
        } else {
            want[c] = cur;
            st->lower_count[c] = 0;
        }
    }
}

uint32_t cf_scmi_header(uint32_t protocol, uint32_t message, uint32_t token)
{
    // SCMI message header: id [7:0], type [9:8] (0 = command),
    // protocol [17:10], token [27:18].
    return (message & 0xFFu) | ((protocol & 0xFFu) << 10) | ((token & 0x3FFu) << 18);
}

uint32_t cf_smt_compose(uint32_t *words, uint32_t header, const uint32_t *payload, uint32_t payload_words)
{
    // words[0] = flags (0x10), [1] = length (0x14), [2] = header (0x18),
    // then the payload from 0x1C. Length counts the header and payload.
    words[0] = 0;                                   // polled, no completion interrupt
    words[1] = 4 + 4 * payload_words;
    words[2] = header;
    for (uint32_t i = 0; i < payload_words; ++i) {
        words[3 + i] = payload[i];
    }
    return 3 + payload_words;
}
