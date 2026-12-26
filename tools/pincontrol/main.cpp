// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pin Control: the 40-pin header as a picture; pick
// a pin, make it an input or an output, watch it or switch it, or look for
// devices on an I2C bus, or use the
// serial port, or test the SPI bus, or give a PWM signal.
//   PinControl.exe               the board's pins
//   PinControl.exe --simulate    no board needed; nothing is switched
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <stdio.h>
#include <initializer_list>
#include "headerpwm.h"
#include "i2c.h"
#include "serial.h"

namespace {
const wchar_t kTitle[] = L"Pin Control";
constexpr int kWidth = 980, kHeight = 650;    // client area at 100%
constexpr int kMapX = 16, kMapY = 56, kMapW = 540, kRow = 27, kMapH = kRow * 20 + 4;
constexpr int kSideX = 576, kSideW = 388;
constexpr UINT_PTR kPollTimer = 1;
constexpr UINT kScanned = WM_APP + 1;    // wParam: the bus

enum { IdMap = 100, IdOff, IdInput, IdOutput, IdLow, IdHigh, IdScan, IdTerminal, IdReadAll, IdReleaseAll, IdSpiTest, IdPwm, IdPwmHz, IdPwmDuty };

constexpr COLORREF kInk = RGB(28, 32, 38), kSoft = RGB(96, 104, 114), kPage = RGB(246, 247, 249), kCard = RGB(255, 255, 255),
                   kLine = RGB(214, 218, 224), kAccent = RGB(0, 95, 184), kWarn = RGB(176, 32, 32),
                   k33 = RGB(22, 128, 60), k18 = RGB(118, 60, 176), k5 = RGB(206, 44, 44), kSupply33 = RGB(240, 196, 0),
                   kGround = RGB(34, 34, 34), kReserved = RGB(150, 155, 162), kPcb = RGB(20, 84, 66), kMetal = RGB(188, 194, 200),
                   kChip = RGB(40, 44, 50);

HINSTANCE g_instance;
HWND g_window, g_map, g_off, g_input, g_output, g_low, g_high, g_scan, g_openTerminal, g_spiTest, g_readAll, g_releaseAll, g_pwmMode, g_pwmHz, g_pwmDuty, g_pwmHzLabel, g_pwmDutyLabel;
Header *g_header;
I2cBackend *g_i2c;
SerialPort g_serial;
SpiIo *g_spi;
SpiTest g_spiResult;
PwmPanel *g_pwm;
int g_spiSpeed;               // where the wire test stopped, MHz
ScanResult g_scans[kBusCount], g_scanned;    // g_scanned: from the scan's thread
HANDLE g_scanThread;
volatile long g_stopScan;
int g_selected = 1;
bool g_simulated;
const wchar_t *g_problem;     // why no pin can be used, or null
wchar_t g_notice[160];        // the last thing that went wrong
double g_scale = 1.0;
HFONT g_font, g_small, g_bold, g_big;

int S(double v) { return (int)(v * g_scale + 0.5); }
RECT Box(int x, int y, int w, int h) { return { S(x), S(y), S(x + w), S(y + h) }; }

void Text(HDC dc, HFONT font, COLORREF color, const wchar_t *text, RECT r, UINT format)
{
    SelectObject(dc, font);
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, text, -1, &r, format | DT_NOPREFIX);
}

void Shape(HDC dc, RECT r, COLORREF fill, COLORREF line, int radius)
{
    HBRUSH brush = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, max(1, S(1)), line);
    HGDIOBJ oldBrush = SelectObject(dc, brush), oldPen = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, S(radius), S(radius));
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(brush);
    DeleteObject(pen);
}

COLORREF PinColor(const HeaderPin &p)
{
    switch (p.kind) {
    case Kind::Power5: return k5;
    case Kind::Power33: return kSupply33;
    case Kind::Ground: return kGround;
    case Kind::Reserved: return kReserved;
    default: return p.v33 ? k33 : k18;
    }
}

// Most Novas come with a two-wire fan on 5 V and ground.
bool UsualFan(int pin) { return g_board == &kNova && (pin == 4 || pin == 6); }

const wchar_t *SerialName(int pin)
{
    static wchar_t name[16];
    swprintf_s(name, L"%ls %ls", g_board->serial, pin == kSerialTx ? L"TX" : L"RX");
    return name;
}

const wchar_t *SpiName(int pin)
{
    static wchar_t name[16];
    swprintf_s(name, L"%ls %ls", g_board->spi, pin == kSpiMosi ? L"MOSI" : pin == kSpiMiso ? L"MISO" : pin == kSpiClock ? L"SCLK" : L"CS");
    return name;
}

// The selected or given pin's PWM channel while the firmware and the driver offer it, or -1.
int PwmOf(int pin) { return g_pwm->State() == PwmState::Ready && !g_problem && g_header->Usable(pin) ? PwmIndex(pin) : -1; }
bool PwmOn(int pin) { const int i = PwmOf(pin); return i >= 0 && g_pwm->Get(i).on; }

// ---- the header picture ----

RECT MapRow(int pin)     // half a row: the odd pins left, the even ones right
{
    const int row = (pin - 1) / 2, x = pin & 1 ? 2 : kMapW / 2;
    return Box(x, 2 + row * kRow, kMapW / 2 - 2, kRow);
}

