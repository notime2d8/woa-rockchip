// SPDX-License-Identifier: BSD-2-Clause-Patent
// The wire test of the SPI bus, and a bus without a board.
#include <string.h>
#include "spi.h"

SpiTest TestSpiWire(SpiIo *io, int mode, int hz)
{
    unsigned char out[256], in[256];
    for (int i = 0; i < 256; i++) {
        out[i] = (unsigned char)(i * 167 + 13);    // every value once, neighbours far apart
        in[i] = (unsigned char)~out[i];
    }
    if (!io->Open(mode, hz)) return SpiTest::Failed;
    const bool ok = io->Both(out, 256, in, 256);
    io->Close();
    if (!ok) return SpiTest::Failed;
    if (!memcmp(out, in, 256)) return SpiTest::Same;
    for (int i = 1; i < 256; i++)
        if (in[i] != in[0]) return SpiTest::Different;
    return in[0] == 0 || in[0] == 0xFF ? SpiTest::Nothing : SpiTest::Different;
}

namespace {
struct Simulated final : SpiIo {
    SpiState state;
    SpiState State() override { return state; }
    bool Info(SpiInfo *info) override { *info = { 1, 3100, 50000000 }; return true; }
    bool Open(int, int) override { return true; }
    bool Both(const unsigned char *out, int outSize, unsigned char *in, int inSize) override
    {
        for (int i = 0; i < inSize; i++) in[i] = i < outSize ? out[i] : 0;
        return true;
    }
    bool Then(const unsigned char *, int, unsigned char *in, int inSize) override { memset(in, 0, (size_t)inSize); return true; }
    bool Write(const unsigned char *, int) override { return true; }
    void Close() override {}
};
}

SpiIo *CreateSimulatedSpi(SpiState state)
{
    static Simulated io;
    io.state = state;
    return &io;
}
