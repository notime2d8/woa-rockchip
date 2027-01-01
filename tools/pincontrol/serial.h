// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pin Control: the header's serial port (pins 8 and 10) and its
// terminal window.
#pragma once
#include <windows.h>

constexpr int kSerialTx = 8, kSerialRx = 10;    // header pins, on every board

enum class SerialState : unsigned char { None, NoDriver, Ready };    // None: the pins are GPIOs

struct SerialPort {
    SerialState state = SerialState::None;
    wchar_t path[260] = L"";    // to open it
    wchar_t name[16] = L"";     // COMn, what other programs call it; may be empty
};
SerialPort FindSerialPort();

// The speeds a 24 MHz UART clock reaches (rk3xuart refuses more than 3 % off).
constexpr int kSpeeds[] = { 1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 250000, 500000, 1500000 };
constexpr int kUsualSpeed = 115200;

struct SerialIo {
    virtual ~SerialIo() = default;
    virtual bool SetSpeed(int speed) = 0;                          // 8 data bits, no parity, 1 stop bit
    virtual int Read(unsigned char *data, int size) = 0;           // waits up to 30 ms; -1: the port is gone
    virtual bool Write(const unsigned char *data, int size) = 0;
    virtual void Purge() = 0;
    virtual bool Loop(bool on) = 0;                                // TX to RX inside the chip
};
// error: a Windows error code
SerialIo *OpenSerial(const SerialPort &port, DWORD *error);
SerialIo *CreateSimulatedSerial();                                 // a wire from TX to RX

// With pin 8 wired to pin 10: sends every byte value once and compares.
struct WireTest { enum Result : unsigned char { Same, Nothing, Different, Short, Failed } result; int received; };
WireTest TestWire(SerialIo *io, int speed);
WireTest TestInside(SerialIo *io, int speed);    // the same without a wire

// The terminal. Closes by itself with the program.
void ShowTerminal(HINSTANCE instance, HWND over, const SerialPort &port, bool simulated, double scale);
HWND TerminalWindow();
void CloseTerminal();
