/*
 * Copyright (c) 2026, Notime2d8
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

/*
 * RK3588 GPU and NPU speed for an OS that has no regulator drivers.
 *
 * Under Linux devfreq moves the clock (SCMI) and the supply (RK806 on SPI2)
 * together.  An ACPI OS is given neither the PMIC nor its bus, and BL31
 * already owns both, so one call here does the whole step: supply up before
 * a faster clock, clock down before a lower supply.
 *
 * Up to 750 MHz the clock is a PLL divided down, so it is exact.  800, 900
 * and 1000 MHz come from the PVTPLL, a ring oscillator whose rate follows the
 * supply and the chip.
 *
 * The GPU's works as under the vendor kernel: the ring always has TF-A's
 * length, and a measurement at the first call says how fast the chip is and
 * so which of six supplies brings the ring to a rate, a little above it (1018
 * MHz for 1000 on an Indiedroid Nova).
 *
 * The NPU's supply is fixed, so its ring is made longer until it measures no
 * more than was asked for, before the NPU gets it.  Its rate is counted at
 * NPU GRF 0x50 (the vendor kernel's rockchip,pvtm-offset); TF-A's table says
 * 0x24, which reads 0.
 *
 * Both also have a memory read margin that belongs to the supply: it is set
 * as in the vendor kernel, before the supply goes down and after it went up.
 *
 * The GPU's supply never goes below what 800 MHz needs: the OS's graphics
 * driver puts the GPU back on its own 750 MHz whenever it restarts, without
 * telling anyone, and that has to be safe at any moment.  The NPU's
 * supply (an RK8602 on an I2C bus the OS drives) is not touched at all; only
 * the rates it is high enough for are accepted.
 *
 * Off until the normal-world firmware names the board's regulators
 * (RK_SIP_PERF_ENABLE).  The first call counts; later ones are refused, so
 * the OS cannot point this at another regulator.
 */

#include <errno.h>
#include <stdbool.h>

#include <drivers/delay_timer.h>
#include <drivers/rk806/rk806.h>
#include <lib/mmio.h>
#include <lib/spinlock.h>
#include <lib/utils_def.h>
#include <platform_def.h>

#include <plat_private.h>
#include <rockchip_sip_svc.h>
#include <soc.h>

#include "rk3588_clk.h"
#include "rk3588_cppc.h"
#include "rk3588_cpu_heat.h"
#include "rk3588_perf.h"

/* The highest voltage of any GPU operating point */
#define PERF_UV_MAX		850000U
#define PERF_UV_MIN		675000U

/*
 * How fast the chip is, as the vendor kernel finds it (rk3588s.dtsi
 * gpu_opp_table, rockchip_opp_select.c): what the ring at its shortest counts
 * at 750 mV, brought to 25 C, and one supply step less for every limit it
 * reaches.  The count moves by a few MHz: a chip that close to a limit is
 * taken for the slower kind.
 */
static const uint16_t perf_level_mhz[] = { 816U, 836U, 861U, 886U, 911U };
#define PERF_LEVEL_UV		750000U
#define PERF_LEVEL_US		1100U
#define PERF_LEVEL_READS	8U
#define PERF_LEVEL_SPARE_MHZ	5
#define PERF_LEVEL_STEP_UV	12500U
#define PERF_LEVEL_UV_MIN	700000U
#define PERF_LEVEL_UNKNOWN	UINT32_MAX
#define PERF_LEVEL_REF_C	25
/* Below this no GPU supply is lower than PERF_LEVEL_UV (rockchip,low-temp) */
#define PERF_COLD_C		15
/* TSADC_DATA of the GPU's channel, as EDK2 leaves it: sampling by itself */
#define PERF_GPU_TSADC		(0xfec00000U + 0x2cU + 5U * 4U)
#define PERF_TSADC_MASK		0x1ffU

/* As rk3588_cppc.c: slower than the board's setting, to be on the safe side */
#define PERF_SLEW_UV_PER_US	3125U
#define PERF_SETTLE_US		20U

/* PMU_REPAIR_STATUS: 1 = the domain is on (mainline pm-domains.c) */
#define PERF_REPAIR_STATUS	(0xfd8d8000U + 0x290U)

