// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, Notime2d8
// RK3588 Control: the speeds and temperatures of an RK3588 computer running
// Windows, in one window for mouse and keyboard.
//   RkControl.exe               this computer
//   RkControl.exe --simulate    a made-up one; nothing is changed
//   RkControl.exe --profiles-on    for the installer, no window: what Powersave and
//   RkControl.exe --profiles-off   Performance do to the processor, or as it was
//   RkControl.exe --graphics-set   this program's own, as administrator (graphics.h)
//   RkControl.exe --backup         opens the eMMC page (this program's own, as administrator)
#include "hw.h"
#include "graphics.h"
#include "../../emmcbackup/emmcbackup.h"
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <initializer_list>
#include <stdio.h>
#include <windowsx.h>

namespace {
const wchar_t kTitle[] = L"RK3588 Control", kKey[] = L"Software\\RkControl";
constexpr int kWidth = 860, kHeight = 620, kBarW = 184, kX = kBarW + 24, kW = kWidth - kX - 24;    // client area at 100%
constexpr UINT kSampled = WM_APP + 1, kJobDone = WM_APP + 5;
constexpr COLORREF kInk = RGB(28, 32, 38), kSoft = RGB(92, 100, 110), kPage = RGB(246, 247, 249), kCard = RGB(255, 255, 255),
                   kLine = RGB(214, 218, 224), kAccent = RGB(0, 95, 184), kWarn = RGB(176, 32, 32), kSide = RGB(236, 239, 243),
                   kPicked = RGB(214, 229, 245), kTrack = RGB(228, 232, 237), kHeat = RGB(206, 92, 24);

enum Page { Overview, Speeds, GraphicsPage, WindowsPage, BackupPage, Help, Pages };
enum { IdPage = 100, IdHigh = 200, IdBig, IdLittle, IdGpu, IdNpu, IdMode, IdDefaults, IdCelsius, IdHighNpu, IdFan, IdLink = 300, IdHelp = 400, IdTopics,
       IdProgram = 500, IdBrowse, IdApply, IdGraphicsDefaults, IdRetry, IdRange, IdSwitch = IdRange + (int)Screen::Count,
       IdSave = 600, IdCheck, IdRestore, IdErase, IdErasing, IdStop, IdWindows, IdNoBackup, IdSaveFirst, IdAdmin };

struct Link { const wchar_t *text, *target; };
constexpr Link kLinks[] = {
    { L"Display", L"ms-settings:display" },       { L"Sound", L"ms-settings:sound" },
    { L"Power and screen off", L"ms-settings:powersleep" }, { L"Bluetooth and devices", L"ms-settings:bluetooth" },
    { L"Network", L"ms-settings:network" },       { L"Storage", L"ms-settings:storagesense" },
    { L"Installed apps", L"ms-settings:appsfeatures" }, { L"Windows Update", L"ms-settings:windowsupdate" },
    { L"Task Manager", L"taskmgr.exe" },          { L"Device Manager", L"devmgmt.msc" },
};
const wchar_t *const kPageNames[Pages] = { L"Overview", L"Speeds", L"Graphics", L"Windows", L"eMMC backup", L"Help" };

struct Topic { const wchar_t *name, *text; };
constexpr Topic kTopics[] = {
    { L"About this app",
      L"RK3588 Control shows what your computer is doing and lets you choose how fast and how hot it runs.\r\n\r\n"
      L"Overview: speeds, load, memory and temperatures right now.\r\n"
      L"Speeds: the profile, and the speeds of the processor, GPU and NPU.\r\n"
      L"Graphics: switches for a program that looks wrong or runs badly.\r\n"
      L"Windows: shortcuts to Windows' own settings, and the black level of a TV.\r\n\r\n"
      L"If you don't want to choose anything, leave it all as it is. The defaults suit everyday use.\r\n\r\n"
      L"Changes on the Speeds page work at once. Changes on the Graphics page wait for Apply. "
      L"Everything is kept after you close the window and after a restart, and no part of this app stays running.\r\n\r\n"
      L"Help opens at the page you came from. F1 does the same." },
    { L"Overview",
      L"Processor: the speed of the fastest core, how busy all cores are together, and the speed of each kind. "
      L"The RK3588 has four big cores for heavy work and four little ones that need less power.\r\n\r\n"
      L"GPU: draws everything on the screen.\r\n\r\n"
      L"NPU: speeds up some AI programs. Most programs never use it.\r\n\r\n"
      L"mV is the voltage the part gets. More speed needs more voltage, and that makes more heat.\r\n\r\n"
      L"Memory: how much is in use. When it is nearly full, Windows moves data to the drive and gets slower; close programs you don't need.\r\n\r\n"
      L"Temperature: one bar for each part of the chip. Orange is from 167 \x00B0""F (75 \x00B0""C), which is normal under heavy work. "
      L"Red is from 185 \x00B0""F (85 \x00B0""C), where the parts are slowed down. Tick \"Show degrees Celsius\" to change the unit.\r\n\r\n"
      L"A dash means that this computer does not report the value." },
    { L"Profiles",
      L"Balanced is the default and right for most people.\r\n\r\n"
      L"Powersave: coolest. The processor runs at 1416 MHz at most, the last step before it needs clearly more voltage, and the GPU at 400 MHz.\r\n\r\n"
      L"Balanced: Windows moves the processor's speed with the work, up to the top. The GPU runs at 900 MHz.\r\n\r\n"
      L"Performance: all cores stay at their top speed, even with nothing to do. The GPU runs at 900 MHz, or at 1000 with higher speeds allowed for it. This makes the most heat.\r\n\r\n"
      L"The profile is Windows' own power mode. Changing it in Windows' Settings does the same.\r\n\r\n"
      L"A speed you choose yourself still counts: for the processor as its top, for the GPU as its speed, but never more than 400 MHz in Powersave. The NPU does not change with the profile." },
    { L"Processor speeds",
      L"Automatic (full speed): no limit. Windows still slows the cores down when there is little to do.\r\n\r\n"
      L"Any other choice is the most those cores may run at. A lower limit keeps the computer cooler and quieter, but heavy work takes longer.\r\n\r\n"
      L"The speeds in the list are names of steps, and the real ones differ a little by chip. On the board this was measured on, "
      L"the big cores run at about 2250 MHz at their top step, 2400, and the little ones at about 1860 at theirs, 1800.\r\n\r\n"
      L"\"Now\" shows the real speed, counted by the chip. Task Manager and other programs show the name of the step instead. "
      L"Without the clock driver, this app can only show that too." },
    { L"GPU speeds",
      L"Automatic: the profile's speed.\r\n\r\n"
      L"A speed you choose is held all the time; it does not go up and down with the work. Lower is cooler, higher helps games that keep the GPU busy. "
      L"On the Overview page you can see how busy it is: well below 100 %, a faster GPU will not help.\r\n\r\n"
      L"Allow higher speeds for the GPU: adds 1000 MHz, which needs a higher voltage and makes more heat. "
      L"The Performance profile then uses it; in Balanced, choose it in the list. It needs recent firmware; without it, the switch is gray.\r\n\r\n"
      L"\"Now\" may be a little below the speed you chose. Above 750 MHz the clock is tuned to stay just under it." },
    { L"NPU speeds",
      L"Automatic is the default: 750 MHz while a program uses it, and 300 MHz about three seconds after the last work.\r\n\r\n"
      L"A speed you choose is held all the time.\r\n\r\n"
      L"Allow higher speeds for the NPU: adds 900 and 1000 MHz. It runs at them only when you choose one. "
      L"They make more heat and often gain nothing: an AI chat measured on one board was as fast at 750 as at 1000 MHz.\r\n\r\n"
      L"Automatic and the speeds above 750 MHz need recent firmware. Without it, they are not in the list and the default is 300 MHz." },
    { L"Graphics",
      L"Everything here is on by default, and that is right for almost every program. Turn a switch off only for a program that has a problem, and only one at a time, so you know which one helped.\r\n\r\n"
      L"1. Choose the program at the top. If it is not in the list, start it once, or use Browse to find its .exe file.\r\n"
      L"2. Turn off one switch and press Apply. Windows may ask for permission.\r\n"
      L"3. Close the program and start it again.\r\n"
      L"4. If nothing changed, set the switch back and try the next.\r\n\r\n"
      L"\"All programs\" changes every program that has no choice of its own. Choosing for one program is safer.\r\n\r\n"
      L"\"Same as all programs\" removes a program's own choice. \"Reset to default\" does that for every switch of the program shown." },
    { L"Graphics switches",
      L"Fast frames (Vulkan and OpenGL)\r\nShows finished frames without copying them through the processor. "
      L"Turn it off if a window stays black, is cut off or shows old pictures. The program then runs slower.\r\n\r\n"
      L"Direct3D 11.0\r\nOffers programs Direct3D 11.0. Off, they get 10.1. Turn it off if a program crashes at the start or draws wrongly. "
      L"A program that needs 11.0 will not start without it.\r\n\r\n"
      L"Geometry shaders\r\nThis GPU has no hardware for them, so they are slow. Turn them off if a program is very slow and can do without. "
      L"Direct3D games that run through DXVK need them. The driver already turns them off for the emulator Azahar.\r\n\r\n"
      L"16-bit shader math (Vulkan)\r\nCalculates with less precision where the game allows it, which is a little faster. Turn it off if you see bands in smooth colors or blocky shadows.\r\n\r\n"
      L"New shader compiler (Vulkan)\r\nTurns a game's effects into code for the GPU. Turn it off to use the older one if objects are missing or have wrong colors.\r\n\r\n"
      L"Limit to the screen's rate\r\nWithout V-Sync a game draws frames that the screen never shows. This holds it at the screen's rate, which saves power and heat. Turn it off to measure a game's speed or to use fast forward in an emulator.\r\n\r\n"
      L"Direct3D 12 for all programs\r\nPrograms, Windows and Store apps can use the graphics driver's own Direct3D 12. "
      L"Turn it off if a program crashes since it is on. It changes after you restart the computer. "
      L"The games of the next switch keep their own Direct3D 12. An update of the graphics driver turns this on again. "
      L"\"Not installed\" means that the graphics driver has no Direct3D 12.\r\n\r\n"
      L"Direct3D 12 games\r\nSuch games draw through vkd3d-proton and Vulkan, not through the graphics driver's own Direct3D 12. "
      L"Its files are put beside each game that is found (Steam, Epic, GOG, Ubisoft, and a folder named Games on any drive), at sign-in and within about a minute after you install one. "
      L"Not every game works, and heavy ones are slow.\r\n"
      L"Some games can use Direct3D 11 or 12, and may now choose 12. Turn this off for such a game to make it use 11 again. "
      L"While it is on, the game's Direct3D 11 is drawn through DXVK too.\r\n"
      L"Turning it on for one game also works for one that was not found: use Browse. Most Unity and Unreal Engine 4 games are left out, because they start in Direct3D 11. "
      L"Never changed: games with anti-cheat, and games that bring files of the same names. Off takes the files away again. Close the game before you change it.\r\n\r\n"
      L"DXVK for Direct3D 8 and 9\r\nThe graphics driver has no Direct3D 9, so older 32-bit games draw through DXVK, which takes the place of two Windows files. "
      L"Off puts Windows' own files back, for every program; most of those games then don't start. "
      L"If a Windows update brings its files back, DXVK returns at the next start as long as this is on. Close the games before you change it.\r\n\r\n"
      L"Try WDDM 2.4 again\r\nThe page shows which version of Windows' graphics driver model is in use. 2.4 is the usual one. "
      L"If the computer starts several times in a row without showing a picture on a connected screen, the driver uses 2.0 instead and this button appears. "
      L"Press it, then restart." },
    { L"Windows",
      L"Black level\r\nSome TVs show the dark parts of the picture all black. Choose Limited for the socket that TV is on; the picture changes within two seconds. "
      L"If blacks then look gray, the TV did not need it: choose Automatic again. Full tells the screen that it gets the full range, for a TV that shows gray blacks with Automatic. Monitors work with Automatic.\r\n\r\n"
      L"The buttons open Windows' own settings and tools. Nothing is changed by opening them.\r\n\r\n"
      L"Display: resolution, size of text, and a second screen.\r\n"
      L"Sound: which output plays, and how loud.\r\n"
      L"Power and screen off: when the screen turns off.\r\n"
      L"Bluetooth and devices, Network, Storage: what you connect, and free space.\r\n"
      L"Installed apps: remove programs.\r\n"
      L"Windows Update: updates from Microsoft.\r\n"
      L"Task Manager: what is running, and how to end a program that hangs.\r\n"
      L"Device Manager: the drivers." },
    { L"eMMC backup",
      L"The eMMC is the storage on the board, usually with Android on it. This page is there when Windows runs from another drive and sees an eMMC.\r\n\r\n"
      L"Back up: saves the whole eMMC in one file, with a small text file beside it. It needs room on another drive, up to the size of the eMMC; the page says about how much. "
      L"The drive must have NTFS or exFAT. The eMMC is only read. The file is a normal .img.gz, so 7-Zip, balenaEtcher and Linux can open it.\r\n\r\n"
      L"A backup holds everything, also your accounts, files and passwords. Don't give it to anyone.\r\n\r\n"
      L"Check: unpacks a backup and compares its checksum. Do this once after you copied it to another drive.\r\n\r\n"
      L"Restore: checks the file first, then asks, and warns when something on the eMMC is newer than your last backup. An old backup can always go back. Then it erases the eMMC, writes the backup and compares every byte. It takes backups of this kind of computer and this size of eMMC only. "
      L"If it stops halfway, the eMMC does not start until you restore again. That does no lasting harm.\r\n\r\n"
      L"Install Windows: writes a Windows image of this project (.img or .img.gz) to the eMMC. Windows has to run from the card. Before it erases the eMMC it wants a checked backup of what is on it now, or your word that you need none, and reads that backup once more. On a larger eMMC the rest behind the image stays unused, and only the start of each old partition there is wiped. "
      L"Then shut down, take the card out and switch on. On an Indiedroid Nova the eMMC starts without the card; with this project's card in, the board asks which Windows to start. "
      L"Remove Windows puts the backup from before back.\r\n\r\n"
      L"Without this program: an eMMC module that comes out, as on the Indiedroid Nova, can be restored on a PC. Put it in a USB reader and write the .img.gz to it with balenaEtcher, "
      L"or unpack it with gzip and write it with dd. This is also the way back if the computer does not start any more.\r\n\r\n"
      L"Not saved: the eMMC's small hidden areas (boot0, boot1, RPMB), which Windows cannot see. Restoring does not touch them." },
    { L"Heat and crashes",
      L"The computer protects itself; you don't need to watch the temperature.\r\n\r\n"
      L"From 185 \x00B0""F (85 \x00B0""C) a chosen GPU or NPU speed is lowered step by step, and at 203 \x00B0""F (95 \x00B0""C) at once to the lowest. "
      L"It comes back when the chip has cooled below 172 \x00B0""F (78 \x00B0""C). Recent firmware slows a hot processor down in the same way, in every profile. "
      L"While that happens, the Speeds page says \"hot\".\r\n\r\n"
      L"Fan: only on computers whose fan Windows can set. Automatic starts it at 140 \x00B0""F (60 \x00B0""C) and speeds it up in steps; cooler starts at 122 \x00B0""F (50 \x00B0""C), "
      L"quieter at 158 \x00B0""F (70 \x00B0""C). The computer cannot tell whether a fan is plugged in. Choose Off only without one, or with a large heatsink.\r\n\r\n"
      L"If it happens often, give the computer more air, or choose Powersave or lower speeds.\r\n\r\n"
      L"If the computer freezes or restarts within a minute of a new speed above 750 MHz, the next start uses the default speeds for the GPU and the NPU again." },
    { L"Problems",
      L"Speeds: \"Not available\"\r\nThe firmware or the RK3588 clock driver is missing or too old. The processor's speeds work without them.\r\n\r\n"
      L"\"The clock driver did not answer\"\r\nRestart the computer. If that does not help, install the driver again.\r\n\r\n"
      L"\"Windows did not accept the change\"\r\nThe old setting is still in use, and the page shows it. Sign in at the computer itself, not from another one, and try again.\r\n\r\n"
      L"The computer is slow\r\nLook at the Overview page. If the processor is busy, Task Manager shows with what. If memory is nearly full, close programs. If a bar is red, it is slowed down by heat.\r\n\r\n"
      L"I want everything back as it was\r\nPress \"Reset to default\" on the Speeds page. On the Graphics page, press it once for \"All programs\" and once for each program you changed." },
};
constexpr int kTopicOf[] = { 1, 2, 6, 8, 9, 0 };    // by page
static_assert(ARRAYSIZE(kTopicOf) == Pages, "a topic for every page");

HINSTANCE g_instance;
HWND g_window, g_nav[Pages], g_high[RKCLOCK_UNITS], g_combo[5], g_fan, g_defaults, g_celsius, g_link[ARRAYSIZE(kLinks)], g_help, g_topics;    // combos: IdBig..IdMode
HWND g_program, g_browse, g_apply, g_graphicsDefaults, g_retry, g_range[(int)Screen::Count], g_switch[kGraphicsCount];
Graphics *g_graphics;
GraphicsChange g_changes[64];    // chosen, not applied
int g_changeCount;
bool g_graphicsBad;
wchar_t g_browsed[MAX_PATH];    // the program last chosen with Browse
wchar_t g_graphicsNotice[300], g_rangeNotice[200];
Hardware *g_hardware;
Live g_live, g_sampled;
SRWLOCK g_lock = SRWLOCK_INIT;
HANDLE g_stop;
bool g_simulated, g_haveLive, g_useCelsius;
Limits g_limits;
bool g_haveLimits;
Page g_page;
wchar_t g_notice[200];
double g_scale = 1.0;
HANDLE g_single;    // one window at a time
HWND g_save, g_check, g_restore, g_erase, g_erasing, g_cancelJob, g_admin, g_install, g_noBackup, g_saveFirst;
EMMC_DISK g_emmc;
EMMC_JOB g_job;
#ifdef PREVIEW
int g_answer, g_asked;    // the test's, in place of a message box
#endif
bool g_elevated, g_waiting, g_toRestore, g_asking, g_jobBad, g_installing, g_thenCheck, g_closing;    // asking: the backup is good, waiting for the tick
wchar_t g_jobText[1024], g_saved[MAX_PATH];    // saved: the backup from before Windows was put on the eMMC
int g_next;                                    // waits for the estimate to stop
wchar_t g_nextFile[MAX_PATH];
HFONT g_font, g_small, g_bold, g_big;
HBRUSH g_pageBrush, g_cardBrush;

int S(double v) { return (int)(v * g_scale + 0.5); }
RECT Box(int x, int y, int w, int h) { return { S(x), S(y), S(x + w), S(y + h) }; }

void Text(HDC dc, HFONT font, COLORREF color, const wchar_t *text, RECT r, UINT format)
{
    SelectObject(dc, font);
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, text, -1, &r, format | DT_NOPREFIX);
}

