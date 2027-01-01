/*
 * mshcsdiotest - unit tests for dwcmshc's SDIO decisions
 * (drivers/sd/dwcmshc/mshc_sdio_logic.h), the same header the driver
 * compiles.
 *
 *   mshcsdiotest     exit 0 if every check passes
 *
 * Copyright (c) 2026 Notime2d8
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "../../drivers/sd/dwcmshc/mshc_sdio_logic.h"

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __func__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

static unsigned cmd52(int write, unsigned fn, unsigned addr, unsigned data)
{
    return (write ? 0x80000000u : 0) | (fn << 28) | (addr << 9) | (data & 0xff);
}

static void aborts(void)
{
    unsigned fn;

    CHECK(MshcSdioCmd52IsAbort(cmd52(1, 0, 0x06, 0x01)), "abort of function 1");
    CHECK(MshcSdioCmd52IsAbort(cmd52(1, 0, 0x06, 0x08)), "RES, the I/O reset");
    CHECK(!MshcSdioCmd52IsAbort(cmd52(0, 0, 0x06, 0)), "a read of the register");
    CHECK(!MshcSdioCmd52IsAbort(cmd52(1, 1, 0x06, 0)), "register 6 of function 1");
    CHECK(!MshcSdioCmd52IsAbort(cmd52(1, 0, 0x02, 0x02)), "I/O enable");
    CHECK(!MshcSdioCmd52IsAbort(cmd52(1, 0, 0x10006, 0)), "an address with the same low bits");

    /* what the Nova's driver has always sent, and what is sent before any CMD53 */
    CHECK(MshcSdioAbortArgument(0) == (0x80000000u | (6u << 9) | 1u), "no CMD53 yet");
    for (fn = 0; fn < 8; fn++) {
        /* a CMD53 of this function, every other bit set */
        unsigned arg = MshcSdioAbortArgument((fn << 28) | 0x8FFFFFFFu);

        CHECK(MshcSdioCmd52IsAbort(arg), "function %u: not an abort", fn);
        CHECK((arg & 0xff) == (fn ? fn : 1), "function %u: ASx %u", fn, arg & 0xff);
    }
}

/* A PIO transfer of len bytes both ways, as MshcStartPioTransfer steps it. */
static void transfer(unsigned len, unsigned optimal)
{
    static unsigned char fifo[4096 + 8], buf[4096 + 8];
    unsigned t = MshcPioThresholdWords(len, optimal);
    unsigned dir, i;

    CHECK(t >= 1 && t <= optimal && t * 4 <= len + 3, "%u bytes: threshold %u of %u", len, t, optimal);
    if (len % 4 == 0) {
        /* whole words: the threshold the SD slot always had */
        CHECK(t == (len / 4 < optimal ? len / 4 : optimal), "%u bytes: threshold %u changed", len, t);
    }

    for (dir = 0; dir < 2; dir++) {
        unsigned left = len, at = 0, words = 0, steps = 0;

        for (i = 0; i < sizeof(buf); i++) {
            buf[i] = dir ? (unsigned char)(i * 7 + 1) : 0xEE;
            fifo[i] = dir ? 0xEE : (unsigned char)(i * 7 + 1);
        }
        while (left != 0 && steps <= len) {
            unsigned full, tail, n = MshcPioStep(left, t, &full, &tail);
            unsigned char bounce[4] = { 0 };

            CHECK(n == full * 4 + tail && tail < 4 && n != 0 && n <= left, "%u bytes: step of %u", len, n);
            CHECK(tail == 0 || n == left, "%u bytes: a tail before the end", len);
            if (n == 0 || n > left)
                return;
            if (dir) {
                memcpy(fifo + words * 4, buf + at, full * 4);
                memcpy(bounce, buf + at + full * 4, tail);
                if (tail)
                    memcpy(fifo + (words + full) * 4, bounce, 4);
            } else {
                memcpy(buf + at, fifo + words * 4, full * 4);
                if (tail)
                    memcpy(bounce, fifo + (words + full) * 4, 4);
                memcpy(buf + at + full * 4, bounce, tail);
            }
            words += full + (tail != 0);
            at += n;
            left -= n;
            steps++;
        }
        CHECK(left == 0 && at == len, "%u bytes: %u left", len, left);
        CHECK(words == (len + 3) / 4, "%u bytes: %u FIFO words", len, words);
        CHECK(memcmp(buf, fifo, len) == 0, "%u bytes: data", len);
        CHECK(dir || buf[len] == 0xEE, "%u bytes: read past the buffer's end", len);
    }
}

int main(void)
{
    unsigned len, optimal;

    aborts();
    for (optimal = 1; optimal <= 128; optimal *= 2)
        for (len = 1; len <= 2048; len++)
            transfer(len, optimal);
    CHECK(MshcPioThresholdWords(0, 16) == 1, "no length");
    CHECK(MshcPioThresholdWords(0xFFFFFFFFu, 128) == 128, "the longest length");

    printf("mshcsdiotest: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
