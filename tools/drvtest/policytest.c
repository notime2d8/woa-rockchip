/*
 * policytest.c - the small decisions drivers make about what a caller, a
 * signal or a descriptor says: vdpu383_policy.h, hdmirx_guard.h and
 * dwc_eqos/rxlength.h.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <stdio.h>
#include <string.h>
#include "../../drivers/video/vdpu383/vdpu383_policy.h"
/* Two drivers this tree does not carry: their checks run where the headers exist. */
#if __has_include("../../drivers/video/rk3xhdmirx/hdmirx_guard.h")
#include "../../drivers/video/rk3xhdmirx/hdmirx_guard.h"
#define HAVE_HDMIRX 1
#endif
#if __has_include("../../drivers/net/dwc_eqos/rxlength.h")
#include "../../drivers/net/dwc_eqos/rxlength.h"
#define HAVE_EQOS 1
#endif

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

int main(void)
{
    const unsigned long p1080 = 1920ul << 16 | 1080, p2160 = 3840ul << 16 | 2160;

    CHECK(v383_run_timeout_ms(0) == 1000 && v383_run_timeout_ms(200) == 200);
    CHECK(v383_run_timeout_ms(10001) == 10000 && v383_run_timeout_ms(0xFFFFFFFFu) == 10000);
    /* a hung picture: 500 ms up to 4K, more for 8K and huge streams, never more than asked */
    CHECK(v383_hung_ms(2000, 500, 3840ull * 2160, 200000) == 500);
    CHECK(v383_hung_ms(2000, 500, 4096ull * 2304 * 5 / 4, 1u << 20) == 500);
    CHECK(v383_hung_ms(2000, 500, 7680ull * 4320, 1u << 20) == 1128 && v383_hung_ms(1000, 500, 7680ull * 4320, 0) == 1000);
    CHECK(v383_hung_ms(2000, 500, 3840ull * 2160, 9u << 20) == 1012);
    CHECK(v383_hung_ms(2000, 500, ~0ull, 0xFFFFFFFFu) == 2000 && v383_hung_ms(200, 500, 100, 0) == 200);
    CHECK(v383_hung_ms(2000, 0, 100, 0) == 2000 && v383_hung_ms(2000, 500, 0, 0) == 2000);
    CHECK(v383_hung_ms(2000, 1, 100, 0) == 200);
    {
        unsigned regs[384] = { 0 }, mask[12] = { 0 }, len;

        CHECK(v383_run_size(383, regs, mask, &len) == 0 && len == 0);
        memset(mask, 0xFF, sizeof(mask));
        regs[70] = 3840 * 2160 / 16, regs[66] = 7;
        regs[20] = 1920 * 1088 / 16, regs[16] = 8;
        regs[4] = 480u << 19 | 270u << 6, regs[6] = 9;
        CHECK(v383_run_size(383, regs, mask, &len) == 3840 * 2160 && len == 7);
        CHECK(v383_run_size(381, regs, mask, &len) == 1920 * 1088 && len == 8);
        CHECK(v383_run_size(981, regs, mask, &len) == 3840 * 2160 * 5 / 4 && len == 9);
    }
    CHECK(v383_idle_ms(0) == 0 && v383_idle_ms(1) == 1000 && v383_idle_ms(3000) == 3000);
    CHECK(v383_idle_ms(0xFFFFFFFFu) == 3600000);
    CHECK(v383_second_idle(30000001, 10000000, 3000) && !v383_second_idle(30000000, 10000000, 3000));
    CHECK(!v383_second_idle(1ll << 60, 10000000, 0));
    CHECK(v383_buffer_usable(1, 1) && v383_buffer_usable(0, 0));
    CHECK(!v383_buffer_usable(1, 0) && !v383_buffer_usable(0, 1));
    CHECK(v383_raw_write_ok(0) && !v383_raw_write_ok(1) && !v383_raw_write_ok(2));
    CHECK(v383_paging_ok(0, 0) && v383_paging_ok(1, 1) && !v383_paging_ok(1, 0));

    /* a core that faults on after the first fault ended the wait: masked */
    CHECK(!v383_mask_faults(1) && !v383_mask_faults(32) && v383_mask_faults(33) && v383_mask_faults(0x80000000u));

#ifdef HAVE_HDMIRX
    CHECK(hrx_same_picture(p1080, 0x20, p1080, 0x20));
    CHECK(!hrx_same_picture(p2160, 0x20, p1080, 0x20));             /* size */
    CHECK(!hrx_same_picture(p1080, 0x22, p1080, 0x20));             /* RGB to 4:4:4 */
    CHECK(!hrx_same_picture(p1080, 0xA0, p1080, 0x20));             /* interlaced */
    CHECK(hrx_same_picture(p1080, 0x28, p1080, 0x20));              /* only the depth */
    CHECK(hrx_same_picture(p1080, 0x1020, p1080, 0x20));            /* bits that are not the picture */
    CHECK(hrx_format_known(0x23) && !hrx_format_known(4) && !hrx_format_known(7));
#else
    (void)p1080; (void)p2160;
#endif

#ifdef HAVE_EQOS
    CHECK(!RxPacketLengthOk(0, 1528) && !RxPacketLengthOk(3, 1528) && !RxPacketLengthOk(4, 1528));
    CHECK(RxPacketLengthOk(5, 1528) && RxPacketLengthOk(64, 1528) && RxPacketLengthOk(1532, 1528));
    CHECK(!RxPacketLengthOk(1533, 1528) && !RxPacketLengthOk(0x7FFF, 9024));
#endif

    printf("policytest: %d failed\n", failures);
    return failures != 0;
}