/* GRF registers, as rk3588_clk.c reads them */
#define PERF_GPU_PVTPLL_STATUS	(GPUGRF_BASE + 0x18U)
#define PERF_GPU_PVTPLL		(GPUGRF_BASE + 0x00U)
#define PERF_NPU_PVTPLL_STATUS	(NPUGRF_BASE + 0x50U)
#define PERF_NPU_PVTPLL		(NPUGRF_BASE + 0x0cU)
/* from the ring's first register */
#define PERF_PVTPLL_CON0_L	0x00U
#define PERF_PVTPLL_CON0_H	0x04U
#define PERF_PVTPLL_CON1	0x08U
#define PERF_PVTPLL_CON2	0x0cU

/*
 * Memory read margin, [4:2] of three NPU GRF registers (rknpu_devfreq.c) and
 * of two GPU GRF ones (mali_kbase_config_rk.c)
 */
#define PERF_NPU_MARGIN		(NPUGRF_BASE + 0x00U)
#define PERF_GPU_MARGIN		(GPUGRF_BASE + 0x24U)
#define PERF_MARGIN_SHIFT	2U
#define PERF_MARGIN_MASK	(0x7U << PERF_MARGIN_SHIFT)
/* CLKGATE_CON(29): pclk_npu_root and pclk_npu_grf, 1 = off */
#define PERF_NPU_GRF_GATE_REG	(CRU_BASE + 0x800U + 29U * 4U)
#define PERF_NPU_GRF_GATES	(WMSK_BIT(4) | WMSK_BIT(13))

/* The ring: TF-A's length for these rates, and the register's limit */
#define PERF_RING_SHORTEST	12U
#define PERF_RING_LONGEST	0x3fU
/* The NPU's speeds up a little as the chip cools */
#define PERF_RING_SPARE_MHZ	8U
/* The GPU's may be this part of a rate above it: the vendor's are up to 3% */
#define PERF_RING_OVER		20U
/* The rate is counted over 1 us */
#define PERF_RING_MEASURE_US	5U
/*
 * The NPU's count at 0x50: rockchip,pvtm-sample-time.  Read earlier it may
 * still be the last setting's.  Two reads this far apart must agree.
 */
#define PERF_NPU_MEASURE_US	1100U
#define PERF_NPU_AGREE_MHZ	10U
#define PERF_NPU_TRIES		3U
/* A supply going down is drained by the load alone */
#define PERF_DRAIN_US		200U

#define PERF_GPLL_MHZ		1188U
#define PERF_CPLL_MHZ		1500U

#define PERF_MUX_GPLL		0U
#define PERF_MUX_CPLL		1U
#define PERF_PVTPLL		0xffU

struct perf_opp {
	uint32_t mhz;
	uint32_t uv;
	uint8_t mux;
	uint8_t div;
};

static const struct perf_opp perf_opps[] = {
	{ 300, 675000, PERF_MUX_GPLL, 4 },	/* 297 */
	{ 400, 675000, PERF_MUX_GPLL, 3 },	/* 396 */
	{ 600, 675000, PERF_MUX_GPLL, 2 },	/* 594 */
	{ 750, 750000, PERF_MUX_CPLL, 2 },	/* 750, the vendor's 800 */
	{ 800, 750000, PERF_PVTPLL, 0 },
	{ 900, 800000, PERF_PVTPLL, 0 },
	{ 1000, 850000, PERF_PVTPLL, 0 },
};

#define PERF_OPP_PARK	2U

struct perf_domain {
	uint32_t repair_bit;
	/* mux and divider of the PLL path */
	uintptr_t sel_reg;
	uint32_t mux_shift;
	uint32_t div_shift;
	/* 1 = on the PVTPLL */
	uintptr_t pvt_reg;
	uint32_t pvt_bit;
	uintptr_t ring;
	uintptr_t ring_status;
	/* its first memory read margin register, and how many it has */
	uintptr_t margin;
	uint32_t margin_regs;

	bool offered;
	bool fixed_uv;		/* the NPU */
	uint32_t max_mhz;
	uint32_t uv_floor;
	uint32_t uv;
	uint32_t set_mhz;
};

