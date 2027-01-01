// SPDX-License-Identifier: GPL-2.0-only
// d3d12games.c: finds Direct3D 12 games and gives them vkd3d-proton.
#pragma once
#include <windows.h>

typedef enum { D3D12_DEFAULT, D3D12_ON, D3D12_OFF } D3d12Choice;

// program: an exe's file name, or NULL for all programs (default = on). path: where
// it is, for a program outside the known game folders, or NULL.
BOOL D3d12GamesSet(const wchar_t *program, D3d12Choice choice, const wchar_t *path);

typedef enum {
    D3D12_QUICK = 1,      // nothing to do if no game folder has changed since the last scan
    D3D12_ASK = 2,        // a program turned on or off by hand may need an administrator
} D3d12Flags;

typedef struct {
    BOOL same;            // the quick look saw no change
    int found, read;      // games, and those looked through now
    int on, own, cheat;   // folders with our files, with files of their own; games with anti-cheat
    int denied, later;    // folders the user may not write to, folders to do later
    BOOL refused;         // the administrator's permission was not given
} D3d12Result;

// Makes every game folder match the settings, with the rights this program has.
// seconds: when to leave games that were never looked through for later, 0: never.
void D3d12GamesScan(int seconds, int flags, D3d12Result *result);

// The part an administrator does: one program, chosen by hand.
BOOL D3d12GamesAdmin(const wchar_t *exe, BOOL on);

// For d3d12test: other places than the real ones. NULL: none of that kind.
typedef struct {
    HKEY hive;
    const wchar_t *key, *machineKey, *source, *steam, *epic, *games;
    const wchar_t *locked;                          // a folder the user may not write to
    int (*elevate)(const wchar_t *exe, BOOL on);    // 0: done, 5: refused
} D3d12Places;
void D3d12GamesTest(const D3d12Places *places);
