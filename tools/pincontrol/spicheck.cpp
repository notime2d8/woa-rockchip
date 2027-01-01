// SPDX-License-Identifier: BSD-2-Clause-Patent
// spicheck: the header's SPI bus. Without a wire it reads the pins as GPIOs
// while the bus sends slowly and decodes the bits, and times long transfers
// to measure the clock. With "wire" (pins 19 and 21 joined) it also compares
// what comes back. Exit code 0: passed.
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "pins.h"
#include "spi.h"

static int g_bad;
static void Result(bool ok, const char *what) { printf("%s  %s\n", ok ? "PASS" : "FAIL", what); g_bad += !ok; }

static SpiIo *g_io;
static const unsigned char kSent[4] = { 0xA5, 0x0F, 0x81, 0x6C };
static volatile long g_done;
static bool g_ok;
static DWORD WINAPI Send(void *)
{
    g_ok = g_io->Write(kSent, sizeof kSent);
    InterlockedExchange(&g_done, 1);
    return 0;
}

struct Sample { LONGLONG at; bool clock, data, select; };

// Sends four bytes at 3.1 kHz (a bit lasts 320 us) and watches the pins.
static bool Watch(Backend *pins, int mode, char *words, size_t size)
{
    static Sample samples[200000];
    const int clock = g_board->header[kSpiClock - 1].app, data = g_board->header[kSpiMosi - 1].app, select = g_board->header[g_board->spiSelect - 1].app;
    LARGE_INTEGER frequency, now;
    QueryPerformanceFrequency(&frequency);
    if (!g_io->Open(mode, 3100)) { strcpy_s(words, size, "the bus did not open"); return false; }
    g_done = 0;
    g_ok = false;
    HANDLE thread = CreateThread(nullptr, 0, Send, nullptr, 0, nullptr);
    if (!thread) { g_io->Close(); strcpy_s(words, size, "no thread"); return false; }
    int count = 0;
    bool read = true;
    for (int after = 0; count < (int)ARRAYSIZE(samples) && after < 20 && read; after += g_done != 0) {
        Sample &s = samples[count++];
        read = pins->Read(clock, &s.clock) && pins->Read(data, &s.data) && pins->Read(select, &s.select);
        QueryPerformanceCounter(&now);
        s.at = now.QuadPart;
    }
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    g_io->Close();
    if (!read || !g_ok) { strcpy_s(words, size, read ? "the bus did not send" : "a pin could not be read"); return false; }

    const bool idle = mode >= 2, second = mode & 1;
    unsigned char got[8] = {};
    int bits = 0, edges = 0, first = -1, last = -1;
    LONGLONG gap = 0;
    for (int i = 0; i < count; i++) {
        if (!samples[i].select) { if (first < 0) first = i; last = i; }
        if (!i || samples[i].clock == samples[i - 1].clock || samples[i].select) continue;
        const bool leading = samples[i].clock != idle;
        edges++;
        if (leading == !second && bits < 64) {    // the edge at which a device takes the bit
            got[bits / 8] |= (unsigned char)(samples[i].data << (7 - bits % 8));
            bits++;
        }
    }
    for (int i = max(first, 1); i <= last; i++) gap = max(gap, samples[i].at - samples[i - 1].at);
    const int gapUs = (int)(gap * 1000000 / frequency.QuadPart);
    const double bit = first >= 0 && last > first ? (samples[last].at - samples[first].at) * 1e6 / (double)frequency.QuadPart / 33 : 0;
    const bool same = bits == 32 && !memcmp(got, kSent, 4), quiet = samples[count - 1].clock == idle && samples[count - 1].select;
    sprintf_s(words, size, "mode %d on the pins: %d bits, %02X %02X %02X %02X, about %.0f us a bit, clock rests %s, select %s; slowest look %d us",
              mode, bits, got[0], got[1], got[2], got[3], bit, samples[count - 1].clock ? "high" : "low",
              first < 0 ? "never low" : quiet ? "low only while sending" : "not released", gapUs);
    (void)edges;
    return same && quiet && first >= 0;
}

