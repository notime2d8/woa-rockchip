// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pin Control: the header's SPI bus.
#pragma once

constexpr int kSpiMosi = 19, kSpiMiso = 21, kSpiClock = 23;    // header pins, on every board

// None: the pins are GPIOs. NoDriver: the firmware has the bus, Windows does
// not offer it; Windows then offers no pin of the header at all.
enum class SpiState : unsigned char { None, NoDriver, Ready };

struct SpiInfo { int selects, slowest, fastest; };
struct SpiIo {
    virtual SpiState State() = 0;
    virtual bool Info(SpiInfo *info) = 0;
    virtual bool Open(int mode, int hz) = 0;      // mode 0 to 3; closes what was open
    virtual bool Both(const unsigned char *out, int outSize, unsigned char *in, int inSize) = 0;       // at the same time
    virtual bool Then(const unsigned char *out, int outSize, unsigned char *in, int inSize) = 0;       // one after the other
    virtual bool Write(const unsigned char *out, int size) = 0;
    virtual void Close() = 0;
};
SpiIo *CreateWindowsSpi();                        // never null
SpiIo *CreateSimulatedSpi(SpiState state);        // a wire from MOSI to MISO

// With pin 19 wired to pin 21: sends every byte value once and compares.
enum class SpiTest : unsigned char { NotRun, Same, Nothing, Different, Failed };
SpiTest TestSpiWire(SpiIo *io, int mode, int hz);
