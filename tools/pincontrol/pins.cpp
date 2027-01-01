// SPDX-License-Identifier: BSD-2-Clause-Patent
// The header maps. checkmap.py compares them with the firmware's SSDT.
#include <windows.h>
#include <wchar.h>
#include <initializer_list>
#include "pins.h"

// Pins 27 and 28: the schematic has the same level shifters and pull-ups as on
// 3 and 5, but on the board (2026-12-22) both float, so the parts are probably
// not fitted, and which chip pin is behind 27 is not proven (wiki: GPIO1_A0).
static const HeaderPin kNovaHeader[kHeaderPins] = {
    {  1, Kind::Power33,  -1, L"3.3 V", false, Pull::None, false },
    {  2, Kind::Power5,   -1, L"5 V", false, Pull::None, false },
    {  3, Kind::Gpio,     22, L"GPIO1_D7", true,  Pull::Up,   true },
    {  4, Kind::Power5,   -1, L"5 V", false, Pull::None, false },
    {  5, Kind::Gpio,     23, L"GPIO1_D6", true,  Pull::Up,   true },
    {  6, Kind::Ground,   -1, L"Ground", false, Pull::None, false },
    {  7, Kind::Gpio,      0, L"GPIO1_A6", false, Pull::Down, false },
    {  8, Kind::Gpio,      1, L"GPIO4_A3", true,  Pull::Down, false },
    {  9, Kind::Ground,   -1, L"Ground", false, Pull::None, false },
    { 10, Kind::Gpio,      2, L"GPIO4_A4", true,  Pull::Down, false },
    { 11, Kind::Gpio,      3, L"GPIO1_B4", false, Pull::Up,   false },
    { 12, Kind::Gpio,      4, L"GPIO0_D0", false, Pull::Down, false },
    { 13, Kind::Gpio,      5, L"GPIO1_B5", false, Pull::Up,   false },
    { 14, Kind::Ground,   -1, L"Ground", false, Pull::None, false },
    { 15, Kind::Gpio,      6, L"GPIO3_C4", false, Pull::Up,   false },
    { 16, Kind::Gpio,      7, L"GPIO3_B0", false, Pull::Up,   false },
    { 17, Kind::Power33,  -1, L"3.3 V", false, Pull::None, false },
    { 18, Kind::Gpio,      8, L"GPIO3_B1", false, Pull::Down, false },
    { 19, Kind::Gpio,      9, L"GPIO3_B7", false, Pull::Down, false },
    { 20, Kind::Ground,   -1, L"Ground", false, Pull::None, false },
    { 21, Kind::Gpio,     10, L"GPIO3_C0", false, Pull::Down, false },
    { 22, Kind::Gpio,     11, L"GPIO3_C5", false, Pull::Up,   false },
    { 23, Kind::Gpio,     12, L"GPIO3_C1", false, Pull::Down, false },
    { 24, Kind::Gpio,     13, L"GPIO0_D3", false, Pull::Up,   false },
    { 25, Kind::Ground,   -1, L"Ground", false, Pull::None, false },
    { 26, Kind::Gpio,     14, L"GPIO3_C3", false, Pull::Down, false },
    { 27, Kind::Gpio,     24, L"GPIO1_C0", true,  Pull::None, false },
    { 28, Kind::Gpio,     25, L"GPIO1_C1", true,  Pull::None, false },
    { 29, Kind::Gpio,     15, L"GPIO1_A4", false, Pull::Down, false },
    { 30, Kind::Ground,   -1, L"Ground", false, Pull::None, false },
    { 31, Kind::Gpio,     16, L"GPIO1_B1", false, Pull::Down, false },
    { 32, Kind::Gpio,     17, L"GPIO4_A6", true,  Pull::Down, false },
    { 33, Kind::Gpio,     18, L"GPIO1_B2", false, Pull::Down, false },
    { 34, Kind::Ground,   -1, L"Ground", false, Pull::None, false },
    { 35, Kind::Reserved, -1, L"Sound", true,  Pull::Down, false },
    { 36, Kind::Gpio,     19, L"GPIO4_B5", true,  Pull::Down, false },
    { 37, Kind::Gpio,     20, L"GPIO4_A2", true,  Pull::Down, false },
    { 38, Kind::Gpio,     26, L"GPIO4_B4", true,  Pull::Up,   false },
    { 39, Kind::Ground,   -1, L"Ground", false, Pull::None, false },
    { 40, Kind::Gpio,     21, L"GPIO4_B3", true,  Pull::Up,   false },
};

static const Bus kNovaBuses[kBusCount] = { { L"I2C8", 3, 5 }, { L"I2C3", 27, 28 } };
static const PwmPin kNovaPwm[] = { { 12, L"PWM7" }, { 16, L"PWM9" }, { 18, L"PWM2" }, { 36, L"PWM12" }, { 40, L"PWM15" } };
const Board kNova = { L"Indiedroid Nova", kNovaHeader, 26, 38, kNovaBuses, kNovaPwm, ARRAYSIZE(kNovaPwm), L"UART0", L"SPI1", 26 };

