// SPDX-License-Identifier: BSD-2-Clause-Patent
// serialcheck: the header's serial port at every speed, joined inside the
// chip, or with "wire" over a wire between pins 8 and 10. Exit code 0: passed.
#include <stdio.h>
#include <string.h>
#include "pins.h"
#include "serial.h"

int main(int argc, char **argv)
{
    static const char *const words[] = { "ok", "nothing came back", "other bytes came back", "too few bytes came back", "Windows refused" };
    const bool wire = argc > 1 && !strcmp(argv[1], "wire");
    ChooseBoard();
    const SerialPort port = FindSerialPort();
    if (port.state != SerialState::Ready) {
        printf("FAIL  %s\n", port.state == SerialState::None ? "no serial port in the firmware's tables" : "the port has no working driver");
        return 1;
    }
    printf("port  %ls, %ls\n", g_board->serial, port.name[0] ? port.name : L"no COM name");
    DWORD error = 0;
    SerialIo *io = OpenSerial(port, &error);
    if (!io) {
        printf("FAIL  open: error %lu\n", error);
        return 1;
    }
    int bad = 0;
    for (int speed : kSpeeds) {
        const bool set = io->SetSpeed(speed);
        const ULONGLONG start = GetTickCount64();
        const WireTest test = !set ? WireTest{ WireTest::Failed, 0 } : wire ? TestWire(io, speed) : TestInside(io, speed);
        const ULONGLONG took = GetTickCount64() - start;
        printf("%s  %7d baud: %s, %d of 256 bytes, %llu ms\n", test.result == WireTest::Same ? "PASS" : "FAIL", speed, words[test.result], test.received, took);
        bad += test.result != WireTest::Same;
    }
    const bool refused = !io->SetSpeed(921600);
    printf("%s  a speed the clock cannot make (921600) is refused\n", refused ? "PASS" : "FAIL");
    bad += !refused;
    delete io;
    io = OpenSerial(port, &error);
    printf("%s  opens again after closing\n", io ? "PASS" : "FAIL");
    bad += !io;
    delete io;
    return bad != 0;
}