static struct perf_domain perf_domains[] = {
	{
		.repair_bit = BIT_32(1),
		.sel_reg = CRU_BASE + CRU_CLKSEL_CON(158),
		.mux_shift = 5, .div_shift = 0,
		.pvt_reg = CRU_BASE + CRU_CLKSEL_CON(158), .pvt_bit = 14,
		.ring = PERF_GPU_PVTPLL, .ring_status = PERF_GPU_PVTPLL_STATUS,
		.margin = PERF_GPU_MARGIN, .margin_regs = 2U,
		.max_mhz = 1000U,
	},
	{
		.repair_bit = BIT_32(2),
		.sel_reg = CRU_BASE + CRU_CLKSEL_CON(73),
		.mux_shift = 7, .div_shift = 2,
		.pvt_reg = CRU_BASE + CRU_CLKSEL_CON(74), .pvt_bit = 0,
		.ring = PERF_NPU_PVTPLL, .ring_status = PERF_NPU_PVTPLL_STATUS,
		.margin = PERF_NPU_MARGIN, .margin_regs = 3U,
		.fixed_uv = true,
		.max_mhz = 1000U,
	},
};

static spinlock_t perf_lock;
static bool perf_enabled;
static uint32_t perf_level = PERF_LEVEL_UNKNOWN;
static uint32_t perf_rail[2];
static uint32_t perf_npu_limit_uv = UINT32_MAX;

static bool perf_powered(const struct perf_domain *d)
{
	return (mmio_read_32(PERF_REPAIR_STATUS) & d->repair_bit) != 0U;
}

static bool perf_on_pvtpll(const struct perf_domain *d)
{
	return (mmio_read_32(d->pvt_reg) & BIT_32(d->pvt_bit)) != 0U;
}

/* [13:0] the ring's rate in MHz */
static uint32_t perf_ring_mhz(const struct perf_domain *d)
{
	return mmio_read_32(d->ring_status) & 0x3fffU;
}

static uint32_t perf_now_mhz(const struct perf_domain *d)
{
	uint32_t sel, div;

	if (perf_on_pvtpll(d)) {
		return perf_ring_mhz(d);
	}

	sel = mmio_read_32(d->sel_reg);
	div = ((sel >> d->div_shift) & 0x1fU) + 1U;
	switch ((sel >> d->mux_shift) & 0x7U) {
	case PERF_MUX_GPLL:
		return PERF_GPLL_MHZ / div;
	case PERF_MUX_CPLL:
		return PERF_CPLL_MHZ / div;
	default:
		return 0U;	/* a PLL nobody here selects */
	}
}

static void perf_write_div(const struct perf_domain *d, uint32_t div)
{
	mmio_write_32(d->sel_reg, BITS_WITH_WMASK(div - 1U, 0x1fU, d->div_shift));
}

/*
 * To a PLL divided down.  The mux and the divider do not change on the same
 * edge, so the divider first goes to the larger of the two: no state on the
 * way is faster than the faster end.
 */
static void perf_to_pll(const struct perf_domain *d, const struct perf_opp *opp)
{
	uint32_t old = ((mmio_read_32(d->sel_reg) >> d->div_shift) & 0x1fU) + 1U;

	perf_write_div(d, MAX(old, (uint32_t)opp->div));
	udelay(1);
	mmio_write_32(d->sel_reg, BITS_WITH_WMASK((uint32_t)opp->mux, 0x7U, d->mux_shift));
	udelay(1);
	perf_write_div(d, opp->div);
	udelay(1);
	mmio_write_32(d->pvt_reg, WMSK_BIT(d->pvt_bit));
	udelay(1);
}

/*
 * The memory read margin for a supply, the vendor kernel's
 * volt-mem-read-margin.  Its registers have no write mask.
 */
static int perf_margin(const struct perf_domain *d, uint32_t uv)
{
	uint32_t margin = (uv >= 855000U) ? 1U : (uv >= 765000U) ? 2U : 3U;
	uint32_t i, val;

	for (i = 0U; i < d->margin_regs; i++) {
		val = mmio_read_32(d->margin + 4U * i) & ~PERF_MARGIN_MASK;
		val |= margin << PERF_MARGIN_SHIFT;
		mmio_write_32(d->margin + 4U * i, val);
		if ((mmio_read_32(d->margin + 4U * i) & PERF_MARGIN_MASK) !=
		    (margin << PERF_MARGIN_SHIFT)) {
			return -EIO;
		}
	}

	return 0;
}

