// SPDX-License-Identifier: GPL-2.0-only
//
// d3d11game.c: Direct3D 10 and 11 through DXVK for one 32-bit or x64 game, by
// DXVK's files beside its exe. exe is a full path, as the drivers' Seen list has it.
#pragma once

#include <windows.h>

enum {
    D3D11_OFF,
    D3D11_ON,
    D3D11_ON_LATER,        // wanted, but not (all) in place: the next check tries again
    D3D11_OFF_LATER,       // not wanted, but the game has the files open
    D3D11_FOREIGN,         // the game's folder has such a file of its own
    D3D11_NO_FILES,        // VitaControl's copy of DXVK is missing
    D3D11_NO_FOLDER,       // no such folder now, or not one to write to
};

// Which set of DXVK's files fits the exe: 1 32-bit, 2 x64 (ARM64EC files), 0 none
// (native ARM64, or not a program).
int D3d11GameKind(const wchar_t *exe);
int D3d11GameState(const wchar_t *exe);
BOOL D3d11GameWanted(const wchar_t *exe);
// FALSE when the change is not, or not yet, in place (see the state).
BOOL D3d11GameSet(const wchar_t *exe, BOOL on);
// Makes every folder match what is wanted. TRUE when all do.
BOOL D3d11GameRepair(void);
// Turns it off for every game.
BOOL D3d11GameClearAll(void);
// For d3d11test: another registry key, and another folder with DXVK's 32-bit
// files (the x64 ones are in the folder of that name with "64" added).
void D3d11GameTestRoot(HKEY hive, const wchar_t *key, const wchar_t *source);

#ifdef D3D12_GAMES
// For D3d12Games.exe, which decides by folder (buffers of 1024 characters).
BOOL D3d11GameFolder(const wchar_t *exe, wchar_t *folder);   // the name its record has
BOOL D3d11GameRecord(DWORD index, wchar_t *folder);          // FALSE after the last
void D3d11GameForget(const wchar_t *folder);                 // the record of a folder that is gone
// Windows' scan of new files goes on in the background and ends with the program: waits for it, at most so long.
void D3d11GameWarmWait(DWORD seconds);
#endif
