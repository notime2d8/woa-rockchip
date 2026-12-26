// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, Notime2d8
// The graphics drivers' switches. The drivers read them when a program starts:
//   HKLM\SOFTWARE\VitaMali\Graphics\Global       name = value, every program
//   HKLM\SOFTWARE\VitaMali\Graphics\Apps\<exe>   the same for one; an empty
//                                                value is the driver's default
// What is there goes into the environment of every program that draws, those of
// an administrator too, so only an administrator may write it: a second copy of
// this program does, after Windows has asked, and takes nothing but this list.
#pragma once
#include <windows.h>

// everywhere: not for one program. user: the user's own setting, which needs no administrator.
struct GraphicsOption { const wchar_t *name, *label, *detail; bool everywhere, user; };
// All are on by default, and each has a way to go wrong in some program.
constexpr GraphicsOption kGraphics[] = {
    { L"MALIKM_DXGI_PRESENT", L"Fast frames", L"Vulkan, OpenGL. Off if the window stays black." },
    { L"D3D10UMD_FL11", L"Direct3D 11.0", L"Off if a program crashes or looks wrong with it." },
    { L"PAN_GS", L"Geometry shaders", L"Off if a program is very slow with them." },
    { L"PANVK_MEDIUMP", L"16-bit shader math", L"Vulkan. Off if you see color bands or blocks." },
    { L"PAN_USE_KRAID", L"New shader compiler", L"Vulkan. Off if a game draws wrongly." },
    // Not a driver switch: D3d12Games.exe (tools/rkcontrol/d3d12) puts vkd3d-proton beside the games.
    { L"D3D12", L"Direct3D 12 games", L"Off: such a game uses its Direct3D 11 again, if it has it.", false, true },
    // Not a driver switch: DxvkSwap.exe (tools/vitacontrol/d3dswap.c) puts DXVK or Windows' own files into SysWOW64.
    { L"DXVK", L"DXVK for Direct3D 8 and 9", L"32-bit games. Off puts Windows' own files back.", true },
};
constexpr int kGraphicsCount = ARRAYSIZE(kGraphics);

enum class Switch { Unset, On, Off, Other };    // Unset: as for all programs; for all programs, the default
struct GraphicsChange { wchar_t program[MAX_PATH]; int option; Switch value; wchar_t path[MAX_PATH]; };    // program empty: all; path: if known
// Direct3D 12 only: Later: saved, but a game runs or many are to be looked through; NoFiles: saved, but not allowed to put the files there.
enum class Applied { Yes, Refused, Failed, Later, NoFiles };

// The WDDM version Windows runs the graphics driver at. The RK3588's default is 2.4; after starts without a picture
// the driver stays at 2.0 until it is told to try again.
enum class Wddm { Normal, Lower, Restart };    // Restart: 2.4 is tried again at the next one

struct Graphics {
    virtual ~Graphics() = default;
    virtual int Programs(wchar_t (*names)[MAX_PATH], int most) = 0;    // that have drawn or have a setting
    virtual Switch Get(const wchar_t *program, int option) = 0;
    virtual Applied Apply(HWND window, const GraphicsChange *changes, int count) = 0;
    virtual bool Driver() = 0;    // this GPU's driver is here
    virtual Wddm Version(unsigned *wddm) = 0;    // 0x2400 is 2.4, 0: unknown
    virtual Applied RetryWddm(HWND window) = 0;
    virtual bool Has(int option) = 0;    // what the switch is for is installed
};

Graphics *CreateWindowsGraphics();
Graphics *CreateSimulatedGraphics(bool fellBack);
bool ProgramName(const wchar_t *name);                  // a file name ending in .exe
int GraphicsCommand(const wchar_t *commandLine);        // the second copy: its exit code, -1: not for it
bool GraphicsCommandLine(const GraphicsChange *changes, int count, wchar_t *text, size_t size);