void Fill(HDC dc, RECT r, COLORREF color)
{
    SetDCBrushColor(dc, color);
    FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}

void Shape(HDC dc, RECT r, COLORREF fill, COLORREF line, int radius)
{
    HPEN pen = CreatePen(PS_SOLID, max(1, S(1)), line);
    HGDIOBJ oldPen = SelectObject(dc, pen), oldBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc, fill);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, S(radius), S(radius));
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
}

void Bar(HDC dc, int x, int y, int w, double part, COLORREF color)
{
    Shape(dc, Box(x, y, w, 8), kTrack, kTrack, 8);
    part = min(max(part, 0.0), 1.0);
    if (part * w >= 4) Shape(dc, Box(x, y, max(8, (int)(w * part)), 8), color, color, 8);
}

int Row(int combo) { return (combo + 1) % 5; }    // the profile first
bool Clocks() { return g_haveLive && g_live.clock == ClockState::Ready; }
bool Offered(int unit) { return Clocks() && g_live.status.Unit[unit].Offered; }
unsigned High() { return Clocks() ? g_live.status.High : 0; }    // RKCLOCK_HIGH_GPU, RKCLOCK_HIGH_NPU
// What the driver aims at, 0: the graphics driver's own 750 MHz.
unsigned Goal(int unit)
{
    const RKCLOCK_UNIT &u = g_live.status.Unit[unit];
    const PowerMode mode = g_hardware->GetMode();
    return unit == RKCLOCK_NPU ? u.Want ? u.Want : CP_NPU_BUSY : CpGpuGoal(mode == PowerMode::Unknown ? CP_BALANCED : (unsigned)mode, u.Want, g_live.status.High, u.Offered);
}

DWORD NpuDefault() { return g_live.npuAutomatic ? 0 : RKCLOCK_NPU_DEFAULT; }    // automatic where the firmware can

const wchar_t *ClockProblem()
{
    if (!g_haveLive) return L"Reading\x2026";
    switch (g_live.clock) {
    case ClockState::NoDevice: return L"GPU and NPU speeds need newer firmware and the RK3588 clock driver. The processor's speeds work without them.";
    case ClockState::NoAccess: return L"Windows did not let this program use the clock driver. Sign in at the computer itself and try again.";
    case ClockState::Failed: return L"The clock driver did not answer. Restart the computer; if that does not help, install the driver again.";
    default: return nullptr;
    }
}

void Degrees(wchar_t (&out)[32], int milliC)
{
    if (milliC == RKCLOCK_NO_TEMP) wcscpy_s(out, L"\x2013");
    else if (g_useCelsius) swprintf_s(out, L"%.0f \x00B0""C", milliC / 1000.0);
    else swprintf_s(out, L"%.0f \x00B0""F", milliC * 0.0018 + 32);
}

// ---- painting ----