// Hardkernel's wiki, "Expansion Connectors", board revision 1.0.
static const HeaderPin kM2Header[kHeaderPins] = {
    {  1, Kind::Power33,  -1, L"3.3 V", false, Pull::None, false },
    {  2, Kind::Power5,   -1, L"5 V", false, Pull::None, false },
    {  3, Kind::Gpio,     21, L"GPIO4_A7", true,  Pull::Down, false },
    {  4, Kind::Power5,   -1, L"5 V", false, Pull::None, false },
    {  5, Kind::Gpio,     22, L"GPIO4_A6", true,  Pull::Down, false },
    {  6, Kind::Ground,   -1, L"Ground", false, Pull::None, false },
    {  7, Kind::Gpio,      0, L"GPIO0_D0", true,  Pull::Down, false },
    {  8, Kind::Gpio,      1, L"GPIO3_C0", true,  Pull::Down, false },
    {  9, Kind::Ground,   -1, L"Ground", false, Pull::None, false },
    { 10, Kind::Gpio,      2, L"GPIO3_C1", true,  Pull::Down, false },
    { 11, Kind::Gpio,      3, L"GPIO3_D4", true,  Pull::Down, false },
    { 12, Kind::Gpio,      4, L"GPIO3_B2", true,  Pull::Down, false },
    { 13, Kind::Gpio,      5, L"GPIO3_D5", true,  Pull::Down, false },
    { 14, Kind::Ground,   -1, L"Ground", false, Pull::None, false },
    { 15, Kind::Gpio,      6, L"GPIO4_B3", true,  Pull::Up,   false },
    { 16, Kind::Gpio,      7, L"GPIO1_B2", true,  Pull::Down, false },
    { 17, Kind::Power33,  -1, L"3.3 V", false, Pull::None, false },
    { 18, Kind::Gpio,      8, L"GPIO1_B3", true,  Pull::Down, false },
    { 19, Kind::Gpio,      9, L"GPIO3_D2", true,  Pull::Down, false },
    { 20, Kind::Ground,   -1, L"Ground", false, Pull::None, false },
    { 21, Kind::Gpio,     10, L"GPIO3_D1", true,  Pull::Down, false },
    { 22, Kind::Gpio,     11, L"GPIO0_D4", true,  Pull::Up,   false },
    { 23, Kind::Gpio,     12, L"GPIO3_D3", true,  Pull::Down, false },
    { 24, Kind::Gpio,     13, L"GPIO0_D5", true,  Pull::Up,   false },
    { 25, Kind::Ground,   -1, L"Ground", false, Pull::None, false },
    { 26, Kind::Gpio,     14, L"GPIO1_B4", true,  Pull::Up,   false },
    { 27, Kind::Gpio,     23, L"GPIO4_B0", true,  Pull::Down, false },
    { 28, Kind::Gpio,     24, L"GPIO4_B1", true,  Pull::Up,   false },
    { 29, Kind::Gpio,     15, L"GPIO1_B7", true,  Pull::Up,   false },
    { 30, Kind::Ground,   -1, L"Ground", false, Pull::None, false },
    { 31, Kind::Gpio,     16, L"GPIO1_B6", true,  Pull::Up,   false },
    { 32, Kind::Gpio,     17, L"GPIO4_B4", true,  Pull::Up,   false },
    { 33, Kind::Gpio,     18, L"GPIO3_D0", true,  Pull::Up,   false },
    { 34, Kind::Ground,   -1, L"Ground", false, Pull::None, false },
    { 35, Kind::Gpio,     19, L"GPIO3_C7", true,  Pull::Up,   false },
    { 36, Kind::Gpio,     20, L"GPIO4_B5", true,  Pull::Down, false },
    { 37, Kind::Reserved, -1, L"Analog in", false, Pull::None, false },
    { 38, Kind::Reserved, -1, L"1.8 V", false, Pull::None, false },
    { 39, Kind::Ground,   -1, L"Ground", false, Pull::None, false },
    { 40, Kind::Reserved, -1, L"Analog in", false, Pull::None, false },
};

static const Bus kM2Buses[kBusCount] = { { L"I2C5", 3, 5 }, { L"I2C6", 27, 28 } };
static const PwmPin kM2Pwm[] = { { 7, L"PWM7" }, { 12, L"PWM3" }, { 15, L"PWM15" }, { 33, L"PWM8" } };
const Board kOdroidM2 = { L"ODROID-M2", kM2Header, 25, 0, kM2Buses, kM2Pwm, ARRAYSIZE(kM2Pwm), L"UART7", L"SPI0", 11 };

const Board *g_board = &kNova;

bool ChooseBoard()
{
    wchar_t name[128] = L"";
    DWORD size = sizeof name;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"SystemProductName", RRF_RT_REG_SZ, nullptr, name, &size) != ERROR_SUCCESS) return false;
    for (const Board *board : { &kNova, &kOdroidM2 })
        if (wcsstr(name, board->name)) {
            g_board = board;
            return true;
        }
    return false;
}
