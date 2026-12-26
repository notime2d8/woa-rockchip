// SPDX-License-Identifier: BSD-2-Clause-Patent
// The serial terminal: what arrives on pin 10, and a line to send on pin 8.
// One thread owns the port; the window hands it what to do.
#include "pins.h"
#include "serial.h"
#include <stdio.h>
#include <string>

namespace {
constexpr UINT kArrived = WM_APP + 1, kStatus = WM_APP + 2;    // lParam: a new std::wstring
constexpr int kKeep = 60000;                                   // characters shown
enum { IdSpeed = 200, IdEnding, IdWire, IdClear, IdText, IdLine, IdStatus, IdSpeedLabel, IdEndingLabel };

HINSTANCE g_instance;
HWND g_terminal, g_speed, g_ending, g_wire, g_clear, g_text, g_line, g_send, g_status, g_speedLabel, g_endingLabel;
HFONT g_font, g_fixed;
double g_scale;
SerialPort g_port;
bool g_simulated;

HANDLE g_thread;
SRWLOCK g_lock = SRWLOCK_INIT;
bool g_stop, g_test;           // these three under g_lock
int g_newSpeed;
std::string g_toSend;

void Tell(UINT message, const wchar_t *text)
{
    auto *copy = new std::wstring(text);
    if (!PostMessageW(g_terminal, message, 0, (LPARAM)copy)) delete copy;
}

const wchar_t *PortName() { return g_port.name[0] ? g_port.name : g_board->serial; }

void TellTest(const WireTest &test, int speed, bool works)
{
    wchar_t text[200];
    switch (test.result) {
    case WireTest::Same: swprintf_s(text, L"Wire test passed at %d baud: all 256 bytes came back.", speed); break;
    case WireTest::Nothing: wcscpy_s(text, works ? L"Nothing came back. The port itself works: check the wire on pins 8 and 10." : L"Nothing came back, and the port fails its own test too."); break;
    case WireTest::Different: swprintf_s(text, L"Wire test failed at %d baud: other bytes came back than were sent.", speed); break;
    case WireTest::Short: swprintf_s(text, L"Wire test failed at %d baud: only %d of 256 bytes came back.", speed, test.received); break;
    default: swprintf_s(text, L"Wire test failed: Windows could not send."); break;
    }
    Tell(kStatus, text);
}

DWORD WINAPI PortThread(void *)
{
    wchar_t text[200];
    DWORD error = 0;
    SerialIo *io = g_simulated ? CreateSimulatedSerial() : OpenSerial(g_port, &error);
    if (!io) {
        if (error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION) swprintf_s(text, L"Another program is using %ls. Close it, then open this window again.", PortName());
        else swprintf_s(text, L"Windows could not open %ls (error %lu).", PortName(), error);
        Tell(kStatus, text);
        return 0;
    }
    int speed = kUsualSpeed;
    unsigned char data[2048];
    for (;;) {
        AcquireSRWLockExclusive(&g_lock);
        const bool stop = g_stop, test = g_test;
        const int newSpeed = g_newSpeed;
        std::string send;
        send.swap(g_toSend);
        g_test = false;
        g_newSpeed = 0;
        ReleaseSRWLockExclusive(&g_lock);
        if (stop) break;
        if (newSpeed) {
            if (io->SetSpeed(newSpeed)) {
                speed = newSpeed;
                swprintf_s(text, L"%ls is open at %d baud (8 data bits, no parity, 1 stop bit).", PortName(), speed);
            } else swprintf_s(text, L"%ls did not accept %d baud.", PortName(), newSpeed);
            Tell(kStatus, text);
        }
        if (!send.empty() && !io->Write((const unsigned char *)send.data(), (int)send.size())) Tell(kStatus, L"Not everything was sent.");
        if (test) {
            const WireTest wire = TestWire(io, speed);
            TellTest(wire, speed, wire.result != WireTest::Nothing || TestInside(io, speed).result == WireTest::Same);
        }
        const int n = io->Read(data, sizeof data);
        if (n < 0) {
            Tell(kStatus, L"The serial port stopped working. Open this window again.");
            break;
        }
        if (n) {
            std::wstring words;
            for (int i = 0; i < n; i++) {
                const unsigned char c = data[i];
                if (c == '\n') words += L"\r\n";
                else if (c == '\t' || (c >= 0x20 && c < 0x7F) || c >= 0xA0) words += (wchar_t)c;
                else if (c != '\r') words += L'\x00B7';    // not a character
            }
            if (!words.empty()) Tell(kArrived, words.c_str());
        }
    }
    delete io;
    return 0;
}

void Layout()
{
    RECT client;
    GetClientRect(g_terminal, &client);
    const auto s = [](double v) { return (int)(v * g_scale + 0.5); };
    const int w = client.right, h = client.bottom, gap = s(12), row = s(30), text = s(20);
    const struct { HWND window; int x, y, w, h; } places[] = {
        { g_speedLabel, gap, gap + s(6), s(48), text }, { g_speed, gap + s(50), gap + s(2), s(100), s(320) },
        { g_wire, gap + s(166), gap, s(130), row }, { g_clear, gap + s(304), gap, s(80), row },
        { g_text, gap, gap * 2 + row, w - gap * 2, h - gap * 5 - row * 2 - text },
        { g_line, gap, h - gap * 2 - row - text, w - gap * 5 - s(264), row }, { g_send, w - gap - s(80), h - gap * 2 - row - text, s(80), row },
        { g_endingLabel, w - gap * 2 - s(262), h - gap * 2 - row - text + s(6), s(62), text },
        { g_ending, w - gap * 2 - s(200), h - gap * 2 - row - text + s(2), s(116), s(200) },
        { g_status, gap, h - gap - text, w - gap * 2, text },
    };
    for (const auto &p : places) SetWindowPos(p.window, nullptr, p.x, p.y, p.w, p.h, SWP_NOZORDER | SWP_NOACTIVATE);
}

void Fonts()
{
    if (g_font) DeleteObject(g_font);
    if (g_fixed) DeleteObject(g_fixed);
    const auto make = [](double size, const wchar_t *face) {
        return CreateFontW(-(int)(size * g_scale + 0.5), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
    };
    g_font = make(14, L"Segoe UI");
    g_fixed = make(14, L"Consolas");
    for (HWND child = GetWindow(g_terminal, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
        SendMessageW(child, WM_SETFONT, (WPARAM)(child == g_text || child == g_line ? g_fixed : g_font), TRUE);
}

void Send()
{
    static const char *const endings[] = { "\r\n", "\r", "\n", "" };
    wchar_t line[1024];
    const int length = GetWindowTextW(g_line, line, ARRAYSIZE(line));
    char bytes[3 * 1024 + 4];
    int n = length ? WideCharToMultiByte(CP_UTF8, 0, line, length, bytes, 3 * 1024, nullptr, nullptr) : 0;
    const int ending = (int)SendMessageW(g_ending, CB_GETCURSEL, 0, 0);
    for (const char *e = endings[ending < 0 || ending > 3 ? 0 : ending]; *e; e++) bytes[n++] = *e;
    AcquireSRWLockExclusive(&g_lock);
    g_toSend.append(bytes, n);
    ReleaseSRWLockExclusive(&g_lock);
    SetWindowTextW(g_line, L"");
    SetFocus(g_line);
}

void Stop()
{
    if (!g_thread) return;
    AcquireSRWLockExclusive(&g_lock);
    g_stop = true;
    ReleaseSRWLockExclusive(&g_lock);
    WaitForSingleObject(g_thread, INFINITE);    // a read lasts 30 ms, a write at most 5 s
    CloseHandle(g_thread);
    g_thread = nullptr;
}

LRESULT CALLBACK Proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_CREATE: {
        g_terminal = window;
        const auto child = [&](DWORD more, const wchar_t *type, const wchar_t *text, DWORD style, int id) {
            return CreateWindowExW(more, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, window, (HMENU)(INT_PTR)id, g_instance, nullptr);
        };
        g_speedLabel = child(0, L"STATIC", L"&Speed", 0, IdSpeedLabel);
        g_speed = child(0, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, IdSpeed);
        g_wire = child(0, L"BUTTON", L"&Test with a wire", BS_PUSHBUTTON | WS_TABSTOP, IdWire);
        g_clear = child(0, L"BUTTON", L"&Clear", BS_PUSHBUTTON | WS_TABSTOP, IdClear);
        g_text = child(WS_EX_CLIENTEDGE, L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP, IdText);
        g_line = child(WS_EX_CLIENTEDGE, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, IdLine);
        g_endingLabel = child(0, L"STATIC", L"&End with", 0, IdEndingLabel);
        g_ending = child(0, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, IdEnding);
        g_send = child(0, L"BUTTON", L"Send", BS_DEFPUSHBUTTON | WS_TABSTOP, IDOK);
        g_status = child(0, L"STATIC", L"Opening...", SS_NOPREFIX | SS_ENDELLIPSIS, IdStatus);
        wchar_t text[24];
        for (int speed : kSpeeds) {
            swprintf_s(text, L"%d", speed);
            const LRESULT i = SendMessageW(g_speed, CB_ADDSTRING, 0, (LPARAM)text);
            if (speed == kUsualSpeed) SendMessageW(g_speed, CB_SETCURSEL, i, 0);
        }
        for (const wchar_t *ending : { L"CR and LF", L"CR", L"LF", L"nothing" }) SendMessageW(g_ending, CB_ADDSTRING, 0, (LPARAM)ending);
        SendMessageW(g_ending, CB_SETCURSEL, 0, 0);
        SendMessageW(g_line, EM_SETLIMITTEXT, 1000, 0);
        SendMessageW(g_text, EM_SETLIMITTEXT, 0, 0);
        g_stop = g_test = false;
        g_toSend.clear();
        g_newSpeed = kUsualSpeed;
        g_thread = CreateThread(nullptr, 0, PortThread, nullptr, 0, nullptr);
        return 0;
    }
    case WM_SIZE: Layout(); return 0;
    case WM_GETMINMAXINFO: ((MINMAXINFO *)lParam)->ptMinTrackSize = { (LONG)(560 * g_scale), (LONG)(320 * g_scale) }; return 0;
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)lParam;
        g_scale = HIWORD(wParam) / 96.0;
        Fonts();
        SetWindowPos(window, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        Layout();
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(wParam) != WA_INACTIVE) SetFocus(g_line);
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDOK: Send(); break;
        case IDCANCEL: DestroyWindow(window); break;
        case IdClear: SetWindowTextW(g_text, L""); break;
        case IdWire:
            SetWindowTextW(g_status, L"Testing...");
            AcquireSRWLockExclusive(&g_lock);
            g_test = true;
            ReleaseSRWLockExclusive(&g_lock);
            break;
        case IdSpeed:
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                const LRESULT i = SendMessageW(g_speed, CB_GETCURSEL, 0, 0);
                if (i < 0 || i >= (LRESULT)ARRAYSIZE(kSpeeds)) break;
                AcquireSRWLockExclusive(&g_lock);
                g_newSpeed = kSpeeds[i];
                ReleaseSRWLockExclusive(&g_lock);
            }
            break;
        }
        return 0;
    case kArrived:
    case kStatus: {
        auto *text = (std::wstring *)lParam;
        if (message == kStatus) SetWindowTextW(g_status, text->c_str());
        else {
            const int length = GetWindowTextLengthW(g_text);
            if (length > kKeep) {
                SendMessageW(g_text, EM_SETSEL, 0, length - kKeep / 2);
                SendMessageW(g_text, EM_REPLACESEL, FALSE, (LPARAM)L"");
            }
            const int end = GetWindowTextLengthW(g_text);
            SendMessageW(g_text, EM_SETSEL, end, end);
            SendMessageW(g_text, EM_REPLACESEL, FALSE, (LPARAM)text->c_str());
        }
        delete text;
        return 0;
    }
    case WM_DESTROY: {
        Stop();
        MSG left;
        while (PeekMessageW(&left, window, kArrived, kStatus, PM_REMOVE)) delete (std::wstring *)left.lParam;
        g_terminal = nullptr;
        return 0;
    }
    }
    return DefWindowProcW(window, message, wParam, lParam);
}
}

void ShowTerminal(HINSTANCE instance, HWND over, const SerialPort &port, bool simulated, double scale)
{
    if (g_terminal) {
        if (IsIconic(g_terminal)) ShowWindow(g_terminal, SW_RESTORE);
        SetForegroundWindow(g_terminal);
        return;
    }
    g_instance = instance;
    g_port = port;
    g_simulated = simulated;
    g_scale = scale;
    WNDCLASSEXW type = { sizeof type };
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    type.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    type.lpfnWndProc = Proc;
    type.lpszClassName = L"PinControlTerminal";
    RegisterClassExW(&type);
    wchar_t title[64];
    swprintf_s(title, L"Serial port %ls (pins 8 and 10)", PortName());
    RECT r = {};
    GetWindowRect(over, &r);
    CreateWindowExW(0, type.lpszClassName, title, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, r.left + (int)(40 * scale), r.top + (int)(60 * scale),
                    (int)(680 * scale), (int)(460 * scale), nullptr, nullptr, instance, nullptr);
    if (!g_terminal) return;
    Fonts();
    Layout();
    ShowWindow(g_terminal, SW_SHOW);
}

HWND TerminalWindow() { return g_terminal; }
void CloseTerminal() { if (g_terminal) DestroyWindow(g_terminal); }