int main(int argc, char **argv)
{
    ChooseBoard();
    const bool wire = argc > 1 && !strcmp(argv[1], "wire");
    char words[300];
    g_io = CreateWindowsSpi();
    if (g_io->State() != SpiState::Ready) {
        printf("FAIL  %s\n", g_io->State() == SpiState::None ? "no SPI bus in the firmware's tables" : "Windows does not offer the bus (driver?)");
        return 1;
    }
    SpiInfo info;
    const bool known = g_io->Info(&info);
    sprintf_s(words, "bus %ls: %d select line, %d Hz to %d Hz", g_board->spi, info.selects, info.slowest, info.fastest);
    Result(known && info.selects == 1 && info.slowest == 3100 && info.fastest == 50000000, words);

    static unsigned char out[4096], in[4096];
    for (int i = 0; i < 4096; i++) out[i] = (unsigned char)(i * 167 + (i >> 8) + 13);
    LARGE_INTEGER frequency, start, end;
    QueryPerformanceFrequency(&frequency);
    for (int hz : { 100000, 1000000, 4000000, 10000000, 25000000, 50000000 }) {
        const int size = hz == 100000 ? 1024 : 4096;
        bool ok = g_io->Open(0, hz);
        QueryPerformanceCounter(&start);
        ok = ok && g_io->Write(out, size);
        QueryPerformanceCounter(&end);
        g_io->Close();
        const double ms = (end.QuadPart - start.QuadPart) * 1000.0 / (double)frequency.QuadPart, wanted = size * 8000.0 / hz;
        // Never faster than asked; slow ones measure the clock itself.
        const bool right = ok && ms > wanted * 0.99 && (hz > 1000000 || ms < wanted * 1.06);
        sprintf_s(words, "%8d Hz: %d bytes in %.2f ms, %.2f on a perfect clock%s", hz, size, ms, wanted, ok ? "" : ", refused");
        Result(right, words);
    }

    Backend *pins = CreateWindowsBackend();
    int opened = 0;
    const int watched[] = { kSpiClock, kSpiMosi, g_board->spiSelect };
    if (pins)
        for (int pin : watched) opened += pins->Open(g_board->header[pin - 1].app) == OpenOk;
    sprintf_s(words, "pins 19, 23 and %d can be read while they are the bus", g_board->spiSelect);
    Result(opened == 3, words);
    if (opened == 3) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        for (int mode = 0; mode < 4; mode++) {
            bool ok = false;
            for (int attempt = 0; attempt < 5 && !ok; attempt++) ok = Watch(pins, mode, words, sizeof words);    // Windows may look away
            Result(ok, words);
        }
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
    }
    if (pins)
        for (int pin : watched) pins->Close(g_board->header[pin - 1].app);

    static const char *const results[] = { "not run", "the same bytes came back", "nothing came back", "other bytes came back", "Windows refused" };
    if (!wire) {
        const SpiTest r = TestSpiWire(g_io, 0, 1000000);
        Result(r != SpiTest::Failed, "sending and receiving at the same time is accepted");
        printf("info  without the wire: %s\n", results[(int)r]);
    } else {
        for (int mode = 0; mode < 4; mode++)
            for (int hz : { 100000, 1000000, 4000000, 10000000, 25000000, 50000000 }) {
                const SpiTest r = TestSpiWire(g_io, mode, hz);
                sprintf_s(words, "wire, mode %d, %8d Hz: %s", mode, hz, results[(int)r]);
                Result(r == SpiTest::Same, words);
            }
        for (int size : { 1, 2, 31, 32, 33, 63, 64, 65, 1000, 4096 }) {
            memset(in, 0xEE, sizeof in);
            const bool ok = g_io->Open(0, 10000000) && g_io->Both(out, size, in, size);
            g_io->Close();
            sprintf_s(words, "wire, %d bytes", size);
            Result(ok && !memcmp(out, in, (size_t)size) && (size == 4096 || in[size] == 0xEE), words);
        }
        memset(in, 0xEE, sizeof in);
        const bool more = g_io->Open(0, 10000000) && g_io->Both(out, 3, in, 8);
        g_io->Close();
        Result(more && !memcmp(out, in, 3) && !memcmp(in + 3, "\0\0\0\0\0\xEE", 6), "wire, 3 bytes out and 8 in: zeros follow");
    }
    memset(in, 0xEE, sizeof in);
    const bool then = g_io->Open(0, 1000000) && g_io->Then(out, 4, in, 40);
    g_io->Close();
    bool zeros = true;
    if (wire) for (int i = 0; i < 40; i++) zeros &= in[i] == 0;
    Result(then && zeros && in[40] == 0xEE, "write, then read");
    printf("%s\n", g_bad ? "FAILED" : "all passed");
    return g_bad != 0;
}
