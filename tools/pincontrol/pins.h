// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pin Control: the 40-pin headers it knows, and the pin logic.
#pragma once
#include "spi.h"

enum class Kind : unsigned char { Gpio, Power5, Power33, Ground, Reserved };
enum class Pull : unsigned char { None, Up, Down };
enum class Mode : unsigned char { Off, Input, Output };

struct HeaderPin {
    int number;           // 1..40, as printed on the board
    Kind kind;
    int app;              // place in the firmware's HeaderGpio.asl; Windows' number: Header::App
    const wchar_t *chip;  // GPIO name, or what the pin is
    bool v33;             // GPIO level: 3.3 V, otherwise 1.8 V
    Pull pull;            // at power-on; nothing changes it
    bool shifter;         // behind a level shifter with a 2.2 k pull-up at the header
};

constexpr int kHeaderPins = 40;
constexpr int kMostAppPins = 27, kMostPwm = 5;    // of all boards
constexpr int kBusCount = 2;
struct Bus { const wchar_t *name; int sda, scl; };    // header pins; a bus or two GPIOs, as setup says
struct PwmPin { int pin; const wchar_t *name; };      // header pin, and the controller's name for programs

struct Board {
    const wchar_t *name;    // in the firmware's product name
    const HeaderPin *header;
    int appPins;            // GPIOs, without the fan pin
    int fanPin;             // a GPIO only while the firmware's Fan Mode is Off; 0: none
    const Bus *buses;       // kBusCount
    const PwmPin *pwm;
    int pwmCount;
    const wchar_t *serial, *spi;
    int spiSelect;          // header pin
};
extern const Board kNova, kOdroidM2;
extern const Board *g_board;    // the Nova until ChooseBoard finds another one
bool ChooseBoard();             // false: this computer is none of them
inline bool IsSpiPin(int pin) { return pin == kSpiMosi || pin == kSpiMiso || pin == kSpiClock || pin == g_board->spiSelect; }

// What Windows.Devices.Gpio does, or a simulation of it. Every call returns
// false on failure.
struct Backend {
    virtual int Count() = 0;                      // pins offered
    virtual int Open(int app) = 0;                // as an input: an OpenResult
    virtual bool SetOutput(int app, bool on) = 0; // direction only
    virtual bool Write(int app, bool high) = 0;
    virtual bool Read(int app, bool *high) = 0;
    virtual void Close(int app) = 0;
};
enum OpenResult { OpenOk, OpenBusy, OpenFailed };

// The header with a backend: keeps each pin's mode and level, and the order
// of calls that never drives a wire by surprise.
class Header {
public:
    // first, second: this I2C pair is a bus, its pins are no GPIOs
    // serial: pins 8 and 10 are the serial port; Windows still counts them
    // spi: the same for the four pins of the SPI bus
    explicit Header(Backend *backend, bool first = false, bool second = false, bool serial = false, bool spi = false);
    bool Spi(int pin) const { return spi_ && IsSpiPin(pin); }
    bool Serial(int pin) const { return serial_ && (pin == 8 || pin == 10); }
    bool CountOk() const;
    int BusOf(int pin) const;                     // index in the board's buses while the pin is a bus, or -1
    int App(int pin) const;                       // Windows' number of a GPIO
    int Count() const { return count_; }
    bool Usable(int pin) const;                   // pin: header number
    Mode GetMode(int pin) const { return state_[pin - 1].mode; }
    bool High(int pin) const { return state_[pin - 1].high; }
    OpenResult SetMode(int pin, Mode mode);
    bool SetLevel(int pin, bool high);            // outputs only
    bool Poll();                                  // reads the inputs; true: something changed
    void ReleaseAll();
    int LostPin() const { return lost_; }         // last pin that stopped answering, 0: none
private:
    struct State { Mode mode; bool high; };
    void Release(int pin);
    void Lose(int pin);
    Backend *backend_;
    int count_;
    bool bus_[kBusCount], serial_, spi_;
    int lost_ = 0;
    State state_[kHeaderPins] = {};
};

// winrt_gpio.cpp. Null when Windows offers no pins.
Backend *CreateWindowsBackend();
// sim_gpio.cpp. Inputs show their pull; a few move by themselves.
Backend *CreateSimulatedBackend(int count);