void DrawMapPin(HDC dc, int pin, bool focus)
{
    const HeaderPin &p = g_board->header[pin - 1];
    const bool left = pin & 1;
    const int y = 2 + (pin - 1) / 2 * kRow, mid = kMapW / 2;
    if (pin == g_selected) {
        RECT r = MapRow(pin);
        Shape(dc, r, RGB(222, 236, 251), kAccent, 6);
        if (focus) {
            InflateRect(&r, -S(2), -S(2));
            SetTextColor(dc, kInk);
            DrawFocusRect(dc, &r);
        }
    }
    const int cx = left ? mid - 18 : mid + 18;
    Shape(dc, Box(cx - 11, y + kRow / 2 - 11, 22, 22), PinColor(p), PinColor(p), pin == 1 ? 3 : 22);    // pin 1 is square, as on the board
    wchar_t text[24];
    swprintf_s(text, L"%d", pin);
    Text(dc, g_small, p.kind == Kind::Power33 ? kInk : RGB(255, 255, 255), text, Box(cx - 14, y, 28, kRow), DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    const UINT side = (left ? DT_RIGHT : DT_LEFT) | DT_VCENTER | DT_SINGLELINE;
    Text(dc, g_font, p.kind == Kind::Gpio ? kInk : kSoft, p.chip, left ? Box(mid - 124, y, 86, kRow) : Box(mid + 38, y, 86, kRow), side);
    if (UsualFan(pin)) Text(dc, g_small, kSoft, L"usual fan", Box(mid + 130, y, 90, kRow), side);
    if (p.kind != Kind::Gpio) return;
    Text(dc, g_small, p.v33 ? k33 : k18, p.v33 ? L"3.3 V" : L"1.8 V", left ? Box(mid - 170, y, 40, kRow) : Box(mid + 130, y, 40, kRow), side);
    const Mode mode = g_header->GetMode(pin);
    const int bus = g_header->BusOf(pin);
    if (bus >= 0) {
        const RECT chip = left ? Box(12, y + 4, 80, kRow - 8) : Box(kMapW - 92, y + 4, 80, kRow - 8);
        Shape(dc, chip, RGB(214, 236, 226), k33, 8);
        swprintf_s(text, L"%ls %ls", g_board->buses[bus].name, pin == g_board->buses[bus].sda ? L"SDA" : L"SCL");
        Text(dc, g_small, kInk, text, chip, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        return;
    }
    if (g_header->Serial(pin)) {
        const RECT chip = Box(kMapW - 92, y + 4, 80, kRow - 8);
        Shape(dc, chip, RGB(214, 236, 226), k33, 8);
        Text(dc, g_small, kInk, SerialName(pin), chip, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        return;
    }
    if (g_header->Spi(pin)) {
        const RECT chip = left ? Box(12, y + 4, 80, kRow - 8) : Box(kMapW - 92, y + 4, 80, kRow - 8);
        Shape(dc, chip, p.v33 ? RGB(214, 236, 226) : RGB(231, 222, 245), PinColor(p), 8);
        Text(dc, g_small, kInk, SpiName(pin), chip, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        return;
    }
    if (PwmOn(pin)) {
        const RECT chip = left ? Box(12, y + 4, 80, kRow - 8) : Box(kMapW - 92, y + 4, 80, kRow - 8);
        Shape(dc, chip, RGB(212, 230, 250), kAccent, 8);
        swprintf_s(text, L"PWM %.3g %%", g_pwm->Get(PwmIndex(pin)).share * 100);
        Text(dc, g_small, kInk, text, chip, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        return;
    }
    if (mode == Mode::Off) return;
    const bool high = g_header->High(pin), out = mode == Mode::Output;
    const RECT chip = left ? Box(12, y + 4, 80, kRow - 8) : Box(kMapW - 92, y + 4, 80, kRow - 8);
    Shape(dc, chip, high ? RGB(255, 214, 92) : RGB(238, 240, 243), out ? kAccent : kLine, 8);
    swprintf_s(text, L"%ls %ls", out ? L"Out" : L"In", high ? L"High" : L"Low");
    Text(dc, g_small, kInk, text, chip, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

void DrawMap(HDC dc, RECT client, bool focus)
{
    HBRUSH page = CreateSolidBrush(kCard);
    FillRect(dc, &client, page);
    DeleteObject(page);
    for (int pin = 1; pin <= kHeaderPins; pin++) DrawMapPin(dc, pin, focus);
}

void Buffered(HWND window, void (*draw)(HDC, RECT, bool))
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(window, &ps);
    RECT client;
    GetClientRect(window, &client);
    HDC memory = CreateCompatibleDC(dc);
    HBITMAP bitmap = CreateCompatibleBitmap(dc, client.right, client.bottom);
    HGDIOBJ old = SelectObject(memory, bitmap);
    draw(memory, client, GetFocus() == window);
    BitBlt(dc, 0, 0, client.right, client.bottom, memory, 0, 0, SRCCOPY);
    SelectObject(memory, old);
    DeleteObject(bitmap);
    DeleteDC(memory);
    EndPaint(window, &ps);
}

// ---- the board picture ----
// Each board lies so that its header is on the right edge, pin 1 at the top
// in the inner row: the rows are in the order of the header picture.

constexpr int kBoardX = kSideX + 14, kBoardY = 394;
constexpr UINT kMiddle = DT_CENTER | DT_VCENTER | DT_SINGLELINE;

void Part(HDC dc, RECT r, COLORREF color) { Shape(dc, r, color, RGB(90, 96, 102), 2); }

// The header's dots: x, y of the first, the distance to the next column and row, a dot's size.
void DrawDots(HDC dc, double x, double y, double column, double pitch, double size)
{
    for (int pin = 1; pin <= kHeaderPins; pin++) {
        RECT dot = { S(x + (pin & 1 ? 0 : column)), S(y + (pin - 1) / 2 * pitch), 0, 0 };
        dot.right = dot.left + max(3, S(size));
        dot.bottom = dot.top + max(3, S(size));
        const COLORREF color = g_board->header[pin - 1].kind == Kind::Ground ? RGB(96, 96, 96) : PinColor(g_board->header[pin - 1]);
        if (pin == g_selected) {
            RECT ring = dot;
            InflateRect(&ring, S(3), S(3));
            Shape(dc, ring, RGB(255, 255, 255), kAccent, 4);
        }
        HBRUSH brush = CreateSolidBrush(color);
        FillRect(dc, &dot, brush);
        DeleteObject(brush);
    }
}

// The ports face the user.
void DrawNova(HDC dc)
{
    const int x = kBoardX, y = kBoardY, w = 134, h = 190;
    Shape(dc, Box(x, y, w, h), kPcb, RGB(12, 56, 44), 10);
    const auto part = [&](int px, int py, int pw, int ph, COLORREF color) { Part(dc, Box(x + px, y + py, pw, ph), color); };
    part(30, 4, 66, 10, kChip);                                    // flat cable, buttons
    for (int i = 0; i < 4; i++) part(36 + i * 14, 20, 9, 9, kMetal);
    part(-4, 32, 18, 22, kMetal);                                  // USB-C, HDMI, USB-C
    part(-4, 66, 16, 18, kMetal);
    part(-4, 94, 18, 22, kMetal);
    part(-6, 128, 28, 14, kChip);                                  // sound
    part(38, 70, 38, 38, kChip);                                   // processor and memory
    part(50, 42, 32, 24, kChip);
    part(80, 74, 22, 34, kChip);
    part(6, 154, 32, 42, kMetal);                                  // USB, USB, Ethernet
    part(46, 154, 32, 42, kMetal);
    part(86, 154, 40, 42, kMetal);
    Text(dc, g_small, kInk, L"USB", Box(x + 6, y + 154, 32, 42), kMiddle);
    Text(dc, g_small, kInk, L"USB", Box(x + 46, y + 154, 32, 42), kMiddle);
    Text(dc, g_small, kInk, L"LAN", Box(x + 86, y + 154, 40, 42), kMiddle);

    const int hx = x + w - 20, hy = y + 12;
    Shape(dc, Box(hx - 2, hy - 3, 20, 138), RGB(16, 16, 16), RGB(16, 16, 16), 2);
    DrawDots(dc, hx + 1.5, hy, 8, 6.7, 5);
    Text(dc, g_bold, RGB(255, 255, 255), L"1", Box(hx - 16, hy - 6, 12, 16), kMiddle);
    Text(dc, g_bold, kInk, L"2", Box(x + w + 3, hy - 6, 14, 16), kMiddle);
    Text(dc, g_bold, RGB(255, 255, 255), L"39", Box(hx - 22, hy + 122, 18, 16), kMiddle);
    Text(dc, g_bold, kInk, L"40", Box(x + w + 3, hy + 122, 20, 16), kMiddle);

    Text(dc, g_bold, kInk, L"Finding the pins", Box(kSideX + 184, y - 4, 192, 20), DT_LEFT | DT_SINGLELINE);
    Text(dc, g_small, kInk,
         L"Turn the board so the USB and network ports face you. The header is on the right, as in the list: "
         L"pin 1 at the top, odd numbers inside, even numbers at the edge.\n\n"
         L"Coloured bases: red 5 V, yellow 3.3 V, black ground. The yellow and red corner pair is 1 and 2.",
         Box(kSideX + 184, y + 18, 194, 186), DT_LEFT | DT_WORDBREAK);
}

// The ports are on the left. Measures from a photo, 600 units a side.
void DrawOdroidM2(HDC dc)
{
    const int x = kBoardX + 6, y = kBoardY, w = 182;
    Shape(dc, Box(x, y, w, w), kPcb, RGB(12, 56, 44), 10);
    const auto at = [&](int px, int py, int pw, int ph) { return Box(x + px * w / 600, y + py * w / 600, pw * w / 600, ph * w / 600); };
    const auto part = [&](int px, int py, int pw, int ph, COLORREF color) { Part(dc, at(px, py, pw, ph), color); };
    part(320, 20, 32, 34, kMetal);                                 // reset, power, start switch
    part(358, 20, 34, 34, kMetal);
    part(490, -10, 65, 34, kMetal);
    part(277, 75, 90, 78, kChip);                                  // eMMC, processor, memory
    part(273, 255, 112, 128, kChip);
    part(125, 262, 92, 105, kChip);
    part(275, 442, 108, 83, kChip);
    part(105, 572, 112, 24, kChip);                                // screen
    part(377, 560, 81, 48, kMetal);                                // microSD, USB-C
    part(493, 555, 65, 60, kMetal);
    const struct { int y, h; const wchar_t *text; } ports[] = { { 12, 104, L"LAN" }, { 146, 56, L"DC" }, { 240, 92, L"USB" }, { 382, 100, L"HDMI" }, { 508, 92, L"USB" } };
    for (const auto &port : ports) {
        part(-32, port.y, 118, port.h, kMetal);
        Text(dc, g_small, kInk, port.text, at(-40, port.y, 134, port.h), kMiddle);
    }
    // The 14-pin header, above the one this program knows.
    const int hx = x + w - 15;
    Shape(dc, Box(hx - 2, y + 12, 15, 40), RGB(16, 16, 16), RGB(16, 16, 16), 2);
    for (int i = 0; i < 14; i++) Shape(dc, Box(hx + (i & 1) * 6, y + 14 + i / 2 * 5, 3, 3), RGB(96, 96, 96), RGB(96, 96, 96), 0);
    Shape(dc, Box(hx - 2, y + 63, 15, 114), RGB(16, 16, 16), RGB(16, 16, 16), 2);
    DrawDots(dc, hx, y + 66, 6, 5.6, 4);
    Text(dc, g_bold, RGB(255, 255, 255), L"1", Box(hx - 16, y + 60, 12, 16), kMiddle);
    Text(dc, g_bold, kInk, L"2", Box(x + w + 3, y + 60, 14, 16), kMiddle);
    Text(dc, g_bold, RGB(255, 255, 255), L"39", Box(hx - 22, y + 150, 18, 16), kMiddle);
    Text(dc, g_bold, kInk, L"40", Box(x + w + 3, y + 164, 20, 16), kMiddle);

    Text(dc, g_bold, kInk, L"Finding the pins", Box(kSideX + 230, y - 4, 150, 20), DT_LEFT | DT_SINGLELINE);
    Text(dc, g_small, kInk,
         L"Turn the board so the network and USB ports are on the left. The 40-pin header is on the right, as in the list: "
         L"pin 1 at the top, odd numbers inside.\n\n"
         L"The 14-pin header above it is not switched here: its pins 1 and 3 carry the full input voltage.",
         Box(kSideX + 230, y + 18, 150, 186), DT_LEFT | DT_WORDBREAK);
}

void DrawBoard(HDC dc) { g_board == &kNova ? DrawNova(dc) : DrawOdroidM2(dc); }

// ---- the selected pin ----

void PinWords(int pin, wchar_t *level, size_t levelSize, wchar_t *about, size_t aboutSize)
{
    const HeaderPin &p = g_board->header[pin - 1];
    level[0] = about[0] = 0;
    switch (p.kind) {
    case Kind::Power5:
        wcscpy_s(level, levelSize, L"5 V supply");
        wcscpy_s(about, aboutSize, L"Always on, cannot be switched. Never connect it to a GPIO pin: 5 V destroys the processor.");
        if (UsualFan(pin)) wcscat_s(about, aboutSize, L"\n\nMost boards have the two-wire fan on this pin and pin 6. Pin 2 is the free 5 V pin.");
        return;
    case Kind::Power33:
        wcscpy_s(level, levelSize, L"3.3 V supply");
        wcscpy_s(about, aboutSize, L"Always on, cannot be switched. Never connect it to a 1.8 V pin.");
        return;
    case Kind::Ground:
        wcscpy_s(level, levelSize, L"Ground");
        wcscpy_s(about, aboutSize, L"Everything you connect to a pin also needs a wire to one of the ground pins.");
        if (UsualFan(pin)) wcscat_s(about, aboutSize, L"\n\nMost boards have the two-wire fan on this pin and pin 4. Any other ground pin does the same: 9, 14, 20, 25, 30, 34 or 39.");
        return;
    case Kind::Reserved:
        if (g_board == &kOdroidM2) {
            wcscpy_s(level, levelSize, pin == 38 ? L"1.8 V reference" : L"Analog input. Never above 1.8 V.");
            wcscpy_s(about, aboutSize, pin == 38 ? L"Always on. It is only the upper end for a sensor or potentiometer on pins 37 and 40, not a supply."
                                                 : L"Windows programs cannot read it. 3.3 V or 5 V on it can damage the board.");
            return;
        }
        wcscpy_s(level, levelSize, L"Not available");
        wcscpy_s(about, aboutSize, L"The Windows sound driver holds this pin (GPIO4_A7), so programs cannot use it.");
        return;
    default:
        break;
    }
    wcscpy_s(level, levelSize, p.v33 ? L"3.3 V pin. Never connect 5 V." : L"1.8 V pin. Never connect 3.3 V or 5 V.");
    if (pin == g_board->fanPin && !g_problem && !g_header->Usable(pin)) {
        wcscpy_s(about, aboutSize, L"This is the speed signal for a PWM fan, and the firmware drives it now: connect nothing else to it.\n\n"
                                   L"The usual two-wire fan on pins 4 and 6 does not use it. With that fan you can free this pin: in the board's setup menu, "
                                   L"under \"Cooling Fan\", set \"Fan Mode\" to Off. The two-wire fan keeps running.\n\n"
                                   L"With a PWM fan, leave it as it is.");
        return;
    }
    if (p.pull == Pull::None) {
        wcscpy_s(about, aboutSize, L"Not confirmed yet: on the board we tested nothing holds this pin, so with nothing connected it reads High or Low at random.\n\n"
                                   L"Measure its High level before you connect anything to it as an output.");
        return;
    }
    if (p.shifter && g_header->GetMode(pin) != Mode::Output) {
        const Bus &pair = g_board->buses[0];
        swprintf_s(about, aboutSize, L"With nothing connected it reads High (2.2 k pull-up).\n"
                                     L"Before you choose Output, check that nothing else drives this wire.\n"
                                     L"For I2C, set \"Header Pins %d and %d\" to I2C in the board's setup menu.", pair.sda, pair.scl);
        return;
    }
    const wchar_t *idle = p.pull == Pull::Up ? L"With nothing connected it reads High (weak pull-up in the chip)."
                                             : L"With nothing connected it reads Low (weak pull-down in the chip).";
    if (g_header->GetMode(pin) == Mode::Output) {
        swprintf_s(about, aboutSize, L"This pin drives the wire now. Connect an LED through a resistor, and a motor or relay only through a driver board.%ls",
                   p.shifter ? L"\n\nLow is strong here and High is weak (2.2 k pull-up): let an LED light on Low." : L"");
        return;
    }
    if (g_pwm->State() == PwmState::NoDriver && PwmIndex(pin) >= 0) {
        swprintf_s(about, aboutSize, L"%ls\n\nThis pin can also give a PWM signal, but the driver for it is missing or did not start: install rk3xpwm from the driver package.", idle);
        return;
    }
    swprintf_s(about, aboutSize, L"%ls%ls", idle, L"\n\nBefore you choose Output, check that nothing else drives this wire. It starts at the level it has now.");
}

void BusWords(int bus, wchar_t *words, size_t size)
{
    const Bus &b = g_board->buses[bus];
    const ScanResult &scan = g_scans[bus];
    switch (scan.state) {
    case ScanResult::None:
        swprintf_s(words, size, L"To connect a 3.3 V device:\n    SDA to pin %d\n    SCL to pin %d\n    3.3 V (VCC) to pin 1 or 17\n    Ground to a ground pin\n\n"
                                L"Several devices can share the two wires. %ls", b.sda, b.scl,
                   g_board->header[b.sda - 1].shifter ? L"The board has the pull-ups." : L"This pair may need pull-ups to 3.3 V (2.2 k to 4.7 k).");
        return;
    case ScanResult::Running: wcscpy_s(words, size, L"Looking for devices..."); return;
    case ScanResult::Stuck:
        swprintf_s(words, size, L"The bus is stuck: a wire is held low.\n\nLook for a short, for SDA (pin %d) and SCL (pin %d) on the wrong pins, "
                                L"and for a device without power.", b.sda, b.scl);
        return;
    case ScanResult::Refused: swprintf_s(words, size, L"Windows did not open %ls. Another program may be using it.", b.name); return;
    case ScanResult::Done: break;
    }
    if (!scan.count) {
        swprintf_s(words, size, L"No device answered.\n\nCheck its 3.3 V and ground, and that SDA goes to pin %d and SCL to pin %d.", b.sda, b.scl);
        return;
    }
    swprintf_s(words, size, L"%d device%ls answered:\n", scan.count, scan.count == 1 ? L"" : L"s");
    int shown = 0;
    for (int address = kFirstAddress; address <= kLastAddress; address++) {
        if (!scan.found[address]) continue;
        wchar_t line[80];
        if (shown == 6 && scan.count > 7) {
            swprintf_s(line, L"    and %d more\n", scan.count - shown);
            wcscat_s(words, size, line);
            break;
        }
        const wchar_t *usual = UsualDevice(address);
        swprintf_s(line, L"    0x%02X%ls%ls\n", address, usual ? L"   often: " : L"", usual ? usual : L"");
        wcscat_s(words, size, line);
        shown++;
    }
}

void SerialWords(wchar_t *words, size_t size)
{
    if (g_serial.state != SerialState::Ready) {
        wcscpy_s(words, size, L"The firmware has set pins 8 and 10 up as a serial port, but its Windows driver is missing or did not start.\n\n"
                              L"Install rk3xuart from the driver package, then open this program again.");
        return;
    }
    wchar_t name[48] = L"";
    if (g_serial.name[0]) swprintf_s(name, L"Other programs call it %ls.\n\n", g_serial.name);
    swprintf_s(words, size, L"%lsTo connect a 3.3 V device or USB adapter:\n    pin 8 (TX) to its RX\n    pin 10 (RX) to its TX\n    Ground to a ground pin, such as 14\n\n"
                            L"To test it alone, join pins 8 and 10 with a wire.", name);
}

void SpiWords(wchar_t *words, size_t size)
{
    if (g_spi->State() != SpiState::Ready) {
        wcscpy_s(words, size, L"The firmware has set these pins up as an SPI bus, but Windows does not offer it.\n\n"
                              L"Install rk3xspi from the driver package, then open this program again.");
        return;
    }
    switch (g_spiResult) {
    case SpiTest::NotRun: break;
    case SpiTest::Same:
        wcscpy_s(words, size, L"The test passed: every byte came back over the wire at 1, 10 and 25 MHz.\n\nShut down before you remove the wire.");
        return;
    case SpiTest::Nothing:
        wcscpy_s(words, size, L"Nothing came back.\n\nThe test needs one wire from pin 19 to pin 21, and no device connected.");
        return;
    case SpiTest::Different:
        swprintf_s(words, size, L"Other bytes came back at %d MHz.\n\nUse a short wire from pin 19 to pin 21, and connect no device during the test.", g_spiSpeed);
        return;
    case SpiTest::Failed: wcscpy_s(words, size, L"Windows did not open the bus. Another program may be using it."); return;
    }
    const bool v33 = g_board->header[kSpiMosi - 1].v33;
    swprintf_s(words, size, L"To connect a %ls V device:\n    pin 19 (MOSI) to its data in\n    pin 21 (MISO) to its data out\n    pin 23 (SCLK) to its clock\n"
                          L"    pin %d (CS) to its chip select\n\nA %ls device needs a level shifter. To test the bus alone, join pins 19 and 21 with a wire.",
               v33 ? L"3.3" : L"1.8", g_board->spiSelect, v33 ? L"5 V" : L"3.3 V or 5 V");
}

void PwmWords(int index, wchar_t *now, size_t nowSize, wchar_t *words, size_t size)
{
    const PwmSetting &s = g_pwm->Get(index);
    const double us = s.share * 1e6 / s.actual;
    wchar_t hz[32];
    FormatHz(s.actual, hz, ARRAYSIZE(hz));
    if (us >= 1000) swprintf_s(now, nowSize, L"%.1f %%, high for %.2f ms at %ls", s.share * 100, us / 1000, hz);
    else swprintf_s(now, nowSize, L"%.1f %%, high for %.3g \x00B5s at %ls", s.share * 100, us, hz);
    // Four lines at most: the page has no room for more.
    swprintf_s(words, size, L"Servo: 50 Hz, 5 to 10 %%, and its own 5 V supply.\nLED: use a resistor. Motor: use a driver board.%ls",
               g_board->header[g_board->pwm[index].pin - 1].v33 ? L"" : L"\nMany servos and driver boards need 3.3 V: use pin 36 or 40.");
}

void DrawSide(HDC dc)
{
    Shape(dc, Box(kSideX, kMapY, kSideW, 320), kCard, kLine, 8);
    Shape(dc, Box(kSideX, kMapY + 328, kSideW, kMapH - 328), kCard, kLine, 8);
    const HeaderPin &p = g_board->header[g_selected - 1];
    wchar_t text[64], level[64], about[480];
    swprintf_s(text, L"Pin %d", g_selected);
    Text(dc, g_big, kInk, text, Box(kSideX + 16, kMapY + 10, 150, 38), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    if (p.kind == Kind::Gpio)
        Text(dc, g_font, kSoft, p.chip, Box(kSideX + 170, kMapY + 14, 202, 34), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    PinWords(g_selected, level, ARRAYSIZE(level), about, ARRAYSIZE(about));
    const RECT band = Box(kSideX + 16, kMapY + 52, kSideW - 32, 30);
    const COLORREF color = PinColor(p);
    Shape(dc, band, color, color, 6);
    Text(dc, g_bold, p.kind == Kind::Power33 ? kInk : RGB(255, 255, 255), level, band, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    if (g_problem) {
        Text(dc, g_font, kInk, g_problem, Box(kSideX + 16, kMapY + 94, kSideW - 32, 218), DT_LEFT | DT_WORDBREAK);
        return;
    }
    const int bus = g_header->BusOf(g_selected);
    if (bus >= 0) {
        wchar_t words[640];
        BusWords(bus, words, ARRAYSIZE(words));
        swprintf_s(text, L"%ls %ls", g_board->buses[bus].name, g_selected == g_board->buses[bus].sda ? L"data (SDA)" : L"clock (SCL)");
        Text(dc, g_bold, kInk, text, Box(kSideX + 16, kMapY + 94, 170, 34), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        Text(dc, g_font, kInk, words, Box(kSideX + 16, kMapY + 140, kSideW - 32, 174), DT_LEFT | DT_WORDBREAK);
        return;
    }
    if (g_header->Serial(g_selected)) {
        wchar_t words[480];
        SerialWords(words, ARRAYSIZE(words));
        swprintf_s(text, L"%ls %ls", g_board->serial, g_selected == kSerialTx ? L"sends (TX)" : L"receives (RX)");
        Text(dc, g_bold, kInk, text, Box(kSideX + 16, kMapY + 94, 170, 34), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        Text(dc, g_font, kInk, words, Box(kSideX + 16, kMapY + 140, kSideW - 32, 174), DT_LEFT | DT_WORDBREAK);
        return;
    }
    if (g_header->Spi(g_selected)) {
        wchar_t words[480];
        SpiWords(words, ARRAYSIZE(words));
        static const wchar_t *const roles[] = { L"data out (MOSI)", L"data in (MISO)", L"clock (SCLK)", L"chip select (CS)" };
        swprintf_s(text, L"%ls %ls", g_board->spi, roles[g_selected == kSpiMosi ? 0 : g_selected == kSpiMiso ? 1 : g_selected == kSpiClock ? 2 : 3]);
        Text(dc, g_bold, kInk, text,
             Box(kSideX + 16, kMapY + 94, 200, 34), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        Text(dc, g_font, kInk, words, Box(kSideX + 16, kMapY + 140, kSideW - 32, 174), DT_LEFT | DT_WORDBREAK);
        return;
    }
    if (!g_header->Usable(g_selected)) {
        Text(dc, g_font, kInk, about, Box(kSideX + 16, kMapY + 96, kSideW - 32, 200), DT_LEFT | DT_WORDBREAK);
        return;
    }
    if (PwmOn(g_selected)) {
        wchar_t now[80], words[480];
        PwmWords(PwmOf(g_selected), now, ARRAYSIZE(now), words, ARRAYSIZE(words));
        Text(dc, g_bold, kInk, now, Box(kSideX + 16, kMapY + 206, kSideW - 32, 24), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        Text(dc, g_font, kInk, words, Box(kSideX + 16, kMapY + 232, kSideW - 32, 84), DT_LEFT | DT_WORDBREAK);
        return;
    }
    const Mode mode = g_header->GetMode(g_selected);
    if (mode == Mode::Input) {
        const bool high = g_header->High(g_selected);
        const RECT r = Box(kSideX + 16, kMapY + 138, kSideW - 32, 44);
        Shape(dc, r, high ? RGB(255, 214, 92) : RGB(238, 240, 243), kLine, 8);
        Text(dc, g_big, kInk, high ? L"High" : L"Low", r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else if (mode == Mode::Off) {
        Text(dc, g_font, kSoft, L"Not in use by this program.", Box(kSideX + 16, kMapY + 138, kSideW - 32, 44), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    Text(dc, g_font, kInk, about, Box(kSideX + 16, kMapY + 196, kSideW - 32, 120), DT_LEFT | DT_WORDBREAK);
}

void DrawWindow(HDC dc, RECT client, bool)
{
    HBRUSH page = CreateSolidBrush(kPage);
    FillRect(dc, &client, page);
    DeleteObject(page);
    Text(dc, g_big, kInk, L"40-pin header", Box(kMapX, 8, 300, 40), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    if (g_simulated) Text(dc, g_bold, kWarn, L"Simulation: no real pin is switched", Box(220, 10, 330, 40), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    Shape(dc, Box(kMapX - 1, kMapY - 1, kMapW + 2, kMapH + 2), kCard, kLine, 8);
    DrawSide(dc);
    DrawBoard(dc);

    const struct { COLORREF color; const wchar_t *text; int width; } legend[] = {
        { k33, L"3.3 V pin", 92 }, { g_board == &kNova ? k18 : kReserved, g_board == &kNova ? L"1.8 V pin" : L"1.8 V only", 92 }, { k5, L"5 V supply", 98 }, { kSupply33, L"3.3 V supply", 108 }, { kGround, L"Ground", 78 } };
    int x = kMapX + 4;
    for (const auto &item : legend) {
        Shape(dc, Box(x, 617, 12, 12), item.color, item.color, 12);
        Text(dc, g_small, kSoft, item.text, Box(x + 17, 611, item.width - 17, 24), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        x += item.width;
    }
    if (g_notice[0]) Text(dc, g_bold, kWarn, g_notice, Box(kSideX, 606, kSideW, 40), DT_LEFT | DT_VCENTER | DT_WORDBREAK);
}

// ---- behaviour ----

void Check(HWND button, bool on) { SendMessageW(button, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0); }

// Three choices for a pin, or four when it has a PWM channel.
void PlaceModes()
{
    const bool pwm = PwmOf(g_selected) >= 0;
    HWND const buttons[] = { g_off, g_input, g_output, g_pwmMode };
    for (int i = 0; i < 4; i++) {
        const RECT r = pwm ? Box(kSideX + 16 + i * 91, kMapY + 94, 83, 34) : Box(kSideX + 16 + min(i, 2) * 121, kMapY + 94, 114, 34);
        SetWindowPos(buttons[i], nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

void Refresh()
{
    const bool usable = !g_problem && g_header->Usable(g_selected);
    const Mode mode = g_header->GetMode(g_selected);
    const int pwm = PwmOf(g_selected);
    const bool wave = PwmOn(g_selected);
    HWND focus = GetFocus();
    PlaceModes();
    ShowWindow(g_pwmMode, pwm >= 0 ? SW_SHOWNA : SW_HIDE);
    for (HWND part : { g_pwmHzLabel, g_pwmHz, g_pwmDutyLabel, g_pwmDuty }) ShowWindow(part, wave ? SW_SHOWNA : SW_HIDE);
    if (wave) {
        const PwmSetting &set = g_pwm->Get(pwm);
        const int position = (int)(set.share * 1000 + 0.5);
        if (SendMessageW(g_pwmDuty, TBM_GETPOS, 0, 0) != position) SendMessageW(g_pwmDuty, TBM_SETPOS, TRUE, position);
        wchar_t hz[32], shown[32];
        FormatHz(set.hz, hz, ARRAYSIZE(hz));
        GetWindowTextW(g_pwmHz, shown, ARRAYSIZE(shown));
        if (!(focus && IsChild(g_pwmHz, focus)) && wcscmp(hz, shown)) SetWindowTextW(g_pwmHz, hz);
    }
    for (HWND button : { g_off, g_input, g_output }) ShowWindow(button, usable ? SW_SHOWNA : SW_HIDE);
    for (HWND button : { g_low, g_high }) ShowWindow(button, usable && mode == Mode::Output ? SW_SHOWNA : SW_HIDE);
    const int bus = g_problem ? -1 : g_header->BusOf(g_selected);
    ShowWindow(g_scan, bus >= 0 ? SW_SHOWNA : SW_HIDE);
    const bool serial = !g_problem && g_header->Serial(g_selected);
    ShowWindow(g_openTerminal, serial && g_serial.state == SerialState::Ready ? SW_SHOWNA : SW_HIDE);
    const bool spi = !g_problem && g_header->Spi(g_selected);
    ShowWindow(g_spiTest, spi && g_spi->State() == SpiState::Ready ? SW_SHOWNA : SW_HIDE);
    const wchar_t *scan = g_scanThread ? L"Stop" : L"Scan for devices";
    wchar_t name[320], old[320];
    GetWindowTextW(g_scan, old, ARRAYSIZE(old));
    if (wcscmp(scan, old)) SetWindowTextW(g_scan, scan);
    if (focus && focus != g_window && IsChild(g_window, focus)) {
        const HWND part = GetParent(focus) == g_window ? focus : GetParent(focus);    // the text of the frequency box
        if (!(GetWindowLongW(part, GWL_STYLE) & WS_VISIBLE)) SetFocus(g_map);
    }
    Check(g_off, mode == Mode::Off && !wave);
    Check(g_pwmMode, wave);
    Check(g_input, mode == Mode::Input);
    Check(g_output, mode == Mode::Output);
    Check(g_low, !g_header->High(g_selected));
    Check(g_high, g_header->High(g_selected));

    // What a screen reader says for the picture.
    const HeaderPin &p = g_board->header[g_selected - 1];
    swprintf_s(name, L"Pin %d, %ls%ls%ls%ls", g_selected, p.chip, p.kind != Kind::Gpio ? L"" : p.v33 ? L", 3.3 volts" : L", 1.8 volts",
               mode == Mode::Input ? L", input" : mode == Mode::Output ? L", output" : L"",
               mode == Mode::Off ? L"" : g_header->High(g_selected) ? L", high" : L", low");
    if (bus >= 0) {
        swprintf_s(old, L", %ls %ls", g_board->buses[bus].name, g_selected == g_board->buses[bus].sda ? L"data" : L"clock");
        wcscat_s(name, old);
        const ScanResult &r = g_scans[bus];
        if (r.state == ScanResult::Stuck) wcscat_s(name, L", the bus is stuck");
        if (r.state == ScanResult::Done) {
            swprintf_s(old, L", %d devices answered", r.count);
            wcscat_s(name, old);
            for (int address = kFirstAddress, shown = 0; address <= kLastAddress && shown < 8; address++)
                if (r.found[address]) {
                    swprintf_s(old, L", %02X", address);
                    wcscat_s(name, old);
                    shown++;
                }
        }
    }
    if (serial) wcscat_s(name, g_selected == kSerialTx ? L", serial port, sends" : L", serial port, receives");
    if (spi) {
        static const wchar_t *const results[] = { L"", L", test passed", L", test: nothing came back", L", test: other bytes came back", L", test: the bus did not open" };
        swprintf_s(old, L", %ls%ls", SpiName(g_selected), results[(int)g_spiResult]);
        wcscat_s(name, old);
    }
    if (wave) {
        wchar_t now[80], words[480];
        PwmWords(pwm, now, ARRAYSIZE(now), words, ARRAYSIZE(words));
        swprintf_s(old, L", PWM, %ls", now);
        wcscat_s(name, old);
    }
    GetWindowTextW(g_map, old, ARRAYSIZE(old));
    if (wcscmp(name, old)) {
        SetWindowTextW(g_map, name);
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, g_map, OBJID_CLIENT, CHILDID_SELF);
    }
    InvalidateRect(g_map, nullptr, FALSE);
    InvalidateRect(g_window, nullptr, FALSE);
}

void Select(int pin)
{
    if (pin < 1 || pin > kHeaderPins) return;
    g_selected = pin;
    g_notice[0] = 0;
    Refresh();
}

void SetMode(int pin, Mode mode)
{
    g_notice[0] = 0;
    if (PwmOn(pin)) g_pwm->Stop(PwmIndex(pin));
    switch (g_header->SetMode(pin, mode)) {
    case OpenBusy: swprintf_s(g_notice, L"Another program is using pin %d.", pin); break;
    case OpenFailed: swprintf_s(g_notice, L"Windows did not let this program use pin %d.", pin); break;
    default: break;
    }
}

void StartPwm()
{
    const int index = PwmOf(g_selected);
    if (index < 0) return;
    SetMode(g_selected, Mode::Off);    // the GPIO lets go first
    switch (g_pwm->Start(index)) {
    case PwmResult::Busy: swprintf_s(g_notice, L"Another program is using the PWM of pin %d.", g_selected); break;
    case PwmResult::Failed: swprintf_s(g_notice, L"Windows did not start the PWM of pin %d.", g_selected); break;
    default: break;
    }
}

void PwmHz(const wchar_t *text)
{
    const int index = PwmOf(g_selected);
    if (!PwmOn(g_selected)) return;
    double hz = 0;
    g_notice[0] = 0;
    if (!ParseHz(text, &hz)) {
        wcscpy_s(g_notice, L"Type a frequency from 0.1 Hz to 1 MHz, such as 50 Hz or 20 kHz.");
        return;
    }
    if (hz == g_pwm->Get(index).hz) return;
    if (!g_pwm->SetHz(index, hz)) swprintf_s(g_notice, L"The PWM of pin %d stopped answering and was turned off.", g_selected);
}

void PwmHzTyped()
{
    wchar_t text[32];
    GetWindowTextW(g_pwmHz, text, ARRAYSIZE(text));
    PwmHz(text);
}

void PwmDuty()
{
    if (!PwmOn(g_selected)) return;
    g_notice[0] = 0;
    if (!g_pwm->SetShare(PwmOf(g_selected), SendMessageW(g_pwmDuty, TBM_GETPOS, 0, 0) / 1000.0))
        swprintf_s(g_notice, L"The PWM of pin %d stopped answering and was turned off.", g_selected);
}

void ReadAll()
{
    g_notice[0] = 0;
    int refused = 0;
    for (int pin = 1; pin <= kHeaderPins; pin++)
        if (g_header->Usable(pin) && !PwmOn(pin) && g_header->GetMode(pin) == Mode::Off && g_header->SetMode(pin, Mode::Input) != OpenOk) refused = pin;
    if (refused) swprintf_s(g_notice, L"Pin %d and maybe others are in use by another program.", refused);
}

DWORD WINAPI ScanThread(void *bus)
{
    g_scanned = ScanBus(g_i2c, (int)(INT_PTR)bus, &g_stopScan);
    PostMessageW(g_window, kScanned, (WPARAM)bus, 0);
    return 0;
}

void StopScan(DWORD wait)
{
    if (!g_scanThread) return;
    InterlockedExchange(&g_stopScan, 1);
    WaitForSingleObject(g_scanThread, wait);
}

void Scan()
{
    const int bus = g_header->BusOf(g_selected);
    if (g_scanThread) {
        StopScan(0);    // kScanned follows
        return;
    }
    if (bus < 0) return;
    g_notice[0] = 0;
    g_stopScan = 0;
    g_scanThread = CreateThread(nullptr, 0, ScanThread, (void *)(INT_PTR)bus, 0, nullptr);
    g_scans[bus] = {};
    g_scans[bus].state = g_scanThread ? ScanResult::Running : ScanResult::Refused;
}

void TestSpi()
{
    g_notice[0] = 0;
    for (int speed : { 1, 10, 25 }) {
        g_spiSpeed = speed;
        g_spiResult = TestSpiWire(g_spi, 0, speed * 1000000);
        if (g_spiResult != SpiTest::Same) break;
    }
}

void Poll()
{
    if (!g_header->Poll()) return;
    if (g_header->LostPin()) swprintf_s(g_notice, L"Pin %d stopped answering and was released.", g_header->LostPin());
    Refresh();
}

LRESULT CALLBACK MapProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_PAINT: Buffered(window, DrawMap); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PRINTCLIENT: {
        RECT client;
        GetClientRect(window, &client);
        DrawMap((HDC)wParam, client, false);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        SetFocus(window);
        const int x = GET_X_LPARAM(lParam), row = (int)((GET_Y_LPARAM(lParam) / g_scale - 2) / kRow);
        RECT client;
        GetClientRect(window, &client);
        if (row >= 0 && row < kHeaderPins / 2) Select(row * 2 + (x < client.right / 2 ? 1 : 2));
        return 0;
    }
    case WM_GETDLGCODE: return DLGC_WANTARROWS;
    case WM_KEYDOWN:
        switch (wParam) {
        case VK_UP: Select(g_selected - 2); break;
        case VK_DOWN: Select(g_selected + 2); break;
        case VK_LEFT: if (!(g_selected & 1)) Select(g_selected - 1); break;
        case VK_RIGHT: if (g_selected & 1) Select(g_selected + 1); break;
        case VK_HOME: Select(1); break;
        case VK_END: Select(kHeaderPins); break;
        }
        return 0;
    case WM_SETFOCUS:
    case WM_KILLFOCUS: InvalidateRect(window, nullptr, FALSE); return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

void Layout()
{
    for (HFONT *font : { &g_font, &g_small, &g_bold, &g_big })
        if (*font) DeleteObject(*font);
    const auto make = [](double size, int weight) {
        return CreateFontW(-S(size), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    };
    g_font = make(14, FW_NORMAL);
    g_small = make(12.5, FW_NORMAL);
    g_bold = make(13.5, FW_SEMIBOLD);
    g_big = make(24, FW_SEMIBOLD);
    const struct { HWND window; int x, y, w, h; } places[] = {
        { g_map, kMapX, kMapY, kMapW, kMapH },
        { g_off, kSideX + 16, kMapY + 94, 114, 34 },
        { g_input, kSideX + 137, kMapY + 94, 114, 34 },
        { g_output, kSideX + 258, kMapY + 94, 114, 34 },
        { g_low, kSideX + 16, kMapY + 138, 174, 44 },
        { g_high, kSideX + 198, kMapY + 138, 174, 44 },
        { g_scan, kSideX + 222, kMapY + 94, 150, 34 },
        { g_openTerminal, kSideX + 222, kMapY + 94, 150, 34 },
        { g_spiTest, kSideX + 222, kMapY + 94, 150, 34 },
        { g_pwmMode, kSideX + 289, kMapY + 94, 83, 34 },
        { g_pwmHzLabel, kSideX + 16, kMapY + 141, 78, 22 },
        { g_pwmHz, kSideX + 98, kMapY + 137, 130, 220 },
        { g_pwmDutyLabel, kSideX + 16, kMapY + 175, 78, 22 },
        { g_pwmDuty, kSideX + 92, kMapY + 170, 284, 34 },
        { g_readAll, kSideX + 118, 14, 126, 32 },
        { g_releaseAll, kSideX + 252, 14, 136, 32 },
    };
    for (const auto &p : places) {
        const RECT r = Box(p.x, p.y, p.w, p.h);
        SetWindowPos(p.window, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
        SendMessageW(p.window, WM_SETFONT, (WPARAM)(p.window == g_low || p.window == g_high ? g_bold : g_font), TRUE);
    }
    PlaceModes();
}

// The size for this screen: its scaling, but never taller than the desktop.
void Fit(HWND window, UINT dpi, bool center)
{
    MONITORINFO monitor = { sizeof monitor };
    GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor);
    const RECT work = monitor.rcWork;
    RECT frame = {};
    AdjustWindowRectExForDpi(&frame, (DWORD)GetWindowLongW(window, GWL_STYLE), FALSE, 0, dpi);
    const int extraW = frame.right - frame.left, extraH = frame.bottom - frame.top;
    g_scale = min(dpi / 96.0, min((work.right - work.left - extraW) / (double)kWidth, (work.bottom - work.top - extraH) / (double)kHeight));
    g_scale = max(g_scale, 0.5);
    const int w = S(kWidth) + extraW, h = S(kHeight) + extraH;
    RECT now;
    GetWindowRect(window, &now);
    const int x = center ? (work.left + work.right - w) / 2 : max(work.left, min(now.left, work.right - w));
    const int y = center ? (work.top + work.bottom - h) / 2 : max(work.top, min(now.top, work.bottom - h));
    SetWindowPos(window, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    Layout();
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_CREATE: {
        g_window = window;
        const auto child = [&](const wchar_t *type, const wchar_t *text, DWORD style, int id) {
            return CreateWindowExW(0, type, text, WS_CHILD | WS_TABSTOP | style, 0, 0, 0, 0, window, (HMENU)(INT_PTR)id, g_instance, nullptr);
        };
        // Check boxes that look like buttons: a screen reader tells which is
        // on, and moving the focus never switches a pin.
        const DWORD choice = BS_CHECKBOX | BS_PUSHLIKE;
        g_map = child(L"PinControlMap", L"", WS_VISIBLE, IdMap);
        g_off = child(L"BUTTON", L"Not used", choice, IdOff);
        g_input = child(L"BUTTON", L"Input", choice, IdInput);
        g_output = child(L"BUTTON", L"Output", choice, IdOutput);
        g_low = child(L"BUTTON", L"Low (off)", choice, IdLow);
        g_high = child(L"BUTTON", L"High (on)", choice, IdHigh);
        g_scan = child(L"BUTTON", L"Scan for devices", BS_PUSHBUTTON, IdScan);
        g_openTerminal = child(L"BUTTON", L"Open terminal", BS_PUSHBUTTON, IdTerminal);
        g_spiTest = child(L"BUTTON", L"Test with a wire", BS_PUSHBUTTON, IdSpiTest);
        g_pwmMode = child(L"BUTTON", L"PWM", choice, IdPwm);
        g_pwmHzLabel = child(L"STATIC", L"Frequency", SS_LEFT, 0);
        g_pwmHz = child(L"COMBOBOX", L"", CBS_DROPDOWN | CBS_AUTOHSCROLL | WS_VSCROLL, IdPwmHz);
        for (const wchar_t *hz : { L"50 Hz", L"100 Hz", L"1 kHz", L"5 kHz", L"20 kHz", L"25 kHz" }) SendMessageW(g_pwmHz, CB_ADDSTRING, 0, (LPARAM)hz);
        g_pwmDutyLabel = child(L"STATIC", L"Duty cycle", SS_LEFT, 0);
        g_pwmDuty = child(TRACKBAR_CLASSW, L"Duty cycle", TBS_HORZ | TBS_AUTOTICKS, IdPwmDuty);
        SendMessageW(g_pwmDuty, TBM_SETRANGE, FALSE, MAKELPARAM(0, 1000));
        SendMessageW(g_pwmDuty, TBM_SETTICFREQ, 100, 0);
        SendMessageW(g_pwmDuty, TBM_SETLINESIZE, 0, 1);
        SendMessageW(g_pwmDuty, TBM_SETPAGESIZE, 0, 50);
        for (HWND label : { g_pwmHzLabel, g_pwmDutyLabel }) SetWindowLongW(label, GWL_STYLE, GetWindowLongW(label, GWL_STYLE) & ~WS_TABSTOP);
        g_readAll = child(L"BUTTON", L"Read all pins", WS_VISIBLE | BS_PUSHBUTTON, IdReadAll);
        g_releaseAll = child(L"BUTTON", L"Stop using all", WS_VISIBLE | BS_PUSHBUTTON, IdReleaseAll);
        EnableWindow(g_readAll, !g_problem);
        EnableWindow(g_releaseAll, !g_problem);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == IdPwmHz) {
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                wchar_t text[32] = L"";
                const LRESULT item = SendMessageW(g_pwmHz, CB_GETCURSEL, 0, 0);
                if (item >= 0) SendMessageW(g_pwmHz, CB_GETLBTEXT, (WPARAM)item, (LPARAM)text);
                PwmHz(text);
            } else if (HIWORD(wParam) == CBN_KILLFOCUS) PwmHzTyped();
            else return 0;
            Refresh();
            return 0;
        }
        if (LOWORD(wParam) == IDOK) {    // Enter in the frequency box
            if (GetFocus() && IsChild(g_pwmHz, GetFocus())) PwmHzTyped(), Refresh();
            return 0;
        }
        if (HIWORD(wParam) != BN_CLICKED) return 0;
        switch (LOWORD(wParam)) {
        case IdOff: SetMode(g_selected, Mode::Off); break;
        case IdInput: SetMode(g_selected, Mode::Input); break;
        case IdOutput: SetMode(g_selected, Mode::Output); break;
        case IdLow:
        case IdHigh:
            g_notice[0] = 0;
            if (!g_header->SetLevel(g_selected, LOWORD(wParam) == IdHigh))
                swprintf_s(g_notice, L"Pin %d stopped answering and was released.", g_selected);
            break;
        case IdScan: Scan(); break;
        case IdTerminal: ShowTerminal(g_instance, window, g_serial, g_simulated, g_scale); return 0;
        case IdSpiTest: TestSpi(); break;
        case IdReadAll: ReadAll(); break;
        case IdPwm: StartPwm(); break;
        case IdReleaseAll: g_notice[0] = 0; g_pwm->StopAll(); g_header->ReleaseAll(); break;
        default: return 0;
        }
        Refresh();
        return 0;
    case WM_HSCROLL:
        if ((HWND)lParam == g_pwmDuty) PwmDuty(), Refresh();
        return 0;
    case WM_CTLCOLORSTATIC: SetBkColor((HDC)wParam, kCard); return (LRESULT)GetStockObject(WHITE_BRUSH);
    case WM_TIMER: Poll(); return 0;
    case kScanned:
        WaitForSingleObject(g_scanThread, INFINITE);
        CloseHandle(g_scanThread);
        g_scanThread = nullptr;
        g_scans[wParam] = g_scanned;
        Refresh();
        return 0;
    case WM_PAINT: Buffered(window, DrawWindow); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PRINTCLIENT: {
        RECT client;
        GetClientRect(window, &client);
        DrawWindow((HDC)wParam, client, false);
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(wParam) != WA_INACTIVE && !HIWORD(wParam)) SetFocus(g_map);
        return 0;
    case WM_DPICHANGED: Fit(window, HIWORD(wParam), false); Refresh(); return 0;
    case WM_ENDSESSION:
        if (wParam) g_pwm->StopAll(), g_header->ReleaseAll();
        return 0;
    case WM_DESTROY:
        KillTimer(window, kPollTimer);
        StopScan(2000);
        CloseTerminal();
        g_pwm->StopAll();
        g_header->ReleaseAll();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

// The warning before the first use. False: the user would rather leave.
// "Don't show this again" counts only together with "I understand".
const wchar_t kSettings[] = L"Software\\NovaPinControl", kHideWarning[] = L"HideWarning";

bool Warn(HWND window)
{
    DWORD hide = 0, size = sizeof hide;
    if (RegGetValueW(HKEY_CURRENT_USER, kSettings, kHideWarning, RRF_RT_REG_DWORD, nullptr, &hide, &size) == ERROR_SUCCESS && hide == 1) return true;
    const TASKDIALOG_BUTTON buttons[] = { { IDOK, L"I understand" }, { IDCLOSE, L"Close Pin Control" } };
    TASKDIALOGCONFIG config = { sizeof config };
    config.hwndParent = window;
    config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    config.pszWindowTitle = kTitle;
    config.pszMainIcon = TD_WARNING_ICON;
    config.pszMainInstruction = L"A wrong connection can permanently damage the board";
    config.pszContent = L"\x2022 Check the voltage first. Green pins are 3.3 V, purple pins and the analog inputs 1.8 V only. Never connect 5 V to any of them.\n"
                        L"\x2022 Shut down and unplug the board before you add or move a wire.\n"
                        L"\x2022 Before you set a pin to Output, make sure nothing else drives that wire. Never join two outputs, or an output and a supply or ground pin.\n"
                        L"\x2022 Pins cannot power things. Use a resistor for an LED, and a driver board for a motor or relay.";
    config.pszVerificationText = L"Don't show this again";
    config.cButtons = ARRAYSIZE(buttons);
    config.pButtons = buttons;
    config.nDefaultButton = IDOK;
    int button = 0;
    BOOL checked = FALSE;
    if (FAILED(TaskDialogIndirect(&config, &button, nullptr, &checked)))
        return MessageBoxW(window, config.pszContent, config.pszMainInstruction, MB_OKCANCEL | MB_ICONWARNING) == IDOK;
    if (button != IDOK) return false;
    const DWORD one = 1;
    if (checked) RegSetKeyValueW(HKEY_CURRENT_USER, kSettings, kHideWarning, REG_DWORD, &one, sizeof one);
    return true;
}

bool g_known;    // the computer is one of the boards

const wchar_t *FindProblem(const Backend *backend)
{
    if (g_simulated) return nullptr;
    if (!g_known) return L"This program knows the pins of the Indiedroid Nova and the ODROID-M2, and this is another computer. Nothing can be switched here.";
    if (!backend && g_spi->State() == SpiState::NoDriver)
        return L"The driver of the header's SPI bus is missing or did not start, and until it does, Windows offers none of the header's pins.\n\n"
               L"Install rk3xspi from the driver package, then open this program again.";
    if (!backend)
        return L"Windows has no pins for programs. They are off in the board's setup menu until you turn them on:\n\n"
               L"1. Restart, and press Esc when the logo shows.\n"
               L"2. Device Manager, Rockchip Platform Configuration, ACPI / Device Tree.\n"
               L"3. Set \"Header GPIO for Apps\" to Enabled, save, and restart.";
    if (!g_header->CountOk())
        return L"The firmware offers a different set of pins than this program knows, so the numbers could be wrong. "
               L"Use the program and the firmware of the same release.";
    return nullptr;
}

#ifdef PREVIEW
// PinControl-x64.exe --simulate --render out.bmp select scale [none|other|fan|gpio|stuck|idle] [odroid]
void Render(const wchar_t *path, HWND window)
{
    RECT client;
    GetClientRect(window, &client);
    if (window == g_window) client = { 0, 0, S(kWidth), S(kHeight) };
    HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
    BITMAPINFO info = {};
    info.bmiHeader = { sizeof info.bmiHeader, client.right, client.bottom, 1, 32, BI_RGB };
    void *bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    SelectObject(dc, bitmap);
    if (window == g_window) DrawWindow(dc, client, false);
    else FillRect(dc, &client, (HBRUSH)(COLOR_BTNFACE + 1));
    for (HWND child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        if (!(GetWindowLongW(child, GWL_STYLE) & WS_VISIBLE)) continue;
        RECT r;
        GetWindowRect(child, &r);
        MapWindowPoints(nullptr, window, (POINT *)&r, 2);
        HDC own = CreateCompatibleDC(dc);
        SelectObject(own, CreateCompatibleBitmap(screen, r.right - r.left, r.bottom - r.top));
        SendMessageW(child, WM_PRINTCLIENT, (WPARAM)own, PRF_CLIENT | PRF_ERASEBKGND);
        BitBlt(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, own, 0, 0, SRCCOPY);
        DeleteDC(own);
    }
    GdiFlush();
    const DWORD size = client.right * client.bottom * 4;
    const BITMAPFILEHEADER header = { 0x4D42, (DWORD)(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)) + size, 0, 0, sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) };
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD done;
    WriteFile(file, &header, sizeof header, &done, nullptr);
    WriteFile(file, &info.bmiHeader, sizeof info.bmiHeader, &done, nullptr);
    WriteFile(file, bits, size, &done, nullptr);
    CloseHandle(file);
}
#endif
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR commandLine, int show)
{
    g_instance = instance;
    g_simulated = wcsstr(commandLine, L"--simulate") != nullptr;
    // One window: two would fight over the pins.
    CreateMutexW(nullptr, FALSE, g_simulated ? L"Local\\NovaPinControlSimulated" : L"Local\\NovaPinControl");
#ifndef PREVIEW
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND other = FindWindowW(L"PinControlWindow", nullptr)) {
            if (IsIconic(other)) ShowWindow(other, SW_RESTORE);
            SetForegroundWindow(other);
        }
        return 0;
    }
#endif
    g_known = ChooseBoard();
#ifdef PREVIEW
    if (wcsstr(commandLine, L" odroid")) g_board = &kOdroidM2;
#endif
    int count = g_board->appPins;
    bool first = true, second = false, serial = true, spi = true;    // simulated: the first pair is a bus
#ifdef PREVIEW
    if (wcsstr(commandLine, L" gpio")) first = serial = spi = false;
    if (wcsstr(commandLine, L" stuck")) second = true;
    if (wcsstr(commandLine, L" fan")) count = g_board->appPins + 1;
    if (wcsstr(commandLine, L" other") || wcsstr(commandLine, L" none")) g_simulated = false;
#endif
    Backend *backend = g_simulated ? CreateSimulatedBackend(count - 2 * first - 2 * second) : g_known ? CreateWindowsBackend() : nullptr;
    g_i2c = g_simulated ? CreateSimulatedI2c(first, second) : backend ? CreateWindowsI2c() : nullptr;
    if (!g_simulated && backend) g_serial = FindSerialPort();
    if (g_simulated && serial) {
        g_serial.state = wcsstr(commandLine, L" stuck") ? SerialState::NoDriver : SerialState::Ready;
        wcscpy_s(g_serial.name, L"COM3");
    }
    g_spi = g_simulated ? CreateSimulatedSpi(!spi ? SpiState::None : wcsstr(commandLine, L" stuck") ? SpiState::NoDriver : SpiState::Ready) : CreateWindowsSpi();
    static Header header(backend, g_i2c && g_i2c->Offered(0), g_i2c && g_i2c->Offered(1), g_serial.state != SerialState::None,
                         g_spi->State() != SpiState::None);
    g_header = &header;
#ifdef PREVIEW
    const PwmState pretend = wcsstr(commandLine, L" stuck") ? PwmState::NoDriver : wcsstr(commandLine, L" gpio") ? PwmState::None : PwmState::Ready;
#else
    constexpr PwmState pretend = PwmState::Ready;
#endif
    static PwmPanel pwm(g_simulated ? CreateSimulatedPwm(pretend) : CreateWindowsPwm());
    g_pwm = &pwm;
    const INITCOMMONCONTROLSEX controls = { sizeof controls, ICC_BAR_CLASSES };
    InitCommonControlsEx(&controls);
    g_problem = FindProblem(backend);

    WNDCLASSEXW type = { sizeof type };
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    type.lpfnWndProc = MapProc;
    type.lpszClassName = L"PinControlMap";
    RegisterClassExW(&type);
    type.lpfnWndProc = WindowProc;
    type.lpszClassName = L"PinControlWindow";
    RegisterClassExW(&type);
    HWND window = CreateWindowExW(0, L"PinControlWindow", kTitle, (WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX)) | WS_CLIPCHILDREN,
                                  CW_USEDEFAULT, CW_USEDEFAULT, 400, 300, nullptr, nullptr, instance, nullptr);
    if (!window) return 1;
    Fit(window, GetDpiForWindow(window), true);
    Select(1);
#ifdef PREVIEW
    if (const wchar_t *args = wcsstr(commandLine, L"--render ")) {
        wchar_t path[MAX_PATH];
        int select = 1;
        double scale = 1;
        swscanf_s(args + 9, L"%ls %d %lf", path, (unsigned)ARRAYSIZE(path), &select, &scale);
        g_scale = scale;
        SetWindowPos(window, nullptr, 0, 0, S(kWidth) + 40, S(kHeight) + 60, SWP_NOZORDER | SWP_NOMOVE);
        Layout();
        ShowWindow(window, SW_SHOWNA);
        if (g_simulated) {
            for (int pin : { 7, 11, 16, 27, 32 }) SetMode(pin, Mode::Input);
            for (int pin : { 12, 15, 36, 40 }) SetMode(pin, Mode::Output);
            g_header->SetLevel(15, true);
        }
        Select(select);
        if (const int bus = g_header->BusOf(select); bus >= 0 && !wcsstr(commandLine, L" idle")) {
            g_scans[bus] = ScanBus(g_i2c, bus, &g_stopScan);
            Refresh();
        }
        if (g_header->Spi(select) && wcsstr(commandLine, L" test")) TestSpi(), Refresh();
        if (wcsstr(commandLine, L" wave")) {
            StartPwm();
            PwmHz(L"50 Hz");
            SendMessageW(g_pwmDuty, TBM_SETPOS, TRUE, 75);
            PwmDuty();
            Refresh();
        }
        if (select == 37 && g_board == &kNova) SetMode(37, Mode::Input), Refresh();
        if (g_problem && wcsstr(commandLine, L" none")) g_problem = nullptr;
        if (!g_simulated && !g_problem) {
            g_problem = L"Windows has no pins for programs. They are off in the board's setup menu until you turn them on:\n\n"
                        L"1. Restart, and press Esc when the logo shows.\n"
                        L"2. Device Manager, Rockchip Platform Configuration, ACPI / Device Tree.\n"
                        L"3. Set \"Header GPIO for Apps\" to Enabled, save, and restart.";
            Refresh();
        }
        if (wcsstr(commandLine, L" terminal")) {
            ShowTerminal(instance, window, g_serial, true, scale);
            const HWND terminal = TerminalWindow();
            const auto pump = [](DWORD ms) {
                for (const ULONGLONG end = GetTickCount64() + ms; GetTickCount64() < end; Sleep(5))
                    for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
            };
            pump(200);
            SetWindowTextW(GetDlgItem(terminal, 205), L"Hello from pin 8");
            SendMessageW(terminal, WM_COMMAND, IDOK, 0);
            pump(200);
            SendMessageW(terminal, WM_COMMAND, 202, 0);
            pump(400);
            Render(path, terminal);
        } else
            Render(path, window);
        DestroyWindow(window);
        return 0;
    }
#endif
    ShowWindow(window, show);
    if (!g_problem && !g_simulated && !Warn(window)) {
        DestroyWindow(window);
        return 0;
    }
    SetTimer(window, kPollTimer, 100, nullptr);
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0)
        if (!IsDialogMessageW(window, &message) && !(TerminalWindow() && IsDialogMessageW(TerminalWindow(), &message))) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    return (int)message.wParam;
}
