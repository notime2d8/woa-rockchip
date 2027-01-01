/*
 * Copyright (c) 2026, Notime2d8
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef RK3588_CPU_HEAT_H
#define RK3588_CPU_HEAT_H

#include <stdbool.h>
#include <stdint.h>

/*
 * How far a CPU cluster may go while it is hot (rk3588_cppc.c).  One step
 * per CPU_HEAT_PERIOD_MS.  From the trip (85 C, mainline's passive trip) one
 * OPP down a second, 10 C above it the lowest OPP at once, and 7 C below it
 * one OPP up every 5 s.  Without a usable reading for 5 s at most
 * CPU_HEAT_BLIND_MHZ.  The trip can be lowered to test this, never raised.
 */
#define CPU_HEAT_PERIOD_MS	500U
#define CPU_HEAT_TRIP_C		85
#define CPU_HEAT_TRIP_MIN_C	30
#define CPU_HEAT_FAR_C		10
#define CPU_HEAT_COOL_C		7
#define CPU_HEAT_DOWN_TICKS	2U
#define CPU_HEAT_UP_TICKS	10U
#define CPU_HEAT_BLIND_TICKS	10U
#define CPU_HEAT_BLIND_MHZ	1608U

struct cpu_heat {
	uint32_t down;		/* OPPs taken off the top */
	uint32_t hot_ticks;
	uint32_t cool_ticks;
	uint32_t blind_ticks;
};

/* rockchip_thermal.c rk3588_code_table, in mC; false: not a temperature. */
static inline bool cpu_heat_mc(uint32_t code, int32_t *mc)
{
	if (code < 215U || code > 511U) {
		return false;
	}
	if (code <= 285U) {
		*mc = -40000 + (int32_t)(65000U * (code - 215U) / 70U);
	} else if (code <= 350U) {
		*mc = 25000 + (int32_t)(60000U * (code - 285U) / 65U);
	} else if (code <= 395U) {
		*mc = 85000 + (int32_t)(40000U * (code - 350U) / 45U);
	} else {
		*mc = 125000;
	}
	return true;
}

/*
 * One step.  most: OPPs that can be taken off, blind: how many to take off
 * without a reading.  True when h->down changed.
 */
static inline bool cpu_heat_step(struct cpu_heat *h, bool valid, int32_t mc,
				 int32_t trip_c, uint32_t most, uint32_t blind)
{
	uint32_t was = h->down;

	if (!valid) {
		h->hot_ticks = 0U;
		h->cool_ticks = 0U;
		if (h->blind_ticks < CPU_HEAT_BLIND_TICKS) {
			h->blind_ticks++;
		} else if (h->down < blind) {
			h->down = blind;
		}
		return h->down != was;
	}
	h->blind_ticks = 0U;

	if (mc >= (trip_c + CPU_HEAT_FAR_C) * 1000) {
		h->down = most;
		h->hot_ticks = 0U;
		h->cool_ticks = 0U;
	} else if (mc >= trip_c * 1000) {
		h->cool_ticks = 0U;
		if (h->hot_ticks == 0U && h->down < most) {
			h->down++;
		}
		h->hot_ticks = (h->hot_ticks + 1U) % CPU_HEAT_DOWN_TICKS;
	} else if (mc < (trip_c - CPU_HEAT_COOL_C) * 1000 && h->down != 0U) {
		h->hot_ticks = 0U;
		if (++h->cool_ticks >= CPU_HEAT_UP_TICKS) {
			h->down--;
			h->cool_ticks = 0U;
		}
	} else {
		h->hot_ticks = 0U;
		h->cool_ticks = 0U;
	}

	return h->down != was;
}

#endif /* RK3588_CPU_HEAT_H */
