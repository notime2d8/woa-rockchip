/*
 * Copyright (c) 2026, Notime2d8
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef RK3588_PERF_H
#define RK3588_PERF_H

#include <stdint.h>

/*
 * GPU and NPU speed for an OS that has no regulator drivers (Windows).
 * See rk3588_perf.c.  Domains: 0 GPU, 1 NPU.
 *
 * RK_SIP_PERF_ENABLE, once, from the normal-world firmware:
 *   x1  the RK806 regulator of vdd_gpu_s0 (rk806.h MASTER_BUCKn)
 *   x2  the one of vdd_gpu_mem_s0, or RK3588_PERF_NO_RAIL where the board
 *       feeds both from x1
 *   x3  the voltage the firmware set both to, uV; the first SET may lower it
 *       to what this chip needs
 *   x4  vdd_npu_s0 in uV, which stays as it is; 0: no NPU control
 * With x1 RK3588_PERF_NO_RAIL, at any time: vdd_npu_s0 is only x4 uV, or 0:
 * not known.  It can only lower what the other call says.
 * RK_SIP_PERF_SET: x1 domain, x2 MHz (exactly an offered rate; the GPU's 800,
 *   900 and 1000 may run up to 5% faster)
 * RK_SIP_PERF_GET: x1 domain
 *   Both return 0 or an RK_SIP_E_* error, then the rate last set in MHz (0:
 *   none), the clock now in MHz, and the supply in uV.
 *   GET with RK3588_PERF_FASTEST added to the domain returns the fastest rate
 *   instead; firmware without it, where the GPU ends at 900, refuses.
 */
#define RK3588_PERF_NO_RAIL	0xffffffffU
#define RK3588_PERF_FASTEST	0x100U

int rk3588_perf_enable(uint32_t gpu_rail, uint32_t gpu_mem_rail,
		       uint32_t gpu_uv, uint32_t npu_uv);
int rk3588_perf_set(uint32_t domain, uint32_t mhz);
int rk3588_perf_get(uint32_t domain, uint32_t *set_mhz, uint32_t *now_mhz,
		    uint32_t *uv);

#endif /* RK3588_PERF_H */