/* The rate of a ring just started or changed; 0: it cannot be trusted */
static uint32_t perf_ring_count(const struct perf_domain *d)
{
	uint32_t a, b, i;

	if (!d->fixed_uv) {
		udelay(PERF_RING_MEASURE_US);
		a = perf_ring_mhz(d);
		udelay(PERF_RING_MEASURE_US);
		b = perf_ring_mhz(d);
		return (MIN(a, b) == 0U) ? 0U : MAX(a, b);
	}

	for (i = 0U; i < PERF_NPU_TRIES; i++) {
		udelay(PERF_NPU_MEASURE_US);
		a = perf_ring_mhz(d);
		udelay(PERF_NPU_MEASURE_US);
		b = perf_ring_mhz(d);
		if (MIN(a, b) != 0U && MAX(a, b) - MIN(a, b) <= PERF_NPU_AGREE_MHZ) {
			return MAX(a, b);
		}
	}

	return 0U;
}

/* The most a ring may count for a rate */
static uint32_t perf_ring_most(const struct perf_domain *d, uint32_t mhz)
{
	return d->fixed_uv ? mhz - PERF_RING_SPARE_MHZ :
			     mhz + mhz / PERF_RING_OVER;
}

static void perf_ring_start(const struct perf_domain *d, uint32_t length)
{
	mmio_write_32(d->ring + PERF_PVTPLL_CON2, 0x00040000U);	/* gating interval */
	mmio_write_32(d->ring + PERF_PVTPLL_CON0_L, BITS_WITH_WMASK(1U, 0x7U, 8));
	mmio_write_32(d->ring + PERF_PVTPLL_CON0_H, BITS_WITH_WMASK(length, 0x3fU, 0));
	mmio_write_32(d->ring + PERF_PVTPLL_CON1, 24U);		/* count for 1 us */
	mmio_write_32(d->ring + PERF_PVTPLL_CON0_L, BITS_WITH_WMASK(1U, 0x1U, 1));
	mmio_write_32(d->ring + PERF_PVTPLL_CON0_L, BITS_WITH_WMASK(1U, 0x1U, 0));
}

/*
 * The next length to try.  The GPU's go one by one; the NPU's take over 2 ms
 * each, so it goes to one short of where the rate should fit (it goes with
 * 1 / (length + 5), measured on the GPU's), and one by one from there.
 */
static uint32_t perf_next_length(const struct perf_domain *d, uint32_t length,
				 uint32_t now, uint32_t mhz)
{
	uint32_t fit;

	if (!d->fixed_uv) {
		return length + 1U;
	}

	fit = (length + 5U) * now / (mhz - PERF_RING_SPARE_MHZ);
	return MAX(length + 1U, (fit > 6U) ? fit - 6U : 0U);
}

/*
 * To the ring, at the supply it will run with.  The GPU or NPU is on a PLL
 * meanwhile, so it never sees a rate that is too high.  The GPU's first
 * length fits unless the chip could not be measured.
 */
static int perf_to_ring(const struct perf_domain *d, uint32_t mhz)
{
	uint32_t length, now;

	for (length = PERF_RING_SHORTEST; length <= PERF_RING_LONGEST;
	     length = perf_next_length(d, length, now, mhz)) {
		perf_ring_start(d, length);
		now = perf_ring_count(d);
		if (now == 0U) {
			break;		/* it does not run */
		}
		if (now <= perf_ring_most(d, mhz)) {
			mmio_write_32(d->pvt_reg, BIT_WITH_WMSK(d->pvt_bit));
			udelay(1);
			if (!d->fixed_uv) {
				return 0;
			}
			/* and once more with the load on it */
			now = perf_ring_count(d);
			if (now != 0U && now <= mhz) {
				return 0;
			}
			mmio_write_32(d->pvt_reg, WMSK_BIT(d->pvt_bit));
			udelay(1);
			break;
		}
	}

	return -EIO;
}

