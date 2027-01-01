/*
 * vdpu383_policy.h - small decisions driver.c makes about a caller's
 * request, as plain C so that tools/drvtest checks them on the host. What
 * a session may do is in vdpu383_check.h (shared with maliwddm); this is
 * the driver's own.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */
#ifndef VDPU383_POLICY_H
#define VDPU383_POLICY_H

/* A decode waits this long when the caller names no time, and never longer
 * than the second: the wait holds the decode gate and cannot be cancelled. */
#define V383_RUN_TIMEOUT_DEFAULT_MS 1000u
#define V383_RUN_TIMEOUT_MAX_MS     10000u

static __inline unsigned v383_run_timeout_ms(unsigned asked)
{
    if (asked == 0)
        return V383_RUN_TIMEOUT_DEFAULT_MS;
    return asked > V383_RUN_TIMEOUT_MAX_MS ? V383_RUN_TIMEOUT_MAX_MS : asked;
}

/*
 * A picture that takes longer than this has hung (Device Parameters
 * HungPictureMs, the base; 0: only the caller's time counts). Rockchip's own
 * driver gives every picture 500 ms (MPP_WORK_TIMEOUT_DELAY), 8K included.
 * A 4K HEVC picture takes 6 ms on the RK3576, so 8K at that rate about 25.
 * On top of the base, so that size alone never decides: 1 ms per 32 KiB of
 * luma past 12 MiB (more than 4096x2304 at 10 bit), and 1 ms per 16 KiB of
 * stream past 1 MiB (a bit rate no real stream has; the decoder's entropy
 * decoder is several times faster). Never more than the caller asked for,
 * and the caller's time when the register file does not say the size.
 */
#define V383_HUNG_DEFAULT_MS    500u
#define V383_HUNG_MIN_MS        200u
#define V383_HUNG_LUMA_FREE     (12u * 1024 * 1024)
#define V383_HUNG_STREAM_FREE   (1024u * 1024)

static __inline unsigned v383_hung_ms(unsigned asked, unsigned base, unsigned long long luma, unsigned stream)
{
    unsigned long long ms = base < V383_HUNG_MIN_MS ? V383_HUNG_MIN_MS : base;

    if (base == 0 || luma == 0)
        return asked;
    if (luma > V383_HUNG_LUMA_FREE)
        ms += (luma - V383_HUNG_LUMA_FREE) >> 15;
    if (stream > V383_HUNG_STREAM_FREE)
        ms += (stream - V383_HUNG_STREAM_FREE) >> 14;
    return ms < asked ? (unsigned)ms : asked;
}

/* The bytes of luma and of stream a register file names; luma 0 when it
 * does not have both registers. VDPU383: 70 (luma plane / 16) and 66;
 * VDPU381: 20 and 16; the AV1 decoder: 4 (width and height in 8 pixels,
 * counted as 10 bit) and 6. */
static __inline unsigned long long v383_run_size(unsigned ip, const unsigned *regs, const unsigned *mask,
                                                 unsigned *stream)
{
    unsigned l = ip == 981 ? 4 : ip == 381 ? 20 : 70, s = ip == 981 ? 6 : ip == 381 ? 16 : 66;

    *stream = 0;
    if (!(mask[l / 32] & (1u << (l % 32))) || !(mask[s / 32] & (1u << (s % 32))))
        return 0;
    *stream = regs[s];
    if (ip == 981)
        return (unsigned long long)((regs[l] >> 19) & 0x1FFF) * ((regs[l] >> 6) & 0x1FFF) * 80;
    return (unsigned long long)regs[l] * 16;
}

/* No picture for this long: the decoder powers down (Device Parameters
 * IdlePowerDownMs). 0: never. At least a second, so that the gap between
 * two pictures of a playing video never does it. */
#define V383_IDLE_DEFAULT_MS    3000u
#define V383_IDLE_MIN_MS        1000u
#define V383_IDLE_MAX_MS        3600000u

static __inline unsigned v383_idle_ms(unsigned setting)
{
    if (setting == 0)
        return 0;
    return setting < V383_IDLE_MIN_MS ? V383_IDLE_MIN_MS : setting > V383_IDLE_MAX_MS ? V383_IDLE_MAX_MS : setting;
}

/* Has the second core gone without a decode for the idle time (0: it never
 * sleeps)? Ticks since its last one, ticks a second. */
static __inline int v383_second_idle(long long ticks, long long freq, unsigned idle_ms)
{
    return idle_ms != 0 && ticks > freq / 1000 * idle_ms;
}

/* A buffer's address is an IO address or a physical one, fixed when it was
 * made. It may be given to the decoder only while the IOMMU is in the same
 * state, which a D0 entry can change. */
static __inline int v383_buffer_usable(int buffer_iova, int iommu_on)
{
    return !buffer_iova == !iommu_on;
}

/* Raw register writes go around the address check of a decode, so they
 * are refused when the device is open to every user (UserAccess). */
static __inline int v383_raw_write_ok(unsigned user_access)
{
    return user_access == 0;
}

/* May a decode start? Not when it would hand IO addresses to a decoder
 * whose paging is off. */
static __inline int v383_paging_ok(int iommu_on, int paging_live)
{
    return !iommu_on || paging_live;
}

/* More page faults than this since a decode started (or since the IOMMU was
 * set up): its interrupt is masked until the decode has been stopped, so a
 * runaway core cannot storm. */
#define V383_MMU_FAULTS_MAX     32u

static __inline int v383_mask_faults(unsigned faults)
{
    return faults > V383_MMU_FAULTS_MAX;
}

#endif /* VDPU383_POLICY_H */