void DrawOverview(HDC dc)
{
    const int gap = 16, w = (kW - gap) / 2, h = 122;
    const auto card = [&](int i, const wchar_t *name, const wchar_t *value, const wchar_t *detail, double part) {
        const int x = kX + (i & 1) * (w + gap), y = 72 + (i / 2) * (h + gap);
        Shape(dc, Box(x, y, w, h), kCard, kLine, 10);
        Text(dc, g_bold, kInk, name, Box(x + 16, y + 12, w - 32, 22), DT_SINGLELINE | DT_VCENTER);
        Text(dc, g_big, kInk, value, Box(x + 16, y + 36, w - 32, 34), DT_SINGLELINE | DT_VCENTER);
        Text(dc, g_small, kSoft, detail, Box(x + 16, y + 72, w - 32, 18), DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        if (part >= 0) Bar(dc, x + 16, y + 98, w - 32, part, kAccent);
    };
    wchar_t value[64], detail[96];
    const Live &l = g_live;
    if (l.bigMhz || l.littleMhz) swprintf_s(value, L"%lu MHz", max(l.bigMhz, l.littleMhz));
    else wcscpy_s(value, L"\x2013");
    if (l.cpuLoad < 0) wcscpy_s(detail, L"");
    else if (l.bigMhz && l.littleMhz) swprintf_s(detail, L"%.0f %% busy; big %lu, little %lu MHz", l.cpuLoad, l.bigMhz, l.littleMhz);
    else swprintf_s(detail, L"%.0f %% busy", l.cpuLoad);
    card(0, L"Processor", value, detail, l.cpuLoad / 100);
    for (int unit = 0; unit < RKCLOCK_UNITS; unit++) {
        const RKCLOCK_UNIT &u = l.status.Unit[unit];
        const double load = unit == RKCLOCK_GPU ? l.gpuLoad : -1;
        if (Offered(unit) && u.Now) swprintf_s(value, L"%u MHz", u.Now);
        else wcscpy_s(value, Offered(unit) ? L"Off" : L"\x2013");
        wchar_t busy[32] = L"";
        if (load >= 0) swprintf_s(busy, L"%.0f %% busy%ls", load, Offered(unit) ? L", " : L"");
        if (!Offered(unit)) swprintf_s(detail, L"%ls%ls", busy, *busy ? L"" : L"No speed control on this computer");
        else if (Goal(unit) && u.Cap < Goal(unit)) swprintf_s(detail, L"%lsslowed to %u MHz by heat", busy, u.Cap);
        else swprintf_s(detail, L"%ls%.0f mV", busy, u.Microvolts / 1000.0);
        card(1 + unit, unit == RKCLOCK_GPU ? L"GPU" : L"NPU", value, detail, load / 100);
    }
    swprintf_s(value, L"%.1f GB", l.memoryUsed);
    swprintf_s(detail, L"of %.1f GB in use", l.memoryTotal);
    card(3, L"Memory", value, detail, l.memoryTotal > 0 ? l.memoryUsed / l.memoryTotal : -1);

    const int y = 72 + 2 * (h + gap);
    Shape(dc, Box(kX, y, kW, 206), kCard, kLine, 10);
    Text(dc, g_bold, kInk, L"Temperature", Box(kX + 16, y + 12, 200, 22), DT_SINGLELINE | DT_VCENTER);
    const int *t = l.status.MilliC;
    const struct { const wchar_t *name; int milliC; } rows[] = {
        { L"Big cores", max(t[1], t[2]) }, { L"Little cores", t[3] }, { L"GPU", t[5] }, { L"NPU", t[6] }, { L"Chip", max(t[0], t[4]) },
    };
    for (int i = 0; i < 5; i++) {
        const int ry = y + 44 + i * 30, milliC = Clocks() ? rows[i].milliC : RKCLOCK_NO_TEMP;
        wchar_t text[32];
        Degrees(text, milliC);
        Text(dc, g_font, kInk, rows[i].name, Box(kX + 16, ry, 120, 24), DT_SINGLELINE | DT_VCENTER);
        Bar(dc, kX + 136, ry + 8, kW - 136 - 96, milliC == RKCLOCK_NO_TEMP ? 0 : (milliC - 20000) / 80000.0, milliC >= CP_WARM_MC ? kWarn : milliC >= 75000 ? kHeat : kAccent);
        Text(dc, g_font, kInk, text, Box(kX + kW - 88, ry, 72, 24), DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
    }
}

constexpr int kRowY = 178, kRowH = 52, kFanY = kRowY + 5 * kRowH, kHighY = 76, kHighH = 44;

void DrawSpeeds(HDC dc)
{
    Shape(dc, Box(kX, 70, kW, 96), kCard, kLine, 10);
    const wchar_t *const adds[] = { L"Adds 1000 MHz to the GPU speeds below, at a higher voltage. Makes more heat.", L"Adds 900 and 1000 MHz to the NPU speeds below. Makes more heat." };
    for (int i = 0; i < RKCLOCK_UNITS; i++) {
        const bool can = Offered(i) && g_live.status.Unit[i].Offered > CpLimit(i == RKCLOCK_GPU, 0);
        Text(dc, g_small, kSoft, can ? adds[i] : L"Not available with this computer's firmware.", Box(kX + 38, kHighY + 22 + i * kHighH, kW - 54, 18), DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    Shape(dc, Box(kX, kRowY - 6, kW, (g_live.hasFan ? 6 : 5) * kRowH + 12), kCard, kLine, 10);
    const wchar_t *const names[] = { L"Processor, big cores", L"Processor, little cores", L"GPU", L"NPU", L"Profile" };
    for (int i = 0; i < 5; i++) {
        const int y = kRowY + Row(i) * kRowH;
        if (Row(i)) Fill(dc, Box(kX + 16, y, kW - 32, 1), kLine);
        Text(dc, g_font, kInk, names[i], Box(kX + 16, y, 190, kRowH), DT_SINGLELINE | DT_VCENTER);
        wchar_t now[64] = L"";
        if (i < 2) {
            const DWORD cap = Clocks() ? i ? g_live.heat.Little : g_live.heat.Big : 0;
            const bool hot = cap && cap < (i ? kLittleTop : kBigTop);
            if (const DWORD mhz = i ? g_live.littleMhz : g_live.bigMhz) swprintf_s(now, L"Now %lu MHz%ls", mhz, hot ? L", hot" : L"");
        } else if (i < 4 && Offered(i - 2)) {
            const RKCLOCK_UNIT &u = g_live.status.Unit[i - 2];
            if (!u.Now) wcscpy_s(now, L"Off");
            else swprintf_s(now, L"Now %u MHz%ls", u.Now, Goal(i - 2) && u.Cap < Goal(i - 2) ? L", hot" : L"");
        } else if (i < 4)
            wcscpy_s(now, L"Not available");
        Text(dc, g_small, wcsstr(now, L"hot") ? kWarn : kSoft, now, Box(kX + 432, y, kW - 448, kRowH), DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
    }
    if (g_live.hasFan) {
        Fill(dc, Box(kX + 16, kFanY, kW - 32, 1), kLine);
        Text(dc, g_font, kInk, L"Fan", Box(kX + 16, kFanY, 190, kRowH), DT_SINGLELINE | DT_VCENTER);
        wchar_t now[32] = L"Stopped";
        if (g_live.fan.Percent) swprintf_s(now, L"Now %u%%", g_live.fan.Percent);
        Text(dc, g_small, kSoft, now, Box(kX + 432, kFanY, kW - 448, kRowH), DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
    }
}

constexpr int kProgramY = 70, kSwitchY = 142, kSwitchH = 41;

constexpr int kRangeY = 388, kRangeH = 50;

void DrawWindows(HDC dc)
{
    static const wchar_t *const names[] = { L"Black level on HDMI", L"Black level on USB-C" };
    Text(dc, g_font, kSoft, L"Shortcuts to the settings you need most.", Box(kX, 68, kW, 24), DT_SINGLELINE | DT_VCENTER);
    Shape(dc, Box(kX, kRangeY, kW, (int)Screen::Count * kRangeH), kCard, kLine, 10);
    for (int i = 0; i < (int)Screen::Count; i++) {
        if (i) Fill(dc, Box(kX + 16, kRangeY + i * kRangeH, kW - 32, 1), kLine);
        Text(dc, g_font, kInk, names[i], Box(kX + 16, kRangeY + i * kRangeH, 300, kRangeH), DT_SINGLELINE | DT_VCENTER);
    }
    Text(dc, g_small, *g_rangeNotice ? kWarn : kSoft, *g_rangeNotice ? g_rangeNotice : L"Choose Limited if a TV shows the dark parts of the picture all black.",
         Box(kX, kRangeY + (int)Screen::Count * kRangeH + 10, kW, 36), DT_WORDBREAK);
}

void DrawGraphics(HDC dc)
{
    Shape(dc, Box(kX, kProgramY, kW, 56), kCard, kLine, 10);
    Text(dc, g_font, kInk, L"Program", Box(kX + 16, kProgramY, 100, 56), DT_SINGLELINE | DT_VCENTER);
    Shape(dc, Box(kX, kSwitchY - 6, kW, kGraphicsCount * kSwitchH + 12), kCard, kLine, 10);
    for (int i = 0; i < kGraphicsCount; i++) {
        const int y = kSwitchY + i * kSwitchH;
        if (i) Fill(dc, Box(kX + 16, y, kW - 32, 1), kLine);
        Text(dc, g_font, kInk, kGraphics[i].label, Box(kX + 16, y + 2, 360, 21), DT_SINGLELINE | DT_VCENTER);
        Text(dc, g_small, kSoft, kGraphics[i].detail, Box(kX + 16, y + 22, 360, 18), DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    }
    unsigned wddm;
    const Wddm state = g_graphics->Version(&wddm);
    wchar_t version[96] = L"";
    if (wddm) swprintf_s(version, L"Graphics driver: WDDM %u.%u%ls", wddm >> 12, wddm >> 8 & 15, state == Wddm::Restart ? L", 2.4 after a restart" : L"");
    if (state != Wddm::Lower) Text(dc, g_small, kSoft, version, Box(kX + 332, kHeight - 50, kW - 332, 32), DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
    bool asks = false;
    for (int i = 0; i < g_changeCount; i++) asks |= !kGraphics[g_changes[i].option].user;
    const wchar_t *text = !g_graphics->Driver() ? L"These switches are for the Mali graphics driver, which is not installed on this computer." :
                          *g_graphicsNotice ? g_graphicsNotice : g_changeCount ? asks ? L"Not saved yet. Press Apply; Windows then asks for permission." : L"Not saved yet. Press Apply." :
                          state == Wddm::Lower ? L"The graphics driver runs at WDDM 2.0, because 2.4 did not start properly. Everything still works." :
                          L"Leave these on unless a program has a problem. Help explains each one.";
    Text(dc, g_small, g_graphicsBad ? kWarn : kSoft, text, Box(kX, kSwitchY + kGraphicsCount * kSwitchH + 16, kW, 36), DT_WORDBREAK);
}

constexpr int kBackupY = 146, kBackupH = 52, kJobY = kBackupY + 4 * kBackupH + 16;

bool Busy() { return g_waiting; }    // with a job the user started
bool Unsaved() { return g_asking && g_job.savedAsked && g_job.saved != EMMC_SAVED_CURRENT; }    // and wants a second tick
bool InUse() { return !Busy() && !g_asking && g_job.kind == EMMC_BACKUP && g_job.result == EMMC_IN_USE && *g_jobText; }

void DrawBackup(HDC dc)
{
    wchar_t size[32], text[1024], need[32], windows[MAX_PATH + 80];
    EmmcSizeText(g_emmc.size, size, ARRAYSIZE(size));
    Shape(dc, Box(kX, 70, kW, 64), kCard, kLine, 10);
    swprintf_s(text, L"eMMC, %ls (%ls)", size, g_emmc.name);
    Text(dc, g_bold, kInk, text, Box(kX + 16, 79, kW - 32, 22), DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    Text(dc, g_small, kSoft, L"A backup holds everything on it, also accounts, files and passwords. Keep it to yourself.", Box(kX + 16, 103, kW - 32, 20), DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    Shape(dc, Box(kX, kBackupY - 4, kW, 4 * kBackupH + 8), kCard, kLine, 10);
    EmmcSizeText(g_job.estimate, need, ARRAYSIZE(need));
    if (g_job.estimate) swprintf_s(text, L"Saves the whole eMMC in one file. It will need about %ls.", need);
    else swprintf_s(text, L"Saves the whole eMMC in one file. It can need up to %ls.", size);
    const wchar_t *const name = wcsrchr(g_saved, L'\\');
    if (g_emmc.ours) swprintf_s(windows, name ? L"Puts the backup from before back: %ls" : L"Puts a backup back on the eMMC.", name ? name + 1 : L"");
    else wcscpy_s(windows, L"Writes a Windows image to the eMMC. Make a backup and check it first.");
    const wchar_t *const rows[][2] = { { L"Back up", text }, { L"Check a backup", L"Unpacks the file and compares its checksum. Changes nothing." },
                                       { L"Restore", L"Erases the whole eMMC and puts a backup on it." },
                                       { g_emmc.ours ? L"Remove Windows from the eMMC" : L"Install Windows on the eMMC", windows } };
    for (int i = 0; i < 4; i++) {
        const int y = kBackupY + i * kBackupH;
        if (i) Fill(dc, Box(kX + 16, y, kW - 32, 1), kLine);
        Text(dc, g_font, kInk, rows[i][0], Box(kX + 16, y + 5, 440, 22), DT_SINGLELINE | DT_VCENTER);
        Text(dc, g_small, kSoft, rows[i][1], Box(kX + 16, y + 26, 460, 20), DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    }
    Shape(dc, Box(kX, kJobY, kW, 224), kCard, kLine, 10);
    const RECT where = Box(kX + 16, kJobY + 10, kW - 32, 62);
    if (Busy()) {
        EmmcProgressText(&g_job, text, ARRAYSIZE(text));
        Text(dc, g_font, kInk, text, where, DT_WORDBREAK);
        Bar(dc, kX + 16, kJobY + 66, kW - 32, EmmcPercent(&g_job) / 100.0, kAccent);
        Text(dc, g_small, kSoft, g_job.kind >= EMMC_RESTORE && g_job.kind != EMMC_LOOK ? L"Keep the computer switched on. If this stops halfway, the eMMC does not start until you do it again." :
                                                              L"You can go on using the computer. It does not sleep meanwhile.", Box(kX + 16, kJobY + 86, kW - 32, 36), DT_WORDBREAK);
    } else if (g_emmc.windows)
        Text(dc, g_font, kInk, L"Windows runs from the eMMC, so it cannot be saved or restored from here. Start Windows from a memory card or a USB drive to do that.", where, DT_WORDBREAK);
    else if (g_asking) {
        wchar_t info[300];
        EmmcInfoText(&g_job.info, info, ARRAYSIZE(info));
        if (g_installing) swprintf_s(text, L"%ls.%ls %ls", info, g_job.info.unlisted ? L" There is no .sha256 file to check it with." : L" The image is complete and undamaged.",
                                     EmmcStartsText(g_job.info.board));
        else swprintf_s(text, L"%ls is complete and undamaged: %ls. Restoring erases everything that is on the eMMC now%ls.", wcsrchr(g_job.file, L'\\') ? wcsrchr(g_job.file, L'\\') + 1 : g_job.file, info, g_emmc.ours ? L", also its Windows with all programs and files" : L"");
        if (g_emmc.letters[0]) wcscat_s(text, L" Its drives go too: "), wcscat_s(text, g_emmc.letters), wcscat_s(text, L".");
        if (g_installing && g_job.rest >= 1 << 20) {
            wcscat_s(text, L" The last ");
            EmmcSizeText(g_job.rest, text + wcslen(text), 32);
            wcscat_s(text, L" of this eMMC stay unused; old files there are not wiped, only the start of each old partition.");
        }
        Text(dc, g_job.rest >= 1 << 20 ? g_small : g_font, kInk, text, where, DT_WORDBREAK);
        if (g_job.savedAsked) {
            EmmcSavedText(&g_job, text, ARRAYSIZE(text));
            Text(dc, g_small, Unsaved() ? kWarn : kInk, text, Box(kX + 16, kJobY + 72, kW - 32, 48), DT_WORDBREAK);
        }
    } else if (*g_jobText)
        Text(dc, g_font, g_jobBad ? kWarn : kInk, g_jobText, Box(kX + 16, kJobY + 14, kW - 32, 140), DT_WORDBREAK);
    else
        Text(dc, g_font, kSoft, g_elevated ? L"Save to a drive with NTFS or exFAT. FAT32 cannot hold files this large." : L"Windows lets only administrators read a whole drive.", where, DT_WORDBREAK);
}

void Draw(HDC dc, RECT client)
{
    Fill(dc, client, kPage);
    Fill(dc, Box(0, 0, kBarW, kHeight), kSide);
    Text(dc, g_bold, kInk, kTitle, Box(18, 18, kBarW - 24, 26), DT_SINGLELINE | DT_VCENTER);
    if (g_simulated) Text(dc, g_small, kWarn, L"Simulated", Box(18, kHeight - 34, kBarW - 24, 20), DT_SINGLELINE);
    Text(dc, g_big, kInk, kPageNames[g_page], Box(kX, 18, kW, 40), DT_SINGLELINE | DT_VCENTER);
    if (g_page == Overview) DrawOverview(dc);
    if (g_page == Speeds) DrawSpeeds(dc);
    if (g_page == GraphicsPage) DrawGraphics(dc);
    if (g_page == WindowsPage) DrawWindows(dc);
    if (g_page == BackupPage) DrawBackup(dc);
    if (g_page == Speeds) {
        const wchar_t *problem = ClockProblem();
        const wchar_t *text = *g_notice ? g_notice : problem ? problem :
                              g_live.status.FellBack ? L"The computer stopped soon after a faster speed was new. The GPU stays at 750 MHz until the next start or your next change here." : L"";
        Text(dc, g_small, *g_notice || g_live.status.FellBack ? kWarn : kSoft, text, g_live.hasFan ? Box(kX + 186, kHeight - 52, kW - 186, 38) : Box(kX, kRowY + 5 * kRowH + 16, kW, 38), DT_WORDBREAK);
    }
}

// ---- settings ----

DWORD Picked(int combo) { return (DWORD)ComboBox_GetItemData(g_combo[combo], ComboBox_GetCurSel(g_combo[combo])); }

void FillCombo(int combo, const wchar_t *automatic, const unsigned *rates, int count, DWORD top, DWORD now, DWORD normal = 0)
{
    HWND box = g_combo[combo];
    SetWindowRedraw(box, FALSE);
    ComboBox_ResetContent(box);
    int pick = 0;
    bool known = now == 0;
    if (automatic) ComboBox_SetItemData(box, ComboBox_AddString(box, automatic), 0);
    wchar_t text[48];
    const auto add = [&](DWORD mhz) {
        swprintf_s(text, normal && mhz == normal ? L"%lu MHz (default)" : L"%lu MHz", mhz);
        const int i = ComboBox_AddString(box, text);
        ComboBox_SetItemData(box, i, mhz);
        if (mhz == now) pick = i, known = true;
    };
    for (int i = 0; i < count; i++)
        if (rates[i] <= top) add(rates[i]);
    if (!known) add(now);    // set by another program
    ComboBox_SetCurSel(box, pick);
    SetWindowRedraw(box, TRUE);
    InvalidateRect(box, nullptr, TRUE);
}

// The controls as the computer is set; the lists only when they are different.
void ShowSettings()
{
    static const unsigned bigRates[] = { 1200, 1416, 1608, 1800, 2016, 2208, 2400 }, littleRates[] = { 1008, 1200, 1416, 1608, 1800 };
    static struct { bool filled, limits, npuAutomatic, hasFan; unsigned high, fan; DWORD values[4], offered[2]; PowerMode mode; } shown;
    decltype(shown) now = {};
    now.filled = g_haveLive;
    now.high = High();
    now.limits = g_haveLimits;
    now.npuAutomatic = g_live.npuAutomatic;
    now.values[0] = g_limits.big, now.values[1] = g_limits.little;
    for (int i = 0; i < RKCLOCK_UNITS; i++) now.offered[i] = Offered(i) ? g_live.status.Unit[i].Offered : 0, now.values[2 + i] = g_live.status.Unit[i].Want;
    now.hasFan = g_live.hasFan, now.fan = g_live.fan.Mode;
    now.mode = g_hardware->GetMode();
    if (!memcmp(&now, &shown, sizeof now)) return;
    for (HWND combo : g_combo)
        if (ComboBox_GetDroppedState(combo)) return;    // not under the user's hand
    if (ComboBox_GetDroppedState(g_fan)) return;
    shown = now;
    for (int i = 0; i < RKCLOCK_UNITS; i++) {
        Button_SetCheck(g_high[i], now.high >> i & 1 ? BST_CHECKED : BST_UNCHECKED);
        EnableWindow(g_high[i], now.offered[i] > CpLimit(i == RKCLOCK_GPU, 0));
    }
    FillCombo(0, L"Automatic (full speed)", bigRates, ARRAYSIZE(bigRates), kBigTop, g_limits.big);
    FillCombo(1, L"Automatic (full speed)", littleRates, ARRAYSIZE(littleRates), kLittleTop, g_limits.little);
    const unsigned own = CpGpuGoal(now.mode == PowerMode::Unknown ? CP_BALANCED : (unsigned)now.mode, 0, now.high, now.offered[0]);
    wchar_t automatic[48];
    swprintf_s(automatic, L"Automatic (%u MHz)", own ? own : 750);
    for (int i = 0; i < RKCLOCK_UNITS; i++) {
        FillCombo(2 + i, i == RKCLOCK_GPU ? automatic : now.npuAutomatic ? L"Automatic (300 or 750 MHz)" : nullptr, CpRates, CP_RATES, min(CpLimit(i == RKCLOCK_GPU, now.high), now.offered[i]), now.values[2 + i], i == RKCLOCK_NPU ? NpuDefault() : 0);
        EnableWindow(g_combo[2 + i], now.offered[i] != 0);
    }
    EnableWindow(g_combo[0], now.limits);
    EnableWindow(g_combo[1], now.limits);
    EnableWindow(g_combo[4], now.mode != PowerMode::Unknown);
    ComboBox_SetCurSel(g_combo[4], now.mode == PowerMode::Unknown ? -1 : (int)now.mode);
    for (int i = 0; i < RKCLOCK_FAN_MODES; i++)
        if ((unsigned)ComboBox_GetItemData(g_fan, i) == now.fan) ComboBox_SetCurSel(g_fan, i);
    ShowWindow(g_fan, now.hasFan && g_page == Speeds ? SW_SHOW : SW_HIDE);
}

void Refresh()
{
    g_haveLimits = g_hardware->GetLimits(&g_limits);
    ShowSettings();
    InvalidateRect(g_window, nullptr, FALSE);
}

bool Set(unsigned high, DWORD big, DWORD little, DWORD gpu, DWORD npu)
{
    bool ok = true;
    if (Clocks()) {
        const RKCLOCK_SETTINGS s = { sizeof s, high, { gpu, npu } };
        const RKCLOCK_STATUS &now = g_live.status;
        if (s.High != now.High || gpu != now.Unit[0].Want || npu != now.Unit[1].Want) {
            const ClockState state = g_hardware->SetClocks(s);
            ok = state == ClockState::Ready;
            if (ok) {    // until the next sample
                g_live.status.High = s.High;
                g_live.status.FellBack = 0;
                g_live.status.Unit[0].Want = gpu, g_live.status.Unit[1].Want = npu;
            }
        }
    }
    const Limits limits = { big, little };
    if (ok && (!g_haveLimits || limits.big != g_limits.big || limits.little != g_limits.little)) ok = g_hardware->SetLimits(limits);
    return ok;
}

bool SetFan(DWORD mode)
{
    const bool ok = g_hardware->SetFan(mode);
    if (ok) g_live.fan.Mode = mode;    // until the next sample
    return ok;
}

void Changed(int id)
{
    const RKCLOCK_STATUS &now = g_live.status;
    unsigned high = High();
    bool ok = true;
    DWORD big = g_limits.big, little = g_limits.little, gpu = now.Unit[0].Want, npu = now.Unit[1].Want;
    if (id == IdDefaults) {
        ok = Set(0, 0, 0, 0, NpuDefault());
        if (g_hardware->GetMode() != PowerMode::Unknown) ok &= g_hardware->SetMode(PowerMode::Balanced);
        if (g_live.hasFan) ok &= SetFan(RKCLOCK_FAN_BALANCED);
    } else if (id == IdFan)
        ok = SetFan((DWORD)ComboBox_GetItemData(g_fan, ComboBox_GetCurSel(g_fan)));
    else if (id == IdMode)
    {
        ok = g_hardware->SetMode((PowerMode)ComboBox_GetCurSel(g_combo[4]));
        // The driver sees the new mode by itself within seconds; this is at once.
        if (ok && Clocks()) ok = g_hardware->SetClocks({ sizeof(RKCLOCK_SETTINGS), high, { gpu, npu } }) == ClockState::Ready;
    }
    else {
        if (id == IdHigh) high ^= RKCLOCK_HIGH_GPU;
        if (id == IdHighNpu) high ^= RKCLOCK_HIGH_NPU;
        gpu = min(gpu, (DWORD)CpLimit(1, high));
        npu = min(npu, (DWORD)CpLimit(0, high));
        if (id == IdBig) big = Picked(0);
        if (id == IdLittle) little = Picked(1);
        if (id == IdGpu) gpu = Picked(2);
        if (id == IdNpu) npu = Picked(3);
        ok = Set(high, big, little, gpu, npu);
    }
    wcscpy_s(g_notice, ok ? L"" : L"Windows did not accept the change. The settings shown are the ones in use.");
    Refresh();
}

// ---- graphics switches ----

void Program(wchar_t (&name)[MAX_PATH])    // empty: all programs
{
    const int i = ComboBox_GetCurSel(g_program);
    name[0] = 0;
    if (i > 0 && ComboBox_GetLBTextLen(g_program, i) < MAX_PATH) ComboBox_GetLBText(g_program, i, name);
}

GraphicsChange *Chosen(const wchar_t *program, int option)
{
    for (int i = 0; i < g_changeCount; i++)
        if (g_changes[i].option == option && !_wcsicmp(g_changes[i].program, program)) return &g_changes[i];
    return nullptr;
}

// Unset and On are the same for all programs.
Switch Plain(const wchar_t *program, Switch s) { return !*program && s == Switch::Unset ? Switch::On : s; }

void ShowSwitches()
{
    wchar_t program[MAX_PATH];
    Program(program);
    const bool driver = g_graphics->Driver();
    for (int i = 0; i < kGraphicsCount; i++) {
        const GraphicsChange *chosen = Chosen(program, i);
        const Switch value = Plain(program, chosen ? chosen->value : g_graphics->Get(program, i));
        HWND box = g_switch[i];
        ComboBox_ResetContent(box);
        const bool has = g_graphics->Has(i), fixed = *program && kGraphics[i].everywhere;
        if (!has || fixed) {
            ComboBox_SetItemData(box, ComboBox_AddString(box, has ? L"For all programs only" : L"Not installed"), (int)Switch::Unset);
            ComboBox_SetCurSel(box, 0);
            EnableWindow(box, FALSE);
            continue;
        }
        const auto add = [&](const wchar_t *text, Switch s) {
            const int at = ComboBox_AddString(box, text);
            ComboBox_SetItemData(box, at, (int)s);
            if (s == value) ComboBox_SetCurSel(box, at);
        };
        if (*program) add(L"Same as all programs", Switch::Unset);
        add(*program ? L"On" : L"On (default)", Switch::On);
        add(L"Off", Switch::Off);
        if (value == Switch::Other) add(L"Set by another program", Switch::Other);
        EnableWindow(box, driver);
    }
    EnableWindow(g_apply, driver && g_changeCount);
    EnableWindow(g_graphicsDefaults, driver);
    unsigned wddm;
    ShowWindow(g_retry, g_page == GraphicsPage && g_graphics->Version(&wddm) == Wddm::Lower ? SW_SHOW : SW_HIDE);
    InvalidateRect(g_window, nullptr, FALSE);
}

void Choose(const wchar_t *program, int option, Switch value)
{
    if (value == Switch::Other || !g_graphics->Has(option) || (*program && kGraphics[option].everywhere)) return;
    GraphicsChange *chosen = Chosen(program, option);
    if (value == Plain(program, g_graphics->Get(program, option))) {    // as it is: nothing to apply
        if (chosen) *chosen = g_changes[--g_changeCount];
    } else {
        if (!chosen && g_changeCount == (int)ARRAYSIZE(g_changes)) {
            wcscpy_s(g_graphicsNotice, L"Press Apply first; too many changes are waiting.");
            return;
        }
        if (!chosen) chosen = &g_changes[g_changeCount++];
        wcscpy_s(chosen->program, program);
        chosen->option = option, chosen->value = value;
        const wchar_t *name = wcsrchr(g_browsed, L'\\');
        wcscpy_s(chosen->path, kGraphics[option].user && name && !_wcsicmp(name + 1, program) ? g_browsed : L"");
    }
}

void ListPrograms(const wchar_t *pick)
{
    static wchar_t names[500][MAX_PATH];
    const int count = g_graphics->Programs(names, ARRAYSIZE(names));
    ComboBox_ResetContent(g_program);
    ComboBox_AddString(g_program, L"All programs");
    int at = 0;
    const auto add = [&](const wchar_t *name) {
        const int i = ComboBox_AddString(g_program, name);
        if (!_wcsicmp(name, pick)) at = i;
    };
    for (int i = 0; i < count; i++) add(names[i]);
    for (int i = 0; i < g_changeCount; i++)    // browsed for, not applied yet
        if (*g_changes[i].program && ComboBox_FindStringExact(g_program, 0, g_changes[i].program) == CB_ERR) add(g_changes[i].program);
    if (*pick && !at) add(pick);
    ComboBox_SetCurSel(g_program, at);
    ShowSwitches();
}

void GraphicsCommanded(int id)
{
    wchar_t program[MAX_PATH];
    Program(program);
    g_graphicsNotice[0] = 0, g_graphicsBad = false;
    if (id == IdBrowse) {
        wchar_t path[MAX_PATH * 2] = L"";
        OPENFILENAMEW open = { sizeof open };
        open.hwndOwner = g_window;
        open.lpstrFilter = L"Programs (*.exe)\0*.exe\0";
        open.lpstrFile = path;
        open.nMaxFile = ARRAYSIZE(path);
        open.lpstrTitle = L"Choose a program";
        open.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR | OFN_DONTADDTORECENT;
        if (!GetOpenFileNameW(&open)) return;
        const wchar_t *name = wcsrchr(path, L'\\');
        name = name ? name + 1 : path;
        if (ProgramName(name)) {
            wcscpy_s(g_browsed, wcslen(path) < MAX_PATH ? path : L"");
            ListPrograms(name);
        }
        return;
    }
    if (id == IdRetry) {
        const Applied done = g_graphics->RetryWddm(g_window);
        g_graphicsBad = done != Applied::Yes;
        wcscpy_s(g_graphicsNotice, done == Applied::Yes ? L"Restart the computer to try WDDM 2.4 again. If it does not start properly, the driver goes back to 2.0 by itself." :
                                   done == Applied::Refused ? L"Nothing was changed, because Windows was not given permission." : L"Windows could not change it.");
    }
    if (id == IdGraphicsDefaults)
        for (int i = 0; i < kGraphicsCount; i++) Choose(program, i, *program ? Switch::Unset : Switch::On);
    if (id >= IdSwitch) Choose(program, id - IdSwitch, (Switch)ComboBox_GetItemData(g_switch[id - IdSwitch], ComboBox_GetCurSel(g_switch[id - IdSwitch])));
    if (id == IdApply && g_changeCount) {
        HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
        const Applied done = g_graphics->Apply(g_window, g_changes, g_changeCount);
        SetCursor(old);
        const bool saved = done != Applied::Refused && done != Applied::Failed;
        bool restart = false, others = false;
        for (int i = 0; i < g_changeCount; i++) (kGraphics[g_changes[i].option].restart ? restart : others) = true;
        if (saved) g_changeCount = 0;
        g_graphicsBad = !saved || done == Applied::NoFiles;
        wcscpy_s(g_graphicsNotice, done == Applied::Yes ? L"Saved. A program uses it the next time it starts." :
                                   done == Applied::Later ? L"Saved. Some Direct3D 12 games follow within about a minute; one that is running, after you close it." :
                                   done == Applied::NoFiles ? L"Saved, but the game's folder is unchanged, because Windows was not given permission. Choose it again to try again." :
                                   done == Applied::Refused ? L"Nothing was saved, because Windows was not given permission." :
                                                              L"Windows could not save all of it. Press Apply to try again.");
        if (saved && restart && !others) wcscpy_s(g_graphicsNotice, L"Saved. Restart the computer to change Direct3D 12 for all programs.");
        else if (saved && restart) wcscat_s(g_graphicsNotice, L" Direct3D 12 for all programs changes after a restart.");
        ListPrograms(program);
        return;
    }
    ShowSwitches();
}

void ShowRanges()
{
    for (int i = 0; i < (int)Screen::Count; i++) {
        ComboBox_SetCurSel(g_range[i], g_graphics->Range((Screen)i));
        EnableWindow(g_range[i], g_graphics->Driver());
    }
    InvalidateRect(g_window, nullptr, FALSE);
}

void RangeChosen(int screen)
{
    const unsigned range = (unsigned)ComboBox_GetCurSel(g_range[screen]);
    g_rangeNotice[0] = 0;
    if (range < kRanges && range != g_graphics->Range((Screen)screen)) {
        const Applied done = g_graphics->SetRange(g_window, (Screen)screen, range);
        if (done != Applied::Yes) wcscpy_s(g_rangeNotice, done == Applied::Refused ? L"Nothing was changed, because Windows was not given permission." : L"Windows could not change it.");
    }
    ShowRanges();
}

// ---- eMMC backup ----

void ShowBackup()
{
    const bool page = g_page == BackupPage, free = g_elevated && !Busy() && !g_asking && !g_emmc.windows;
    const auto show = [](HWND w, bool on) { ShowWindow(w, on ? SW_SHOW : SW_HIDE); };
    for (HWND w : { g_save, g_check, g_restore, g_install }) {
        show(w, page);
        EnableWindow(w, free);
    }
    show(g_admin, page && !g_elevated && !g_emmc.windows);
    show(g_erase, page && g_asking);
    show(g_erasing, page && g_asking);
    show(g_cancelJob, page && (Busy() || g_asking));
    show(g_noBackup, page && Unsaved());
    show(g_saveFirst, page && (Unsaved() || InUse()));
    SetWindowTextW(g_saveFirst, InUse() ? L"Save anyway" : L"Back up first\x2026");
    SetWindowTextW(g_install, g_emmc.ours ? L"Remove\x2026" : L"Install\x2026");
    SetWindowTextW(g_erasing, g_installing ? L"Erase and install" : L"Erase and restore");
    EnableWindow(g_erasing, Button_GetCheck(g_erase) == BST_CHECKED && (!Unsaved() || Button_GetCheck(g_noBackup) == BST_CHECKED));
    EnableWindow(g_cancelJob, !g_job.cancel || g_asking);
    InvalidateRect(g_window, nullptr, FALSE);
}

void FindEmmc()
{
    BOOL checked;
    bool look = g_elevated && !g_simulated;
    if (g_simulated) g_emmc = { TRUE, L"", 0, 31264289280, 512, L"BJTD4R" };
    else EmmcFind(&g_emmc);
#ifdef PREVIEW
    if (g_job.testDisk) look = EmmcFindTest(g_job.testDisk, &g_emmc);
#endif
    if (!look || !g_emmc.present || !EmmcRemembered(&g_job, &g_emmc, TRUE, g_saved, nullptr, &checked)) g_saved[0] = 0;
}

void StartJob(EMMC_KIND kind)
{
    g_job.kind = kind;
    g_job.window = g_window, g_job.message = kJobDone;
    g_job.keepOpen = g_toRestore;
    g_job.noBackup = Button_GetCheck(g_noBackup) == BST_CHECKED;    // else a job that writes looks for a current one itself
    if (kind != EMMC_ESTIMATE) g_jobText[0] = 0, g_jobBad = false;
    if (!EmmcStart(&g_job)) {
        wcscpy_s(g_jobText, L"Windows could not start this. Close other programs and try again.");
        g_jobBad = true;
    } else if (kind != EMMC_ESTIMATE) {
        g_waiting = true;
        SetTimer(g_window, 1, 500, nullptr);
        ShutdownBlockReasonCreate(g_window, kind == EMMC_RESTORE || kind == EMMC_INSTALL ? L"The eMMC is being written." : L"An eMMC backup is being made or checked.");
    }
    ShowBackup();
}

void Backup(int id, const wchar_t *file);

void JobDone()
{
    if (g_job.running) return;    // the message of the one before
    if (g_closing) { DestroyWindow(g_window); return; }
    if (!g_waiting && g_next) {
        const int id = g_next;
        g_next = 0;
        Backup(id, g_nextFile);
        return;
    }
    if (g_waiting) {
        g_waiting = false;
        KillTimer(g_window, 1);
        ShutdownBlockReasonDestroy(g_window);
        g_asking = g_toRestore && g_job.result == EMMC_OK;
        if (g_toRestore && !g_asking) g_job.kind = g_installing ? EMMC_INSTALL : EMMC_RESTORE;    // "Nothing was changed."
        const bool check = g_thenCheck && g_job.kind == EMMC_BACKUP && g_job.result == EMMC_OK;
        g_thenCheck = false;
        if (check) { StartJob(EMMC_CHECK); return; }
        EmmcResultText(&g_job, g_jobText, ARRAYSIZE(g_jobText));
        g_jobBad = g_job.result != EMMC_OK && (g_job.result != EMMC_CANCELLED || g_job.incomplete);
        g_toRestore = false;
        Button_SetCheck(g_erase, BST_UNCHECKED);
        Button_SetCheck(g_noBackup, BST_UNCHECKED);
        FindEmmc();
    }
    ShowBackup();
}

bool PickFolder(wchar_t (&path)[MAX_PATH])
{
    IFileOpenDialog *dialog;
    IShellItem *item;
    PWSTR name;
    bool ok = false;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return false;
    dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
    dialog->SetTitle(L"Choose a folder for the backup");
    if (SUCCEEDED(dialog->Show(g_window)) && SUCCEEDED(dialog->GetResult(&item))) {
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name))) {
            ok = wcslen(name) < MAX_PATH;
            if (ok) wcscpy_s(path, name);
            CoTaskMemFree(name);
        }
        item->Release();
    }
    dialog->Release();
    return ok;
}

bool PickFile(wchar_t (&path)[MAX_PATH], bool image)
{
    OPENFILENAMEW open = { sizeof open };
    path[0] = 0;
    open.hwndOwner = g_window;
    open.lpstrFilter = image ? L"Windows images (*.img, *.img.gz)\0*.img;*.img.gz\0" : L"eMMC backups (*.img.gz)\0*.img.gz\0";
    open.lpstrFile = path;
    open.nMaxFile = MAX_PATH;
    open.lpstrTitle = image ? L"Choose a Windows image" : L"Choose a backup";
    open.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR | OFN_DONTADDTORECENT;
    return GetOpenFileNameW(&open) != 0;
}

void AsAdministrator()
{
    wchar_t path[MAX_PATH];
    if (g_simulated || !GetModuleFileNameW(nullptr, path, ARRAYSIZE(path))) return;
    if (g_single) CloseHandle(g_single), g_single = nullptr;    // the new window takes this one's place
    SHELLEXECUTEINFOW run = { sizeof run };
    run.fMask = SEE_MASK_NOASYNC;
    run.hwnd = g_window;
    run.lpVerb = L"runas";
    run.lpFile = path;
    run.lpParameters = L"--backup";
    run.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&run)) DestroyWindow(g_window);
    else {
        g_single = CreateMutexW(nullptr, FALSE, L"Local\\RkControl");
        wcscpy_s(g_jobText, L"Windows was not given permission.");
        ShowBackup();
    }
}

void Backup(int id, const wchar_t *file)    // file: already chosen
{
    if (file && g_job.running) {    // the estimate; JobDone goes on
        g_job.cancel = 1;
        g_next = id;
        wcscpy_s(g_nextFile, file);
        return;
    }
    if (file) {
        EmmcClose(&g_job);
        wcscpy_s(g_job.file, file);
        Button_SetCheck(g_noBackup, BST_UNCHECKED);
    }
    g_toRestore = id == IdRestore || id == IdWindows;
    if (file) g_installing = id == IdWindows;
    if (id == IdRestore && !EmmcCanRestore(&g_job)) {
        g_toRestore = false;
        EmmcResultText(&g_job, g_jobText, ARRAYSIZE(g_jobText));
        g_jobBad = true;
        ShowBackup();
        return;
    }
    StartJob(id == IdSave ? EMMC_BACKUP : id == IdErasing ? (g_installing ? EMMC_INSTALL : EMMC_RESTORE) : id == IdWindows ? EMMC_LOOK : EMMC_CHECK);
}

void BackupCommanded(int id)
{
    wchar_t path[MAX_PATH] = L"";
    if (id == IdAdmin) { AsAdministrator(); return; }
    if (id == IdStop) {
        if (g_asking) {
            g_asking = false;
            EmmcClose(&g_job);
            wcscpy_s(g_jobText, L"Nothing was changed.");
        } else
            g_job.cancel = 1;
    } else if (id == IdErasing) {
        if (!g_asking || !IsWindowEnabled(g_erasing)) return;
        g_asking = false;
        Backup(id, nullptr);
    } else if (id == IdSaveFirst && InUse()) {
        wcscpy_s(path, g_job.file);
        g_job.evenInUse = TRUE;
        Backup(IdSave, path);
        return;
    } else if (id == IdSaveFirst) {
        if (!g_asking || g_simulated || !PickFolder(path) || !g_asking) return;
        g_asking = false;
        g_thenCheck = true;
        g_job.evenInUse = FALSE;
        Backup(IdSave, path);
    } else if (id == IdSave || id == IdCheck || id == IdRestore || id == IdWindows) {
        if (Busy() || g_asking || g_simulated) return;
        if (id == IdWindows && g_emmc.ours) {
            id = IdRestore;
            wcscpy_s(path, g_saved);
        }
        if ((!*path && !(id == IdSave ? PickFolder(path) : PickFile(path, id == IdWindows))) || Busy()) return;
        g_thenCheck = g_job.evenInUse = FALSE;
        Backup(id, path);
    }
    ShowBackup();
}

int Ask(const wchar_t *text)
{
#ifdef PREVIEW
    if (g_answer) { g_asked++; return g_answer; }
#endif
    return MessageBoxW(g_window, text, kTitle, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
}

bool MayClose()
{
    if (Busy() && Ask(g_job.kind == EMMC_RESTORE || g_job.kind == EMMC_INSTALL ? L"The eMMC is being written. If you stop now, it does not start until you do it again.\n\nStop anyway?" :
                                                           L"This is not finished. Stop?") != IDYES) return false;
    if (!g_job.running) return true;
    g_job.cancel = 1;    // JobDone closes the window
    g_closing = true;
    return false;
}

DWORD WINAPI Sampler(void *)
{
    do {
        Live live;
        g_hardware->Sample(&live);
        AcquireSRWLockExclusive(&g_lock);
        g_sampled = live;
        ReleaseSRWLockExclusive(&g_lock);
        PostMessageW(g_window, kSampled, 0, 0);
    } while (WaitForSingleObject(g_stop, 1000) == WAIT_TIMEOUT);
    return 0;
}

void TakeSample()
{
    AcquireSRWLockShared(&g_lock);
    g_live = g_sampled;
    ReleaseSRWLockShared(&g_lock);
    g_haveLive = true;
    Refresh();
}

// ---- the window ----

void ShowTopic(int topic)
{
    ListBox_SetCurSel(g_topics, topic);
    SetWindowTextW(g_help, kTopics[topic].text);
}

void ShowPage(Page page)
{
    if (page == Help && g_page != Help) ShowTopic(kTopicOf[g_page]);
    if (page == GraphicsPage && g_page != GraphicsPage) {
        wchar_t program[MAX_PATH];
        Program(program);
        g_graphicsNotice[0] = 0, g_graphicsBad = false;
        ListPrograms(program);
    }
    if (page == WindowsPage && g_page != WindowsPage) g_rangeNotice[0] = 0, ShowRanges();
    if (page == BackupPage && !Busy() && !g_asking) {
        FindEmmc();
        if (g_elevated && !g_emmc.windows && !g_job.estimate && !g_job.running && !g_simulated) StartJob(EMMC_ESTIMATE);
    }
    g_page = page;
    ShowBackup();
    const auto show = [](HWND w, bool on) { ShowWindow(w, on ? SW_SHOW : SW_HIDE); };
    for (HWND h : g_high) show(h, page == Speeds);
    for (HWND c : g_combo) show(c, page == Speeds);
    show(g_fan, page == Speeds && g_live.hasFan);
    show(g_defaults, page == Speeds);
    show(g_celsius, page == Overview);
    for (HWND l : g_link) show(l, page == WindowsPage);
    for (HWND r : g_range) show(r, page == WindowsPage);
    show(g_help, page == Help);
    show(g_topics, page == Help);
    for (HWND w : { g_program, g_browse, g_apply, g_graphicsDefaults }) show(w, page == GraphicsPage);
    for (HWND w : g_switch) show(w, page == GraphicsPage);
    unsigned wddm;
    show(g_retry, page == GraphicsPage && g_graphics->Version(&wddm) == Wddm::Lower);
    for (HWND n : g_nav) InvalidateRect(n, nullptr, FALSE);
    InvalidateRect(g_window, nullptr, FALSE);
}

void Layout()
{
    for (HFONT *f : { &g_font, &g_small, &g_bold, &g_big })
        if (*f) DeleteObject(*f);
    const auto font = [](double size, int weight) {
        return CreateFontW(-S(size), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    };
    g_font = font(14.5, FW_NORMAL), g_small = font(12.5, FW_NORMAL), g_bold = font(14.5, FW_SEMIBOLD), g_big = font(24, FW_SEMIBOLD);
    const auto place = [](HWND w, int x, int y, int cx, int cy, HFONT f) {
        SetWindowPos(w, nullptr, S(x), S(y), S(cx), S(cy), SWP_NOZORDER | SWP_NOACTIVATE);
        SetWindowFont(w, f, TRUE);
    };
    for (int i = 0; i < Pages; i++) place(g_nav[i], 10, 60 + (i - (i > BackupPage && !g_emmc.present)) * 42, kBarW - 20, 38, g_font);
    for (int i = 0; i < RKCLOCK_UNITS; i++) place(g_high[i], kX + 14, kHighY + i * kHighH, kW - 28, 22, g_bold);
    for (int i = 0; i < 5; i++) place(g_combo[i], kX + 206, kRowY + Row(i) * kRowH + 12, 220, 300, g_font);
    place(g_fan, kX + 206, kFanY + 12, 220, 300, g_font);
    place(g_defaults, kX, kHeight - 50, 170, 32, g_font);
    place(g_celsius, kX + kW - 210, 360, 194, 24, g_small);
    for (int i = 0; i < (int)ARRAYSIZE(kLinks); i++) place(g_link[i], kX + (i & 1) * ((kW + 16) / 2), 106 + i / 2 * 54, (kW - 16) / 2, 42, g_font);
    for (int i = 0; i < (int)Screen::Count; i++) place(g_range[i], kX + kW - 236, kRangeY + i * kRangeH + 11, 220, 200, g_font);
    place(g_topics, kX, 72, 168, kHeight - 96, g_font);
    ListBox_SetItemHeight(g_topics, 0, S(30));
    place(g_help, kX + 184, 72, kW - 184, kHeight - 96, g_font);
    place(g_program, kX + 100, kProgramY + 14, 384, 400, g_font);
    place(g_browse, kX + kW - 128, kProgramY + 12, 112, 32, g_font);
    for (int i = 0; i < kGraphicsCount; i++) place(g_switch[i], kX + kW - 236, kSwitchY + i * kSwitchH + 8, 220, 200, g_font);
    place(g_apply, kX, kHeight - 50, 130, 32, g_font);
    place(g_graphicsDefaults, kX + 146, kHeight - 50, 170, 32, g_font);
    place(g_retry, kX + kW - 190, kHeight - 50, 190, 32, g_font);
    const HWND rows[] = { g_save, g_check, g_restore, g_install };
    for (int i = 0; i < 4; i++) place(rows[i], kX + kW - 128, kBackupY + i * kBackupH + 10, 112, 32, g_font);
    place(g_admin, kX + 16, kJobY + 178, 230, 32, g_font);
    place(g_noBackup, kX + 16, kJobY + 144, kW - 32, 24, g_font);
    place(g_saveFirst, kX + 198, kJobY + 178, 150, 32, g_font);
    place(g_erase, kX + 16, kJobY + 120, kW - 32, 24, g_font);
    place(g_erasing, kX + 16, kJobY + 178, 170, 32, g_font);
    place(g_cancelJob, kX + kW - 128, kJobY + 178, 112, 32, g_font);
    InvalidateRect(g_window, nullptr, TRUE);
}

void Fit(HWND window, UINT dpi, bool center)
{
    MONITORINFO monitor = { sizeof monitor };
    GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor);
    const RECT work = monitor.rcWork;
    RECT frame = {};
    AdjustWindowRectExForDpi(&frame, (DWORD)GetWindowLongW(window, GWL_STYLE), FALSE, 0, dpi);
    const int extraW = frame.right - frame.left, extraH = frame.bottom - frame.top;
    g_scale = max(0.5, min(dpi / 96.0, min((work.right - work.left - extraW) / (double)kWidth, (work.bottom - work.top - extraH) / (double)kHeight)));
    const int w = S(kWidth) + extraW, h = S(kHeight) + extraH;
    RECT now;
    GetWindowRect(window, &now);
    const int x = center ? (work.left + work.right - w) / 2 : max(work.left, min(now.left, work.right - w));
    const int y = center ? (work.top + work.bottom - h) / 2 : max(work.top, min(now.top, work.bottom - h));
    SetWindowPos(window, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    Layout();
}

void DrawNav(const DRAWITEMSTRUCT &item)
{
    const bool picked = item.CtlID - IdPage == (UINT)g_page;
    Fill(item.hDC, item.rcItem, kSide);
    if (picked || (item.itemState & ODS_SELECTED)) Shape(item.hDC, item.rcItem, kPicked, kPicked, 8);
    RECT r = item.rcItem;
    if (picked) {
        RECT mark = { r.left + S(4), r.top + S(10), r.left + S(8), r.bottom - S(10) };
        Fill(item.hDC, mark, kAccent);
    }
    r.left += S(18);
    Text(item.hDC, picked ? g_bold : g_font, kInk, kPageNames[item.CtlID - IdPage], r, DT_SINGLELINE | DT_VCENTER);
    if ((item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT)) {
        r = item.rcItem;
        InflateRect(&r, -S(2), -S(2));
        DrawFocusRect(item.hDC, &r);
    }
}

void DrawTopic(const DRAWITEMSTRUCT &item)
{
    if (item.itemID >= ARRAYSIZE(kTopics)) return;
    const bool picked = item.itemState & ODS_SELECTED;
    Fill(item.hDC, item.rcItem, kPage);
    if (picked) Shape(item.hDC, item.rcItem, kPicked, kPicked, 8);
    RECT r = item.rcItem;
    r.left += S(10);
    Text(item.hDC, picked ? g_bold : g_font, kInk, kTopics[item.itemID].name, r, DT_SINGLELINE | DT_VCENTER);
    if ((item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT)) DrawFocusRect(item.hDC, &item.rcItem);
}

void SaveUnit()
{
    const DWORD value = g_useCelsius;
    RegSetKeyValueW(HKEY_CURRENT_USER, kKey, L"Celsius", REG_DWORD, &value, sizeof value);
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_CREATE: {
        g_window = window;
        const auto child = [&](const wchar_t *type, const wchar_t *text, DWORD style, int id, DWORD ex = 0) {
            return CreateWindowExW(ex, type, text, WS_CHILD | WS_TABSTOP | style, 0, 0, 0, 0, window, (HMENU)(INT_PTR)id, g_instance, nullptr);
        };
        FindEmmc();
        for (int i = 0; i < Pages; i++) g_nav[i] = child(L"BUTTON", kPageNames[i], (i != BackupPage || g_emmc.present ? WS_VISIBLE : 0) | BS_OWNERDRAW, IdPage + i);
        g_high[RKCLOCK_GPU] = child(L"BUTTON", L"Allow higher speeds for the GPU", BS_CHECKBOX, IdHigh);
        g_high[RKCLOCK_NPU] = child(L"BUTTON", L"Allow higher speeds for the NPU", BS_CHECKBOX, IdHighNpu);
        for (int i = 0; i < 5; i++) g_combo[i] = child(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, IdBig + i);
        for (const wchar_t *mode : { L"Powersave", L"Balanced", L"Performance" }) ComboBox_AddString(g_combo[4], mode);
        g_fan = child(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, IdFan);
        static const struct { const wchar_t *name; DWORD mode; } fans[] = {
            { L"Automatic (default)", RKCLOCK_FAN_BALANCED }, { L"Automatic, cooler", RKCLOCK_FAN_PERFORMANCE }, { L"Automatic, quieter", RKCLOCK_FAN_QUIET },
            { L"Always full speed", RKCLOCK_FAN_ALWAYS_ON }, { L"Off", RKCLOCK_FAN_OFF } };
        for (const auto &f : fans) ComboBox_SetItemData(g_fan, ComboBox_AddString(g_fan, f.name), f.mode);
        g_defaults = child(L"BUTTON", L"Reset to default", BS_PUSHBUTTON, IdDefaults);
        g_celsius = child(L"BUTTON", L"Show degrees Celsius", BS_AUTOCHECKBOX, IdCelsius);
        Button_SetCheck(g_celsius, g_useCelsius);
        for (int i = 0; i < (int)ARRAYSIZE(kLinks); i++) g_link[i] = child(L"BUTTON", kLinks[i].text, BS_PUSHBUTTON, IdLink + i);
        for (int i = 0; i < (int)Screen::Count; i++) {
            g_range[i] = child(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, IdRange + i);
            for (const wchar_t *range : { L"Automatic", L"Limited (TV)", L"Full" }) ComboBox_AddString(g_range[i], range);
        }
        g_help = child(L"EDIT", L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL, IdHelp);
        g_topics = child(L"LISTBOX", L"", LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS, IdTopics);
        for (const Topic &t : kTopics) ListBox_AddString(g_topics, t.name);
        ShowTopic(0);
        g_program = child(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, IdProgram);
        g_browse = child(L"BUTTON", L"Browse\x2026", BS_PUSHBUTTON, IdBrowse);
        for (int i = 0; i < kGraphicsCount; i++) g_switch[i] = child(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, IdSwitch + i);
        g_apply = child(L"BUTTON", L"Apply", BS_PUSHBUTTON, IdApply);
        Button_SetElevationRequiredState(g_apply, TRUE);
        g_graphicsDefaults = child(L"BUTTON", L"Reset to default", BS_PUSHBUTTON, IdGraphicsDefaults);
        g_retry = child(L"BUTTON", L"Try WDDM 2.4 again", BS_PUSHBUTTON, IdRetry);
        Button_SetElevationRequiredState(g_retry, TRUE);
        ListPrograms(L"");
        g_save = child(L"BUTTON", L"Back up\x2026", BS_PUSHBUTTON, IdSave);
        g_check = child(L"BUTTON", L"Check\x2026", BS_PUSHBUTTON, IdCheck);
        g_restore = child(L"BUTTON", L"Restore\x2026", BS_PUSHBUTTON, IdRestore);
        g_install = child(L"BUTTON", L"Install\x2026", BS_PUSHBUTTON, IdWindows);
        g_erase = child(L"BUTTON", L"Yes, erase everything on the eMMC, also Android and its files", BS_AUTOCHECKBOX, IdErase);
        g_erasing = child(L"BUTTON", L"Erase and restore", BS_PUSHBUTTON, IdErasing);
        g_noBackup = child(L"BUTTON", L"I do not need a backup of what is on it now", BS_AUTOCHECKBOX, IdNoBackup);
        g_saveFirst = child(L"BUTTON", L"Back up first\x2026", BS_PUSHBUTTON, IdSaveFirst);
        g_cancelJob = child(L"BUTTON", L"Cancel", BS_PUSHBUTTON, IdStop);
        g_admin = child(L"BUTTON", L"Continue as administrator", BS_PUSHBUTTON, IdAdmin);
        Button_SetElevationRequiredState(g_admin, TRUE);
        return 0;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wParam), code = HIWORD(wParam);
        if (id >= IdPage && id < IdPage + Pages) ShowPage((Page)(id - IdPage));
        else if (id >= IdLink && id < IdLink + (int)ARRAYSIZE(kLinks)) ShellExecuteW(window, nullptr, kLinks[id - IdLink].target, nullptr, nullptr, SW_SHOWNORMAL);
        else if (id >= IdSave && id <= IdAdmin) {
            if (code == BN_CLICKED) PostMessageW(window, WM_APP + 4, id, 0);
        } else if (id == IdTopics) {
            if (code == LBN_SELCHANGE) ShowTopic(ListBox_GetCurSel(g_topics));
        } else if (id >= IdRange && id < IdSwitch) {
            if (code == CBN_SELENDOK) PostMessageW(window, WM_APP + 3, id - IdRange, 0);
        } else if (id >= IdProgram && id < IdSwitch + kGraphicsCount) {
            const bool list = id == IdProgram || id >= IdSwitch;
            if (code == (list ? CBN_SELENDOK : BN_CLICKED)) PostMessageW(window, WM_APP + 2, id, 0);
        } else if (id == IdCelsius) {
            g_useCelsius = Button_GetCheck(g_celsius) == BST_CHECKED;
            SaveUnit();
            InvalidateRect(window, nullptr, FALSE);
        } else if (((id == IdHigh || id == IdHighNpu || id == IdDefaults) && code == BN_CLICKED) || (((id >= IdBig && id <= IdMode) || id == IdFan) && code == CBN_SELENDOK))
            PostMessageW(window, WM_APP, id, 0);    // after the list has closed
        return 0;
    }
    case WM_APP: Changed((int)wParam); return 0;
    case WM_APP + 2: GraphicsCommanded((int)wParam); return 0;
    case WM_APP + 3: RangeChosen((int)wParam); return 0;
    case WM_APP + 4: BackupCommanded((int)wParam); return 0;
    case kJobDone: JobDone(); return 0;
    case WM_TIMER:
        if (g_page == BackupPage) InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_CLOSE:
        if (MayClose()) DestroyWindow(window);
        return 0;
    case WM_QUERYENDSESSION: return !Busy();    // Windows shows the reason and lets the user decide
    case WM_HELP: ShowPage(Help); return TRUE;
    case kSampled: TakeSample(); return 0;
    case WM_DRAWITEM:
        if (wParam == IdTopics) DrawTopic(*(DRAWITEMSTRUCT *)lParam);
        else DrawNav(*(DRAWITEMSTRUCT *)lParam);
        return TRUE;
    case WM_CTLCOLORLISTBOX:
        if ((HWND)lParam == g_topics) return (LRESULT)g_pageBrush;
        break;
    case WM_CTLCOLORSTATIC:
        SetTextColor((HDC)wParam, kInk);
        SetBkColor((HDC)wParam, (HWND)lParam == g_help ? kPage : kCard);
        return (LRESULT)((HWND)lParam == g_help ? g_pageBrush : g_cardBrush);
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(window, &ps);
        RECT client;
        GetClientRect(window, &client);
        HDC memory = CreateCompatibleDC(dc);
        HBITMAP bitmap = CreateCompatibleBitmap(dc, client.right, client.bottom);
        HGDIOBJ old = SelectObject(memory, bitmap);
        Draw(memory, client);
        BitBlt(dc, 0, 0, client.right, client.bottom, memory, 0, 0, SRCCOPY);
        SelectObject(memory, old);
        DeleteObject(bitmap);
        DeleteDC(memory);
        EndPaint(window, &ps);
        return 0;
    }
    case WM_DPICHANGED: Fit(window, HIWORD(wParam), false); return 0;
    case WM_DESTROY:
        g_job.cancel = 1;
        g_job.window = nullptr;
        EmmcClose(&g_job);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

#ifdef PREVIEW
// RkControl-x64.exe --simulate --render out.bmp page scale [old] [high]
int Render(const wchar_t *path, double scale)
{
    g_scale = scale;
    SetWindowPos(g_window, nullptr, 0, 0, S(kWidth) + 40, S(kHeight) + 60, SWP_NOZORDER | SWP_NOMOVE);
    Layout();
    ShowWindow(g_window, SW_SHOWNA);
    ShowPage(g_page);
    const int w = S(kWidth), h = S(kHeight);
    HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
    BITMAPINFO info = {};
    info.bmiHeader = { sizeof info.bmiHeader, w, h, 1, 32, BI_RGB };
    void *bits = nullptr;
    SelectObject(dc, CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0));
    Draw(dc, { 0, 0, w, h });
    for (HWND child = GetWindow(g_window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        if (!(GetWindowLongW(child, GWL_STYLE) & WS_VISIBLE)) continue;
        RECT r;
        GetWindowRect(child, &r);
        MapWindowPoints(nullptr, g_window, (POINT *)&r, 2);
        HDC own = CreateCompatibleDC(dc);
        SelectObject(own, CreateCompatibleBitmap(screen, r.right - r.left, r.bottom - r.top));
        Fill(own, { 0, 0, r.right - r.left, r.bottom - r.top }, kPage);    // what the lines below leave out: a scroll bar, the rest of a list
        const int id = GetDlgCtrlID(child);
        if (id == IdTopics) {
            for (int i = 0; i < (int)ARRAYSIZE(kTopics); i++) {
                DRAWITEMSTRUCT item = { ODT_LISTBOX, IdTopics, (UINT)i, 0, (UINT)(i == ListBox_GetCurSel(child) ? ODS_SELECTED : 0), child, own, { 0, i * S(30), r.right - r.left, (i + 1) * S(30) }, 0 };
                DrawTopic(item);
            }
        } else if (id < IdPage + Pages) {
            DRAWITEMSTRUCT item = { ODT_BUTTON, (UINT)id, 0, 0, ODS_NOFOCUSRECT, child, own, { 0, 0, r.right - r.left, r.bottom - r.top }, 0 };
            DrawNav(item);
        } else
            SendMessageW(child, WM_PRINTCLIENT, (WPARAM)own, PRF_CLIENT | PRF_ERASEBKGND);
        BitBlt(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, own, 0, 0, SRCCOPY);
        DeleteDC(own);
    }
    GdiFlush();
    const DWORD size = w * h * 4, offset = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    const BITMAPFILEHEADER header = { 0x4D42, offset + size, 0, 0, offset };
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD done;
    WriteFile(file, &header, sizeof header, &done, nullptr);
    WriteFile(file, &info.bmiHeader, sizeof info.bmiHeader, &done, nullptr);
    WriteFile(file, bits, size, &done, nullptr);
    CloseHandle(file);
    return 0;
}

// Every change of the window against the made-up computer.
#define CHECK(c) check((c), __LINE__)

// The whole way through the eMMC page, on a file in place of the eMMC.  folder: empty.
int BackupTest(const wchar_t *folder)
{
    int failed = 0;
    wchar_t disk[MAX_PATH], saved[MAX_PATH];
    const auto check = [&](bool ok, int line) { if (!ok) failed++, printf("line %d failed: %ls\n", line, g_jobText); };
    const auto wait = [] {
        MSG message;
        while (g_waiting && GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
    };
    const auto fill = [&](BYTE value) {
        static BYTE block[1 << 20];
        DWORD got;
        const HANDLE h = CreateFileW(disk, GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, 0, nullptr);
        for (int i = 0; i < 60; i++) memset(block, i % 3 ? value + i : 0, sizeof block), WriteFile(h, block, sizeof block, &got, nullptr);
        CloseHandle(h);
    };
    const auto first = [&] {
        BYTE bytes[2] = {};
        DWORD got;
        const HANDLE h = CreateFileW(disk, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        SetFilePointer(h, 1 << 20, nullptr, FILE_BEGIN);
        ReadFile(h, bytes, 1, &got, nullptr);
        CloseHandle(h);
        return bytes[0];
    };
    const auto shown = [](HWND w) { return (GetWindowLongW(w, GWL_STYLE) & WS_VISIBLE) != 0; };
    swprintf_s(disk, L"%ls\\disk.bin", folder);
    fill(7);
    g_job.testDisk = disk;
    EmmcForget();
    g_job.testBoard = L"Test board";
    ShowPage(BackupPage);
    CHECK(g_emmc.present && IsWindowEnabled(g_save) && !shown(g_erase) && !shown(g_cancelJob));
    Backup(IdSave, folder);
    CHECK(Busy() && !IsWindowEnabled(g_save) && shown(g_cancelJob));
    wait();
    CHECK(!g_jobBad && g_job.result == EMMC_OK && IsWindowEnabled(g_save));
    wcscpy_s(saved, g_job.file);
    Backup(IdCheck, saved); wait();
    CHECK(!g_jobBad && !g_asking && wcsstr(g_jobText, L"undamaged"));
    fill(90);
    Backup(IdRestore, saved); wait();
    CHECK(g_asking && shown(g_erase) && !IsWindowEnabled(g_erasing) && !IsWindowEnabled(g_restore));
    BackupCommanded(IdErasing);    // without the tick
    CHECK(g_asking && !Busy() && first() == 91);
    BackupCommanded(IdStop);
    CHECK(!g_asking && !shown(g_erase) && first() == 91);
    Backup(IdRestore, saved); wait();
    Button_SetCheck(g_erase, BST_CHECKED); ShowBackup();
    CHECK(IsWindowEnabled(g_erasing));
    BackupCommanded(IdErasing);
    CHECK(Busy() && !g_asking); wait();
    CHECK(!g_jobBad && g_job.result == EMMC_OK && first() == 8 && Button_GetCheck(g_erase) == BST_UNCHECKED);
    g_job.testBoard = L"Another board";
    Backup(IdRestore, saved);
    CHECK(!Busy() && !g_asking && g_jobBad && wcsstr(g_jobText, L"Nothing was changed"));
    // a Windows image and a linux.img, made by emmcbackup/test/image.py
    wchar_t image[MAX_PATH];
    swprintf_s(image, L"%ls\\a.img", folder);
    if (GetFileAttributesW(image) != INVALID_FILE_ATTRIBUTES) {
        wchar_t android[MAX_PATH];    // one with a partition table, else its backup does not count
        swprintf_s(android, L"%ls\\linux.img", folder);
        CHECK(CopyFileW(android, disk, FALSE));
        const BYTE was = first();
        g_job.testBoard = L"Indiedroid Nova";
        Backup(IdWindows, image); wait();
        CHECK(g_asking && g_installing && shown(g_noBackup) && shown(g_saveFirst) && g_job.saved == EMMC_SAVED_NONE);
        Button_SetCheck(g_erase, BST_CHECKED); ShowBackup();
        CHECK(!IsWindowEnabled(g_erasing));    // no backup, and not said that none is needed
        BackupCommanded(IdErasing); CHECK(g_asking && !Busy() && first() == was);
        Button_SetCheck(g_noBackup, BST_CHECKED); ShowBackup();
        CHECK(IsWindowEnabled(g_erasing));
        BackupCommanded(IdStop); CHECK(!g_asking && first() == was);
        g_thenCheck = true; Backup(IdSave, folder); wait();
        CHECK(!g_jobBad && g_job.kind == EMMC_CHECK && g_job.result == EMMC_OK);
        Backup(IdWindows, image); wait();
        CHECK(g_asking && !shown(g_noBackup) && g_job.saved == EMMC_SAVED_CURRENT && *g_job.savedDate && !IsWindowEnabled(g_erasing));
        Button_SetCheck(g_erase, BST_CHECKED); ShowBackup(); BackupCommanded(IdErasing); wait();
        CHECK(!g_jobBad && g_job.kind == EMMC_INSTALL && g_job.result == EMMC_OK && g_emmc.ours);
        CHECK(*g_saved); wcscpy_s(saved, g_saved);
        Backup(IdRestore, saved); wait();
        CHECK(Unsaved() && shown(g_noBackup));
        Button_SetCheck(g_erase, BST_CHECKED); ShowBackup(); CHECK(!IsWindowEnabled(g_erasing));
        Button_SetCheck(g_noBackup, BST_CHECKED); ShowBackup(); BackupCommanded(IdErasing); wait();
        CHECK(!g_jobBad && g_job.result == EMMC_OK && first() == was && !g_emmc.ours);
        printf("Windows put on and taken off\n");
    }
    Backup(IdSave, folder); BackupCommanded(IdStop); wait();
    CHECK(!g_jobBad && g_job.result == EMMC_CANCELLED);
    // closing the window in the middle
    g_job.testBoard = L"Test board"; g_answer = IDNO;
    Backup(IdSave, folder);
    SendMessageW(g_window, WM_CLOSE, 0, 0);
    CHECK(g_asked == 1 && IsWindow(g_window) && !g_job.cancel);
    g_answer = IDYES;
    SendMessageW(g_window, WM_CLOSE, 0, 0);
    CHECK(g_asked == 2 && g_job.cancel);
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
    CHECK(!IsWindow(g_window) && g_job.result == EMMC_CANCELLED);
    EmmcForget();
    printf("eMMC page: %d failed\n", failed);
    return failed != 0;
}

int SelfTest()
{
    int failed = 0, checks = 0;
    const auto check = [&](bool ok, int line) { checks++; if (!ok) failed++, printf("line %d failed\n", line); };
    const auto pick = [](int combo, DWORD mhz) {
        for (int i = 0; i < ComboBox_GetCount(g_combo[combo]); i++)
            if ((DWORD)ComboBox_GetItemData(g_combo[combo], i) == mhz) {
                ComboBox_SetCurSel(g_combo[combo], i);
                Changed(IdBig + combo);
                TakeSample();
                return true;
            }
        return false;
    };
    const auto step = [](int id) { Changed(id); g_hardware->Sample(&g_sampled); TakeSample(); };
    const auto resample = [] { g_hardware->Sample(&g_sampled); TakeSample(); };
    const auto automatic = [] { static wchar_t text[48]; ComboBox_GetLBText(g_combo[2], 0, text); return text; };
    const RKCLOCK_STATUS &s = g_live.status;
    resample();
    const bool recent = s.Unit[1].Offered > 750;    // the firmware
    const DWORD top = recent ? 1000 : 900, npuDefault = recent ? 0 : RKCLOCK_NPU_DEFAULT;
    CHECK(s.Unit[0].Offered == top && s.Unit[0].Now == 893 && !wcscmp(automatic(), L"Automatic (900 MHz)"));
    CHECK(!High() && !g_limits.big && Picked(0) == 0 && !pick(2, 1000) && !IsWindowEnabled(g_high[0]) == !recent && !IsWindowEnabled(g_high[1]) == !recent);
    CHECK(Picked(3) == npuDefault && s.Unit[1].Now == 300);
    CHECK(pick(3, 300)); resample(); CHECK(s.Unit[1].Want == 300 && Picked(3) == 300);
    CHECK(pick(3, 0) == recent); resample();
    CHECK(!recent || (s.Unit[1].Want == 0 && Picked(3) == 0 && s.Unit[1].Now == CP_NPU_IDLE && Goal(RKCLOCK_NPU) == CP_NPU_BUSY));
    CHECK(!pick(3, 900) && pick(3, 800) == recent && pick(3, 750)); resample(); CHECK(s.Unit[1].Want == 750);
    CHECK(pick(2, 900)); resample(); CHECK(s.Unit[0].Want == 900 && s.Unit[1].Want == 750);
    CHECK(pick(0, 2208)); resample(); CHECK(g_limits.big == 2208 && Picked(0) == 2208 && !High());
    step(IdHigh);
    CHECK(High() == RKCLOCK_HIGH_GPU && g_limits.big == 2208 && s.Unit[0].Want == 900 && Picked(2) == 900);
    CHECK(pick(2, 1000) == recent && !pick(3, 900)); resample();    // the NPU's switch is its own
    CHECK(s.Unit[0].Want == top && s.Unit[0].Now == top - 7 && s.Unit[0].Microvolts == (recent ? 850000u : 800000u));
    if (recent) step(IdHighNpu);
    CHECK(pick(3, 900) == recent && pick(3, 1000) == recent); resample();
    CHECK(s.Unit[0].Want == top && s.Unit[1].Want == (recent ? 1000u : 750u) && s.Unit[1].Now == (recent ? 993u : 750u));
    step(IdHigh);
    CHECK(High() == (recent ? RKCLOCK_HIGH_NPU : 0u) && g_limits.big == 2208 && s.Unit[0].Want == 900 && Picked(2) == 900 && s.Unit[1].Want == (recent ? 1000u : 750u) && Picked(3) == s.Unit[1].Want);
    if (recent) step(IdHighNpu);
    CHECK(!High() && s.Unit[0].Want == 900 && s.Unit[1].Want == (recent ? 800u : 750u) && Picked(3) == s.Unit[1].Want);
    CHECK(pick(2, 800)); resample(); CHECK(s.Unit[0].Want == 800 && s.Unit[0].Now == 800);
    CHECK(pick(0, 0)); resample(); CHECK(g_limits.big == 0);
    CHECK(pick(1, 1200)); resample(); CHECK(g_limits.little == 1200);
    CHECK(pick(1, 0)); resample(); CHECK(g_limits.little == 0);
    g_hardware->SetLimits({ 1700, 0 }); resample(); CHECK(Picked(0) == 1700);    // set elsewhere: shown as it is
    ComboBox_SetCurSel(g_combo[4], 2); step(IdMode); CHECK(g_hardware->GetMode() == PowerMode::Performance);
    resample(); CHECK(g_live.bigMhz == 1700 && g_live.littleMhz == 1864);
    g_hardware->SetLimits({ 0, 0 }); resample(); CHECK(g_live.bigMhz == 2254); g_hardware->SetLimits({ 1700, 0 }); resample();
    ComboBox_SetCurSel(g_combo[4], 0); step(IdMode); CHECK(g_hardware->GetMode() == PowerMode::Powersave && g_live.bigMhz == 1200);
    CHECK(s.Unit[0].Now == 400 && !wcscmp(automatic(), L"Automatic (400 MHz)"));
    ComboBox_SetCurSel(g_combo[4], 2); step(IdMode); CHECK(s.Unit[0].Now == 800);
    CHECK(pick(2, 0)); resample(); CHECK(s.Unit[0].Now == 893); step(IdHigh); CHECK(s.Unit[0].Now == top - 7 && !wcscmp(automatic(), recent ? L"Automatic (1000 MHz)" : L"Automatic (900 MHz)"));
    step(IdDefaults);
    CHECK(!High() && !g_limits.big && !g_limits.little && !s.Unit[0].Want && s.Unit[1].Want == npuDefault && Picked(3) == npuDefault && g_hardware->GetMode() == PowerMode::Balanced);
    CHECK(!*g_notice);
    if (g_live.hasFan) {
        const auto fan = [&](int row) { ComboBox_SetCurSel(g_fan, row); step(IdFan); return g_live.fan.Mode; };
        CHECK(g_live.fan.Mode == RKCLOCK_FAN_BALANCED && ComboBox_GetCurSel(g_fan) == 0);
        CHECK(fan(1) == RKCLOCK_FAN_PERFORMANCE && fan(2) == RKCLOCK_FAN_QUIET && fan(4) == RKCLOCK_FAN_OFF && fan(3) == RKCLOCK_FAN_ALWAYS_ON);
        CHECK(ComboBox_GetCurSel(g_fan) == 3 && g_live.fan.Percent == 100);
        step(IdDefaults); CHECK(g_live.fan.Mode == RKCLOCK_FAN_BALANCED && ComboBox_GetCurSel(g_fan) == 0 && !*g_notice);
        ShowPage(Speeds); CHECK(GetWindowLongW(g_fan, GWL_STYLE) & WS_VISIBLE);
        ShowPage(Overview);
    }
    CHECK(!(GetWindowLongW(g_fan, GWL_STYLE) & WS_VISIBLE));

    // graphics: chosen, applied, per program, back
    const auto program = [](int i) { ComboBox_SetCurSel(g_program, i); GraphicsCommanded(IdProgram); };
    const auto turn = [](int option, Switch s) {
        for (int i = 0; i < ComboBox_GetCount(g_switch[option]); i++)
            if ((Switch)ComboBox_GetItemData(g_switch[option], i) == s) { ComboBox_SetCurSel(g_switch[option], i); GraphicsCommanded(IdSwitch + option); return true; }
        return false;
    };
    const auto shows = [](int option) { return (Switch)ComboBox_GetItemData(g_switch[option], ComboBox_GetCurSel(g_switch[option])); };
    ShowPage(GraphicsPage);
    CHECK(ComboBox_GetCount(g_program) == 4 && ComboBox_GetCurSel(g_program) == 0 && shows(0) == Switch::On && !turn(0, Switch::Unset) && !IsWindowEnabled(g_apply));
    CHECK(turn(1, Switch::Off) && g_changeCount == 1 && IsWindowEnabled(g_apply) && g_graphics->Get(L"", 1) == Switch::Unset);
    CHECK(turn(1, Switch::On) && !g_changeCount && !IsWindowEnabled(g_apply));    // as it was: nothing to do
    CHECK(turn(1, Switch::Off)); program(2);
    CHECK(shows(1) == Switch::Unset && turn(1, Switch::On) && turn(3, Switch::Off) && g_changeCount == 3);
    program(0); CHECK(shows(1) == Switch::Off); program(2); CHECK(shows(1) == Switch::On && shows(3) == Switch::Off);
    GraphicsCommanded(IdApply);
    CHECK(!g_changeCount && !g_graphicsBad && ComboBox_GetCurSel(g_program) == 2 && shows(3) == Switch::Off);
    CHECK(g_graphics->Get(L"", 1) == Switch::Off && g_graphics->Get(L"game.exe", 1) == Switch::On && g_graphics->Get(L"game.exe", 3) == Switch::Off && g_graphics->Get(L"vlc.exe", 1) == Switch::Unset);
    GraphicsCommanded(IdGraphicsDefaults); CHECK(g_changeCount == 2); GraphicsCommanded(IdApply);
    CHECK(shows(1) == Switch::Unset && shows(3) == Switch::Unset && g_graphics->Get(L"", 1) == Switch::Off);
    program(0); GraphicsCommanded(IdGraphicsDefaults); CHECK(g_changeCount == 1); GraphicsCommanded(IdApply); CHECK(Plain(L"", g_graphics->Get(L"", 1)) == Switch::On);
    ListPrograms(L"new game.exe"); CHECK(ComboBox_GetCount(g_program) == 5 && turn(0, Switch::Off)); ShowPage(Speeds); ShowPage(GraphicsPage);
    CHECK(shows(0) == Switch::Off && g_changeCount == 1 && turn(0, Switch::Unset) && !g_changeCount);

    // the black level of each screen
    ShowPage(WindowsPage);
    CHECK(ComboBox_GetCurSel(g_range[0]) == 0 && ComboBox_GetCurSel(g_range[1]) == 0 && ComboBox_GetCount(g_range[0]) == (int)kRanges);
    ComboBox_SetCurSel(g_range[0], 1); RangeChosen(0);
    CHECK(g_graphics->Range(Screen::Hdmi) == 1 && g_graphics->Range(Screen::UsbC) == 0 && !*g_rangeNotice);
    ShowPage(Speeds); CHECK(!(GetWindowLongW(g_range[0], GWL_STYLE) & WS_VISIBLE)); ShowPage(WindowsPage);
    CHECK(ComboBox_GetCurSel(g_range[0]) == 1 && ComboBox_GetCurSel(g_range[1]) == 0);
    ComboBox_SetCurSel(g_range[0], 0); RangeChosen(0); CHECK(g_graphics->Range(Screen::Hdmi) == 0);
    CHECK(kRangeY + (int)Screen::Count * kRangeH + 10 + 36 <= kHeight);
    ShowPage(GraphicsPage);

    // the driver at WDDM 2.0, tried again
    CHECK(!(GetWindowLongW(g_retry, GWL_STYLE) & WS_VISIBLE));
    Graphics *usual = g_graphics;
    g_graphics = CreateSimulatedGraphics(true);
    ShowPage(Speeds); CHECK(!(GetWindowLongW(g_retry, GWL_STYLE) & WS_VISIBLE));
    ShowPage(GraphicsPage); CHECK(GetWindowLongW(g_retry, GWL_STYLE) & WS_VISIBLE);
    unsigned wddm; GraphicsCommanded(IdRetry);
    CHECK(!(GetWindowLongW(g_retry, GWL_STYLE) & WS_VISIBLE) && g_graphics->Version(&wddm) == Wddm::Restart && *g_graphicsNotice && !g_graphicsBad);
    g_graphics = usual; ListPrograms(L"");

    // DXVK: for all programs only
    constexpr int dxvk = kGraphicsCount - 1;
    program(0); CHECK(kGraphics[dxvk].everywhere && shows(dxvk) == Switch::On && turn(dxvk, Switch::Off) && g_changeCount == 1);
    GraphicsCommanded(IdApply); CHECK(shows(dxvk) == Switch::Off && g_graphics->Get(L"", dxvk) == Switch::Off);
    program(2); CHECK(!IsWindowEnabled(g_switch[dxvk]) && shows(dxvk) == Switch::Unset && !turn(dxvk, Switch::Off));
    GraphicsCommanded(IdGraphicsDefaults); CHECK(!g_changeCount);
    program(0); GraphicsCommanded(IdGraphicsDefaults); CHECK(g_changeCount == 1); GraphicsCommanded(IdApply); CHECK(shows(dxvk) == Switch::On);

    // the driver's own Direct3D 12: for all programs only, after a restart
    constexpr int own = kGraphicsCount - 3;
    CHECK(kGraphics[own].restart && kGraphics[own].everywhere && shows(own) == Switch::On && turn(own, Switch::Off) && g_changeCount == 1);
    GraphicsCommanded(IdApply); CHECK(shows(own) == Switch::Off && g_graphics->Get(L"", own) == Switch::Off && wcsstr(g_graphicsNotice, L"Restart the computer"));
    program(2); CHECK(!IsWindowEnabled(g_switch[own]) && !turn(own, Switch::On));
    program(0); CHECK(turn(own, Switch::On) && turn(0, Switch::Off)); GraphicsCommanded(IdApply);
    CHECK(shows(own) == Switch::On && wcsstr(g_graphicsNotice, L"next time") && wcsstr(g_graphicsNotice, L"after a restart"));
    GraphicsCommanded(IdGraphicsDefaults); GraphicsCommanded(IdApply); CHECK(shows(0) == Switch::On && !wcsstr(g_graphicsNotice, L"restart"));

    // Direct3D 12: on for all, the program's own choice before that, and the path of one that was browsed for
    constexpr int d3d12 = kGraphicsCount - 2;
    CHECK(kGraphics[d3d12].user && shows(d3d12) == Switch::On && turn(d3d12, Switch::Off) && g_changeCount == 1 && !*g_changes[0].path);
    GraphicsCommanded(IdApply); CHECK(shows(d3d12) == Switch::Off && g_graphics->Get(L"", d3d12) == Switch::Off);
    program(2); CHECK(shows(d3d12) == Switch::Unset && turn(d3d12, Switch::On)); GraphicsCommanded(IdApply);
    CHECK(shows(d3d12) == Switch::On && g_graphics->Get(L"game.exe", d3d12) == Switch::On && g_graphics->Get(L"", d3d12) == Switch::Off);
    GraphicsCommanded(IdGraphicsDefaults); GraphicsCommanded(IdApply); CHECK(shows(d3d12) == Switch::Unset);
    program(0); GraphicsCommanded(IdGraphicsDefaults); GraphicsCommanded(IdApply); CHECK(shows(d3d12) == Switch::On && !g_changeCount);
    wcscpy_s(g_browsed, L"C:\\Else\\found.exe"); ListPrograms(L"found.exe");
    CHECK(turn(d3d12, Switch::Off) && !wcscmp(g_changes[0].path, g_browsed) && turn(0, Switch::Off) && !*g_changes[1].path && turn(0, Switch::Unset) && turn(d3d12, Switch::Unset) && !g_changeCount);
    g_browsed[0] = 0; ListPrograms(L"");
    for (int i = 0; i < kGraphicsCount; i++) {    // nothing on the page lies over something else
        RECT box, apply;
        GetWindowRect(g_switch[i], &box); GetWindowRect(g_apply, &apply);
        CHECK(box.bottom - box.top <= S(kSwitchH) && box.bottom < apply.top);
    }
    CHECK(kSwitchY + kGraphicsCount * kSwitchH + 16 + 36 <= kHeight - 50);

    // the second copy, on this (Wine's) registry
    Graphics *real = CreateWindowsGraphics();
    const auto run = [](const wchar_t *rest) { wchar_t line[600]; swprintf_s(line, L"RkControl.exe %ls", rest); return GraphicsCommand(line); };
    const GraphicsChange some[] = { { L"", 1, Switch::Off }, { L"rk test \x00E9.exe", 2, Switch::Off }, { L"rk test \x00E9.exe", 1, Switch::On } };
    wchar_t text[600];
    CHECK(GraphicsCommandLine(some, 3, text, ARRAYSIZE(text)) && run(text) == 0);
    CHECK(real->Get(L"", 1) == Switch::Off && real->Get(some[1].program, 2) == Switch::Off && real->Get(some[1].program, 1) == Switch::On && real->Get(some[1].program, 0) == Switch::Unset);
    static wchar_t names[50][MAX_PATH];
    bool listed = false;
    for (int i = real->Programs(names, 50); i--;) listed |= !_wcsicmp(names[i], some[1].program);
    CHECK(listed && real->Programs(names, 0) == 0);
    for (const wchar_t *bad : { L"--graphics-set \"|PATH=0\"", L"--graphics-set \"a.exe|PAN_GS=1\"", L"--graphics-set \"a.exe|PAN_GS=00\"", L"--graphics-set \"..\\a.exe|PAN_GS=0\"",
                                L"--graphics-set \"a.txt|PAN_GS=0\"", L"--graphics-set PAN_GS=0", L"--graphics-set \"a.exe|DXVK=0\"", L"--graphics-set \"|PAN_GS\"", L"--graphics-set \"|PAN_GS=0\" \"|PAN_G=0\"" }) CHECK(run(bad) == 2);
    CHECK(real->Get(L"", 2) == Switch::Unset && real->Get(L"a.exe", 2) == Switch::Unset);    // a bad one stops all of them
    if (real->Has(dxvk)) {    // DxvkSwap.exe is in this Wine
        CHECK(run(L"--graphics-set \"|DXVK=0\"") == 0 && real->Get(L"", dxvk) == Switch::Off);
        CHECK(run(L"--graphics-set \"|DXVK=-\"") == 0 && real->Get(L"", dxvk) == Switch::Unset && real->Get(L"a.exe", dxvk) == Switch::Unset);
        printf("DXVK switched off and on\n");
    } else
        CHECK(run(L"--graphics-set \"|DXVK=0\"") == 1);
    CHECK(run(L"--graphics-set \"|D3D12=0\"") == 2 && run(L"--graphics-set \"a.exe|D3D12=+\"") == 2);    // never as administrator
    const GraphicsChange games[] = { { L"", d3d12, Switch::Off }, { L"rk game.exe", d3d12, Switch::On, L"C:\\Else\\rk game.exe" } };
    CHECK(GraphicsCommandLine(games, 2, text, ARRAYSIZE(text)) && !wcscmp(text, L"--graphics-set"));
    if (real->Has(d3d12)) {    // D3d12Games.exe is in this Wine
        const Applied done = real->Apply(nullptr, games, 2);
        wchar_t where[MAX_PATH] = L""; DWORD size = sizeof where;
        CHECK((done == Applied::Yes || done == Applied::Later) && real->Get(L"", d3d12) == Switch::Off && real->Get(L"rk game.exe", d3d12) == Switch::On && real->Get(L"b.exe", d3d12) == Switch::Unset);
        CHECK(RegGetValueW(HKEY_CURRENT_USER, L"SOFTWARE\\D3d12Games\\Apps\\rk game.exe", L"Path", RRF_RT_REG_SZ, nullptr, where, &size) == ERROR_SUCCESS && !wcscmp(where, games[1].path));
        listed = false;
        for (int i = real->Programs(names, 50); i--;) listed |= !_wcsicmp(names[i], games[1].program);
        const GraphicsChange back[] = { { L"", d3d12, Switch::On }, { L"rk game.exe", d3d12, Switch::Unset } };
        const Applied undone = real->Apply(nullptr, back, 2);
        CHECK(listed && (undone == Applied::Yes || undone == Applied::Later) && real->Get(L"", d3d12) == Switch::Unset && real->Get(L"rk game.exe", d3d12) == Switch::Unset);
        RegDeleteTreeW(HKEY_CURRENT_USER, L"SOFTWARE\\D3d12Games");
        printf("Direct3D 12 switched off and on\n");
    } else
        CHECK(real->Apply(nullptr, games, 2) == Applied::Failed);
    CHECK(run(L"--simulate") == -1 && run(L"") == -1);
    const DWORD one = 1, zero = 0;
    const wchar_t parameters[] = L"SYSTEM\\CurrentControlSet\\Services\\maliwddm\\Parameters", device[] = L"SYSTEM\\CurrentControlSet\\Enum\\ACPI\\RKCP7410",
                  trace[] = L"SYSTEM\\CurrentControlSet\\Enum\\ACPI\\RKCP7410\\0\\Device Parameters\\maliwddm";
    const DWORD v20 = 0x2000, v24 = 0x2400;
    CHECK(real->Version(&wddm) == Wddm::Normal && !wddm);
    RegSetKeyValueW(HKEY_LOCAL_MACHINE, trace, L"WddmVersion", REG_DWORD, &v24, 4); CHECK(real->Version(&wddm) == Wddm::Normal && wddm == 0x2400);
    RegSetKeyValueW(HKEY_LOCAL_MACHINE, trace, L"WddmVersion", REG_DWORD, &v20, 4); CHECK(real->Version(&wddm) == Wddm::Normal && wddm == 0x2000);
    CHECK(!real->Range(Screen::Hdmi) && run(L"--black-level 0 1") == 0 && run(L"--black-level 1 2") == 0 && real->Range(Screen::Hdmi) == 1 && real->Range(Screen::UsbC) == 2);
    CHECK(run(L"--black-level 0 0") == 0 && run(L"--black-level 0 0") == 0 && !real->Range(Screen::Hdmi) && real->Range(Screen::UsbC) == 2);
    for (const wchar_t *bad : { L"--black-level 2 1", L"--black-level 0 3", L"--black-level 0 11", L"--black-level x 1" }) CHECK(run(bad) == 2);
    CHECK(run(L"--black-level 0") == -1);
    for (const wchar_t *name : { L"WddmProbeFloor", L"WddmProbeFellBack", L"WddmProbeFellBackBuild", L"WddmProbeHardMisses" }) RegSetKeyValueW(HKEY_LOCAL_MACHINE, parameters, name, REG_DWORD, &v24, 4);
    CHECK(real->Version(&wddm) == Wddm::Lower && run(L"--wddm-retry") == 0 && real->Version(&wddm) == Wddm::Restart);
    RegSetKeyValueW(HKEY_LOCAL_MACHINE, parameters, L"WddmProbe", REG_DWORD, &v20, 4); CHECK(real->Version(&wddm) == Wddm::Lower && run(L"--wddm-retry") == 0 && real->Version(&wddm) == Wddm::Restart);
    CHECK(run(L"--wddm-retry x") == -1);
    {    // the driver's own Direct3D 12, with this program's folder as the driver's
        const wchar_t node[] = L"SYSTEM\\CurrentControlSet\\Enum\\ACPI\\RKCP7410\\0", driver[] = L"{rk-test}\\0000", key[] = L"SYSTEM\\CurrentControlSet\\Control\\Class\\{rk-test}\\0000",
                      name[] = L"UserModeDriverName", off[] = L"maliumd.dll\0maliumd.dll\0maliumd.dll\0maliumd.dll\0", three[] = L"maliumd.dll\0maliumd.dll\0maliumd.dll\0";
        wchar_t folder[MAX_PATH], file[MAX_PATH], vulkan[MAX_PATH] = L"", on[MAX_PATH + 64] = L"maliumd.dll\0maliumd.dll\0maliumd.dll", now[MAX_PATH + 64];
        GetTempPathW(ARRAYSIZE(folder), folder);
        swprintf_s(file, L"%lsmalid3d12.dll", folder); swprintf_s(vulkan, MAX_PATH - 1, L"%lsmalivk.json", folder);
        wcscpy_s(on + 36, MAX_PATH, file);
        const DWORD onSize = (DWORD)(36 + wcslen(file) + 2) * sizeof(wchar_t);
        const auto set = [&](const wchar_t *what, const wchar_t *value, DWORD bytes) { RegSetKeyValueW(HKEY_LOCAL_MACHINE, key, what, REG_MULTI_SZ, value, bytes); };
        const auto is = [&](const wchar_t *value, DWORD bytes) {
            DWORD size = sizeof now;
            return RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_MULTI_SZ, nullptr, now, &size) == ERROR_SUCCESS && size == bytes && !memcmp(now, value, bytes);
        };
        const wchar_t turnOff[] = L"--graphics-set \"|D3D12UMD=0\"", turnOn[] = L"--graphics-set \"|D3D12UMD=-\"";
        CHECK(!real->Has(own) && run(turnOff) == 1 && run(L"--d3d12-state") == 12);
        RegSetKeyValueW(HKEY_LOCAL_MACHINE, node, L"Driver", REG_SZ, driver, sizeof driver);
        set(L"VulkanDriverName", vulkan, (DWORD)(wcslen(vulkan) + 2) * sizeof(wchar_t)); set(name, off, sizeof off);
        DeleteFileW(file);
        CHECK(!real->Has(own) && run(turnOn) == 1 && is(off, sizeof off));    // an older driver
        CloseHandle(CreateFileW(file, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr));
        CHECK(real->Has(own) && real->Get(L"", own) == Switch::Off && run(L"--d3d12-state") == 11 && run(turnOff) == 0 && is(off, sizeof off));
        CHECK(run(turnOn) == 0 && is(on, onSize) && real->Get(L"", own) == Switch::Unset && run(L"--d3d12-state") == 10);
        CHECK(run(turnOff) == 0 && is(off, sizeof off) && run(L"--graphics-set \"a.exe|D3D12UMD=0\"") == 2);
        set(name, three, sizeof three); CHECK(!real->Has(own) && run(turnOn) == 1 && run(turnOff) == 1 && is(three, sizeof three));
        DeleteFileW(file); RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Class\\{rk-test}");
    }
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\maliwddm"); RegDeleteTreeW(HKEY_LOCAL_MACHINE, device);
    const wchar_t globalKey[] = L"SOFTWARE\\VitaMali\\Graphics\\Global";
    RegSetKeyValueW(HKEY_LOCAL_MACHINE, globalKey, L"PAN_GS", REG_DWORD, &zero, 4); CHECK(real->Get(L"", 2) == Switch::Off);
    RegSetKeyValueW(HKEY_LOCAL_MACHINE, globalKey, L"PAN_GS", REG_DWORD, &one, 4); CHECK(real->Get(L"", 2) == Switch::On);
    RegSetKeyValueW(HKEY_LOCAL_MACHINE, globalKey, L"PAN_GS", REG_SZ, L"cs", 6); CHECK(real->Get(L"", 2) == Switch::Other);
    RegSetKeyValueW(HKEY_LOCAL_MACHINE, globalKey, L"PAN_GS", REG_SZ, L"a long value of another program", 64); CHECK(real->Get(L"", 2) == Switch::Other);
    CHECK(run(L"--graphics-set \"|PAN_GS=-\" \"|D3D10UMD_FL11=+\"") == 0 && real->Get(L"", 2) == Switch::Unset && real->Get(L"", 1) == Switch::Unset);
    CHECK(run(L"--graphics-set \"never.exe|PAN_GS=-\"") == 0);
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\VitaMali");

    // help: each page's topic
    ShowPage(Overview); ShowPage(Help); CHECK(ListBox_GetCurSel(g_topics) == 1);
    ShowPage(GraphicsPage); SendMessageW(g_window, WM_HELP, 0, 0); CHECK(g_page == Help && ListBox_GetCurSel(g_topics) == 6);
    ShowTopic(9); ShowPage(Help); CHECK(ListBox_GetCurSel(g_topics) == 9);
    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
#endif
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR commandLine, int show)
{
    g_instance = instance;
    g_simulated = wcsstr(commandLine, L"--simulate") != nullptr;
    if (const int code = GraphicsCommand(GetCommandLineW()); code >= 0) return code;
    if (const wchar_t *profiles = wcsstr(commandLine, L"--profiles-o")) return CreateWindowsHardware()->Profiles(profiles[12] == L'n') ? 0 : 1;
    const bool backup = wcsstr(commandLine, L"--backup") != nullptr;
    g_elevated = g_simulated || EmmcElevated();
#ifndef PREVIEW
    const wchar_t *const single = g_simulated ? L"Local\\RkControlSimulated" : L"Local\\RkControl";
    for (int i = 0;; i++) {
        g_single = CreateMutexW(nullptr, FALSE, single);
        if (GetLastError() != ERROR_ALREADY_EXISTS || !backup || i == 50) break;
        CloseHandle(g_single);    // the window that started this one is closing
        Sleep(100);
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND other = FindWindowW(L"RkControlWindow", nullptr)) {
            if (IsIconic(other)) ShowWindow(other, SW_RESTORE);
            SetForegroundWindow(other);
        }
        return 0;
    }
#endif
    DWORD value = 0, size = sizeof value;
    if (RegGetValueW(HKEY_CURRENT_USER, kKey, L"Celsius", RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS) g_useCelsius = value != 0;
    g_hardware = g_simulated ? CreateSimulatedHardware(!wcsstr(commandLine, L" old"), !wcsstr(commandLine, L" slownpu"), wcsstr(commandLine, L" fan") != nullptr) : CreateWindowsHardware();
    g_graphics = g_simulated ? CreateSimulatedGraphics(wcsstr(commandLine, L" fellback") != nullptr) : CreateWindowsGraphics();
    g_pageBrush = CreateSolidBrush(kPage), g_cardBrush = CreateSolidBrush(kCard);
    const INITCOMMONCONTROLSEX controls = { sizeof controls, ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&controls);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    WNDCLASSEXW type = { sizeof type };
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    type.lpfnWndProc = WindowProc;
    type.lpszClassName = L"RkControlWindow";
    RegisterClassExW(&type);
    HWND window = CreateWindowExW(0, type.lpszClassName, kTitle, (WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX)) | WS_CLIPCHILDREN,
                                  CW_USEDEFAULT, CW_USEDEFAULT, 400, 300, nullptr, nullptr, instance, nullptr);
    if (!window) return 1;
    Fit(window, GetDpiForWindow(window), true);
    ShowPage(backup && g_emmc.present ? BackupPage : Overview);
#ifdef PREVIEW
    if (const wchar_t *folder = wcsstr(commandLine, L"--emmctest ")) return BackupTest(folder + 11);
    if (wcsstr(commandLine, L"--test")) return SelfTest();
    if (const wchar_t *args = wcsstr(commandLine, L"--render ")) {
        wchar_t path[MAX_PATH];
        int page = 0;
        double scale = 1;
        swscanf_s(args + 9, L"%ls %d %lf", path, (unsigned)ARRAYSIZE(path), &page, &scale);
        ShowPage((Page)(page % 10));
        if (page >= 100) ShowTopic(page / 100 - 1);
        if (page == 10 + GraphicsPage) {    // a program with a change waiting
            ComboBox_SetCurSel(g_program, 2);
            GraphicsCommanded(IdProgram);
            ComboBox_SetCurSel(g_switch[2], 2);
            GraphicsCommanded(IdSwitch + 2);
        }
        if (page == 10 + BackupPage || page == 20 + BackupPage) {    // asking; restoring
            g_asking = page < 20, g_waiting = !g_asking, g_installing = page < 20 && wcsstr(commandLine, L" install");
            if (g_installing) g_job.info.image = TRUE;
            g_job.kind = EMMC_RESTORE, g_job.phase = EMMC_WRITING, g_job.total = 31268536320, g_job.done = g_job.total / 3, g_job.phaseStart = (LONG64)GetTickCount64() - 120000;
            g_job.info = { 31268536320, {}, L"Indiedroid Nova", L"BJTD4R", L"2027-01-15 20:10", FALSE, FALSE, FALSE, g_installing };
            wcscpy_s(g_job.file, L"D:\\Indiedroid-Nova-eMMC-2027-01-15.img.gz"), wcscpy_s(g_job.savedFile, g_job.file), wcscpy_s(g_job.savedDate, L"2027-01-15 20:10");
            g_job.savedAsked = true, g_job.saved = wcsstr(commandLine, L" old") ? EMMC_SAVED_OLD : EMMC_SAVED_CURRENT, g_job.rest = wcsstr(commandLine, L" old") ? 30ull << 30 : 0;
            ShowBackup();
        }
        g_hardware->Sample(&g_sampled);
        TakeSample();
        if (wcsstr(commandLine, L" high")) {
            Set(RKCLOCK_HIGH_NPU, 0, 0, 0, 1000);
            g_hardware->Sample(&g_sampled);
            TakeSample();
        }
        return Render(path, scale);
    }
#endif
    ShowWindow(window, show);
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE sampler = CreateThread(nullptr, 0, Sampler, nullptr, 0, nullptr);
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0)
        if (!IsDialogMessageW(window, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    SetEvent(g_stop);
    if (sampler) WaitForSingleObject(sampler, 3000);
    return (int)message.wParam;
}