/* The supply, and the margin for the lower one of the old and the new first */
static int perf_set_supply(struct perf_domain *d, uint32_t uv)
{
	uint32_t i;
	int ret;

	ret = perf_margin(d, MIN(uv, d->uv));
	if (ret != 0 || uv == d->uv) {
		return ret;
	}

	for (i = 0U; i < ARRAY_SIZE(perf_rail); i++) {
		if (perf_rail[i] == RK3588_PERF_NO_RAIL) {
			continue;
		}
		ret = rk3588_board_rk806_set_voltage(perf_rail[i], uv);
		if (ret != 0) {
			/* The old voltage or the new one: count on the lower. */
			d->uv = MIN(d->uv, uv);
			return ret;
		}
	}

	if (uv > d->uv) {
		udelay((uv - d->uv) / PERF_SLEW_UV_PER_US + PERF_SETTLE_US);
	} else {
		udelay(PERF_DRAIN_US);
	}
	d->uv = uv;
	return perf_margin(d, uv);
}

/* The GPU's temperature; without a reading the one that changes nothing */
static int32_t perf_gpu_c(void)
{
	int32_t mc;

	return cpu_heat_mc(mmio_read_32(PERF_GPU_TSADC) & PERF_TSADC_MASK, &mc) ?
	       mc / 1000 : PERF_LEVEL_REF_C;
}

/*
 * Once, with the GPU on a PLL rate that any supply here allows: how fast the
 * chip is.  A ring that does not run leaves the highest supplies.
 */
static void perf_find_level(struct perf_domain *d)
{
	uint32_t now, least = UINT32_MAX, i;
	int32_t mhz;

	if (d->fixed_uv || perf_level != PERF_LEVEL_UNKNOWN ||
	    perf_set_supply(d, PERF_LEVEL_UV) != 0) {
		return;
	}

	perf_ring_start(d, PERF_RING_SHORTEST);
	for (i = 0U; i < PERF_LEVEL_READS; i++) {
		udelay(PERF_LEVEL_US);
		now = perf_ring_mhz(d);
		least = MIN(least, now);
	}

	mhz = (int32_t)least - PERF_LEVEL_SPARE_MHZ -
	      (perf_gpu_c() - PERF_LEVEL_REF_C) * 135 / 1000;	/* rockchip,pvtm-temp-prop */

	perf_level = 0U;
	while (perf_level < ARRAY_SIZE(perf_level_mhz) &&
	       mhz >= (int32_t)perf_level_mhz[perf_level]) {
		perf_level++;
	}
	d->uv_floor = MIN(d->uv_floor, PERF_LEVEL_UV - perf_level * PERF_LEVEL_STEP_UV);
	d->uv_floor = MAX(d->uv_floor, PERF_LEVEL_UV_MIN);
}

/* The supply of an operating point on this chip */
static uint32_t perf_opp_uv(const struct perf_domain *d, const struct perf_opp *opp)
{
	uint32_t uv = opp->uv;

	if (d->fixed_uv) {
		return d->uv;
	}
	if (opp->uv >= PERF_LEVEL_UV && perf_level != PERF_LEVEL_UNKNOWN) {
		uv = MAX(uv - perf_level * PERF_LEVEL_STEP_UV, PERF_LEVEL_UV_MIN);
	}
	if (perf_gpu_c() < PERF_COLD_C) {
		uv = MAX(uv, PERF_LEVEL_UV);
	}

	return MAX(uv, d->uv_floor);
}

static struct perf_domain *perf_domain_get(uint32_t domain)
{
	if (!perf_enabled || domain >= ARRAY_SIZE(perf_domains) ||
	    !perf_domains[domain].offered) {
		return NULL;
	}

	return &perf_domains[domain];
}

int rk3588_perf_set(uint32_t domain, uint32_t mhz)
{
	const struct perf_opp *opp = NULL;
	struct perf_domain *d;
	uint32_t uv, i;
	int ret;

	d = perf_domain_get(domain);
	if (d == NULL) {
		return RK_SIP_E_NOT_SUPPORTED;
	}

	for (i = 0U; i < ARRAY_SIZE(perf_opps); i++) {
		if (perf_opps[i].mhz == mhz) {
			opp = &perf_opps[i];
		}
	}
	if (opp == NULL || mhz > d->max_mhz ||
	    (d->fixed_uv && opp->uv > d->uv)) {
		return RK_SIP_E_INVALID_PARAM;
	}

	spin_lock(&perf_lock);

	/* The PVTPLL is in the domain: touching it without power hangs. */
	if (!perf_powered(d)) {
		ret = -EIO;
		goto out;
	}
	if (d->fixed_uv) {
		/* ... and its GRF without the bus clock */
		mmio_write_32(PERF_NPU_GRF_GATE_REG, PERF_NPU_GRF_GATES);
	}

	if (opp->mux == PERF_PVTPLL ||
	    (!d->fixed_uv && perf_level == PERF_LEVEL_UNKNOWN)) {
		/* A PLL rate that any supply here allows, to use the ring. */
		perf_to_pll(d, &perf_opps[PERF_OPP_PARK]);
		d->set_mhz = perf_opps[PERF_OPP_PARK].mhz;
		perf_find_level(d);
	}

	uv = perf_opp_uv(d, opp);
	if (opp->mux == PERF_PVTPLL) {
		ret = perf_set_supply(d, uv);
		if (ret == 0) {
			ret = perf_to_ring(d, mhz);
		}
		if (ret == 0) {
			d->set_mhz = mhz;
		}
		goto out;
	}

	if (uv > d->uv) {
		ret = perf_set_supply(d, uv);
		if (ret != 0) {
			goto out;
		}
	} else {
		/* These rates also run with the margin the reset left. */
		(void)perf_margin(d, d->uv);
	}
	perf_to_pll(d, opp);
	d->set_mhz = mhz;
	ret = 0;
	/* A supply that stays too high is no reason to report a failure. */
	if (uv < d->uv) {
		(void)perf_set_supply(d, uv);
	}

out:
	spin_unlock(&perf_lock);
	return (ret == 0) ? RK_SIP_E_SUCCESS : RK_SIP_E_INVALID_PARAM;
}

int rk3588_perf_get(uint32_t domain, uint32_t *set_mhz, uint32_t *now_mhz,
		    uint32_t *uv)
{
	struct perf_domain *d = perf_domain_get(domain & ~RK3588_PERF_FASTEST);

	if (d == NULL) {
		return RK_SIP_E_NOT_SUPPORTED;
	}
	if ((domain & RK3588_PERF_FASTEST) != 0U) {
		*set_mhz = d->max_mhz;
		return RK_SIP_E_SUCCESS;
	}

	spin_lock(&perf_lock);
	*set_mhz = d->set_mhz;
	*now_mhz = perf_powered(d) ? perf_now_mhz(d) : 0U;
	*uv = d->uv;
	spin_unlock(&perf_lock);
	return RK_SIP_E_SUCCESS;
}

static bool perf_rail_ok(uint32_t rail)
{
	return (rail & ~REGULATOR_ID_MASK) == (MASTER | BUCK) &&
	       (rail & REGULATOR_ID_MASK) < 10U;
}

int rk3588_perf_enable(uint32_t gpu_rail, uint32_t gpu_mem_rail,
		       uint32_t gpu_uv, uint32_t npu_uv)
{
	struct perf_domain *d = &perf_domains[1];
	int ret = RK_SIP_E_INVALID_PARAM;

	spin_lock(&perf_lock);
	if (gpu_rail == RK3588_PERF_NO_RAIL) {
		/* Before or after the call below: the NPU's supply is lower. */
		d->uv = MIN(d->uv, npu_uv);
		d->offered = d->offered && d->uv >= PERF_UV_MIN;
		perf_npu_limit_uv = MIN(perf_npu_limit_uv, npu_uv);
		spin_unlock(&perf_lock);
		return RK_SIP_E_SUCCESS;
	}
	npu_uv = MIN(npu_uv, perf_npu_limit_uv);
	if (!perf_enabled && perf_rail_ok(gpu_rail) &&
	    (gpu_mem_rail == RK3588_PERF_NO_RAIL || perf_rail_ok(gpu_mem_rail)) &&
	    gpu_uv >= PERF_UV_MIN && gpu_uv <= PERF_UV_MAX) {
		perf_rail[0] = gpu_rail;
		perf_rail[1] = gpu_mem_rail;
		perf_domains[0].offered = true;
		perf_domains[0].uv = gpu_uv;
		perf_domains[0].uv_floor = gpu_uv;
		perf_domains[1].offered = npu_uv >= PERF_UV_MIN && npu_uv <= 950000U;
		perf_domains[1].uv = npu_uv;
		perf_enabled = true;
		ret = RK_SIP_E_SUCCESS;
	}
	spin_unlock(&perf_lock);
	return ret;
}
