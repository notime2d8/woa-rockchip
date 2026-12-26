// SPDX-License-Identifier: GPL-2.0-only
//
// d3d11test: checks d3d11game.c in a scratch folder and a scratch key under
// HKCU; no real game or setting is touched.
//
//   d3d11test.exe <empty folder>
//
// Exit code 0 when every check passed.
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
#include "d3d11game.h"

#include <stdio.h>
#include <wchar.h>

#define KEY L"Software\\VitaControlD3d11Test"
static int Passed, Failed;
static wchar_t Root[MAX_PATH];
static const wchar_t *const Names[] = {L"d3d11.dll", L"dxgi.dll", L"d3d10core.dll"};

static void Check(BOOL ok, const char *what)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    if (ok) ++Passed; else ++Failed;
}

static const wchar_t *P(const wchar_t *folder, const wchar_t *name)
{
    static wchar_t path[4][600];
    static int n;
    n = (n + 1) % 4;
    swprintf_s(path[n], 600, L"%s\\%s\\%s", Root, folder, name);
    return path[n];
}

static void Write(const wchar_t *path, const char *text)
{
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD wrote;
    WriteFile(file, text, (DWORD)strlen(text), &wrote, NULL);
    CloseHandle(file);
}

static BOOL Is(const wchar_t *path, const char *text)
{
    char data[64] = {0};
    DWORD got = 0;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                              OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return text == NULL && GetLastError() == ERROR_FILE_NOT_FOUND;
    }
    ReadFile(file, data, sizeof(data) - 1, &got, NULL);
    CloseHandle(file);
    return text != NULL && strcmp(data, text) == 0;
}

static BOOL All(const wchar_t *folder, const char *a, const char *b, const char *c)
{
    return Is(P(folder, Names[0]), a) && Is(P(folder, Names[1]), b) && Is(P(folder, Names[2]), c);
}

static DWORD Records(void)
{
    HKEY key;
    DWORD count = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, KEY, 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        RegQueryInfoKeyW(key, NULL, NULL, NULL, NULL, NULL, NULL, &count, NULL, NULL, NULL, NULL);
        RegCloseKey(key);
    }
    return count;
}

static void Dir(const wchar_t *name)
{
    CreateDirectoryW(P(name, L"."), NULL);
}

static void Ship(const char *a, const char *b, const char *c)
{
    Write(P(L"dxvk", Names[0]), a);
    Write(P(L"dxvk", Names[1]), b);
    Write(P(L"dxvk", Names[2]), c);
}

static void Ship64(const char *a, const char *b, const char *c)
{
    Write(P(L"dxvk64", Names[0]), a);
    Write(P(L"dxvk64", Names[1]), b);
    Write(P(L"dxvk64", Names[2]), c);
}

// The start of a program file for this machine type; the kind is read from it.
static void Exe(const wchar_t *path, WORD machine)
{
    BYTE image[0x48] = {'M', 'Z'};
    image[0x3C] = 0x40;
    image[0x40] = 'P';
    image[0x41] = 'E';
    image[0x44] = (BYTE)machine;
    image[0x45] = (BYTE)(machine >> 8);
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD wrote;
    WriteFile(file, image, sizeof(image), &wrote, NULL);
    CloseHandle(file);
}

int wmain(int argc, wchar_t **argv)
{
    if (argc != 2 || !GetFullPathNameW(argv[1], 200, Root, NULL)) {
        printf("d3d11test.exe <empty folder>\n");
        return 2;
    }
    static wchar_t source[MAX_PATH], game[600], other[600], second[600], windows[MAX_PATH + 16];
    static wchar_t big[600], tool64[600], arm[600], none[600];
    swprintf_s(source, MAX_PATH, L"%s\\dxvk", Root);
    wcscpy_s(game, 600, P(L"game one", L"Game.exe"));
    wcscpy_s(other, 600, P(L"game one", L"launcher.exe"));
    wcscpy_s(second, 600, P(L"second", L"Two.exe"));
    GetWindowsDirectoryW(windows, MAX_PATH);
    wcscat_s(windows, MAX_PATH + 16, L"\\notepad.exe");
    CreateDirectoryW(Root, NULL);
    Dir(L"dxvk");
    Dir(L"game one");
    Dir(L"second");
    Dir(L"dxvk64");
    Dir(L"game64");
    Dir(L"arm");
    wcscpy_s(big, 600, P(L"game64", L"Big.exe"));
    wcscpy_s(tool64, 600, P(L"game one", L"tool64.exe"));
    wcscpy_s(arm, 600, P(L"arm", L"Arm.exe"));
    wcscpy_s(none, 600, P(L"game64", L"none.exe"));
    Exe(game, IMAGE_FILE_MACHINE_I386);
    Exe(other, IMAGE_FILE_MACHINE_I386);
    Exe(second, IMAGE_FILE_MACHINE_I386);
    Exe(big, IMAGE_FILE_MACHINE_AMD64);
    Exe(tool64, IMAGE_FILE_MACHINE_AMD64);
    Exe(arm, IMAGE_FILE_MACHINE_ARM64);
    RegDeleteTreeW(HKEY_CURRENT_USER, KEY);
    D3d11GameTestRoot(HKEY_CURRENT_USER, KEY, source);

    Check(D3d11GameState(game) == D3D11_NO_FILES, "no DXVK shipped: the state says so");
    Check(!D3d11GameSet(game, TRUE) && Records() == 0 && All(L"game one", NULL, NULL, NULL), "and it cannot be turned on");
    Ship("A1", "B1", "C1");
    Check(D3d11GameState(game) == D3D11_OFF && !D3d11GameWanted(game), "off at first");
    Check(D3d11GameRepair() && D3d11GameSet(game, FALSE) && Records() == 0, "off and checked: nothing is noted");

    Check(D3d11GameSet(game, TRUE) && All(L"game one", "A1", "B1", "C1"), "on: the three files are there");
    Check(D3d11GameState(game) == D3D11_ON && D3d11GameWanted(game), "and the state is on");
    Check(D3d11GameState(other) == D3D11_ON, "on for another program in the folder");
    Check(D3d11GameState(second) == D3D11_OFF, "off for a game elsewhere");
    Check(D3d11GameSet(game, TRUE) && D3d11GameRepair() && D3d11GameState(game) == D3D11_ON, "on again and checked: no change");

    DeleteFileW(P(L"game one", Names[1]));
    Check(D3d11GameState(game) == D3D11_ON_LATER, "a file went missing: noticed");
    Check(D3d11GameRepair() && All(L"game one", "A1", "B1", "C1") && D3d11GameState(game) == D3D11_ON, "and put back");

    Ship("A2 is longer", "B1", "C2");
    Check(D3d11GameRepair() && All(L"game one", "A2 is longer", "B1", "C2") && D3d11GameState(game) == D3D11_ON,
          "a newer DXVK replaces the old one");

    // A running game: its DLLs refuse to be opened for writing or deleting.
    HANDLE used = CreateFileW(P(L"game one", Names[1]), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    Ship("A3", "B3", "C3");
    Check(!D3d11GameRepair() && All(L"game one", "A2 is longer", "B1", "C2"), "a new DXVK while the game runs: waits, all three stay");
    Check(!D3d11GameSet(game, FALSE) && All(L"game one", "A2 is longer", "B1", "C2"), "off while the game runs: all three stay");
    Check(D3d11GameState(game) == D3D11_OFF_LATER && !D3d11GameWanted(game), "and the state says it waits");
    CloseHandle(used);
    Check(D3d11GameRepair() && All(L"game one", NULL, NULL, NULL) && Records() == 0, "the game closed: gone at the next check");
    Check(D3d11GameState(game) == D3D11_OFF, "and the state is off");

    // The same with an image that is really loaded: this program (Wine would
    // swap a copy of one of its own DLLs for its built-in d3d11.dll).
    wchar_t dll[MAX_PATH];
    GetModuleFileNameW(NULL, dll, MAX_PATH);
    CopyFileW(dll, P(L"dxvk", Names[0]), FALSE);
    Check(D3d11GameSet(game, TRUE), "a real DLL is put in place");
    HMODULE loaded = LoadLibraryExW(P(L"game one", Names[0]), NULL, DONT_RESOLVE_DLL_REFERENCES);
    Check(loaded != NULL && !D3d11GameSet(game, FALSE) && D3d11GameState(game) == D3D11_OFF_LATER &&
          Is(P(L"game one", Names[1]), "B3"), "loaded by a program: off waits, all three stay");
    if (loaded) {
        FreeLibrary(loaded);
    }
    Check(D3d11GameRepair() && All(L"game one", NULL, NULL, NULL), "unloaded: gone at the next check");
    Ship("A3", "B3", "C3");

    // The game's or the user's own files.
    Write(P(L"game one", Names[1]), "ReShade");
    Check(D3d11GameState(game) == D3D11_FOREIGN && !D3d11GameSet(game, TRUE), "the game has its own dxgi.dll: refused");
    Check(All(L"game one", NULL, "ReShade", NULL) && Records() == 0, "and nothing was written");
    DeleteFileW(P(L"game one", Names[1]));
    D3d11GameSet(game, TRUE);
    Write(P(L"game one", Names[1]), "ReShade");
    Check(!D3d11GameRepair() && Is(P(L"game one", Names[1]), "ReShade"), "dxgi.dll replaced later: the check leaves it");
    Check(D3d11GameState(game) == D3D11_FOREIGN && D3d11GameWanted(game), "and the state says so");
    Check(D3d11GameSet(game, FALSE) && All(L"game one", NULL, "ReShade", NULL) && Records() == 0, "off takes away only ours");
    Write(P(L"game one", Names[1]), "B9");   // as long as ours
    DeleteFileW(P(L"game one", Names[1]));
    D3d11GameSet(game, TRUE);
    Write(P(L"game one", Names[1]), "B9");
    Check(D3d11GameSet(game, FALSE) && Is(P(L"game one", Names[1]), "B9"), "one of the same size is not ours either");
    Write(P(L"game one", Names[1]), "");
    Check(D3d11GameState(game) == D3D11_FOREIGN, "nor is an empty one");
    DeleteFileW(P(L"game one", Names[1]));

    // Left by a power cut between the write and the rename.
    Write(P(L"game one", L"d3d11.dll.vitacontrol-new"), "half");
    Check(D3d11GameSet(game, TRUE) && All(L"game one", "A3", "B3", "C3") && Is(P(L"game one", L"d3d11.dll.vitacontrol-new"), NULL),
          "a leftover of a power cut is cleared");

    Check(D3d11GameSet(second, TRUE) && Records() == 2, "on for two games");
    Check(D3d11GameClearAll() && Records() == 0 && All(L"game one", NULL, NULL, NULL) && All(L"second", NULL, NULL, NULL),
          "off for all");

    // An x64 game takes the other set; a native ARM64 program takes none.
    Check(D3d11GameKind(game) == 1 && D3d11GameKind(big) == 2 && D3d11GameKind(arm) == 0 && D3d11GameKind(none) == 0,
          "the kind of a program is read from its file");
    Check(D3d11GameState(big) == D3D11_NO_FILES && !D3d11GameSet(big, TRUE) && Records() == 0,
          "no x64 DXVK shipped: it cannot be turned on for an x64 game");
    Ship64("X1", "Y1", "Z1");
    Check(D3d11GameSet(big, TRUE) && All(L"game64", "X1", "Y1", "Z1") && D3d11GameState(big) == D3D11_ON &&
          D3d11GameWanted(big), "an x64 game gets the x64 files");
    Check(D3d11GameSet(game, TRUE) && All(L"game one", "A3", "B3", "C3"), "a 32-bit game still gets the 32-bit ones");
    Check(D3d11GameState(tool64) == D3D11_FOREIGN && !D3d11GameWanted(tool64) && !D3d11GameSet(tool64, TRUE) &&
          All(L"game one", "A3", "B3", "C3"), "an x64 program beside a 32-bit game: not switched");
    Ship64("X2 is longer", "Y1", "Z2");
    Check(D3d11GameRepair() && All(L"game64", "X2 is longer", "Y1", "Z2") && All(L"game one", "A3", "B3", "C3"),
          "a newer x64 DXVK replaces only the x64 one");
    Check(D3d11GameSet(big, FALSE) && All(L"game64", NULL, NULL, NULL) && D3d11GameSet(big, TRUE) &&
          All(L"game64", "X2 is longer", "Y1", "Z2"), "off and on again for the x64 game");
    Check(!D3d11GameSet(arm, TRUE) && Records() == 2 && All(L"arm", NULL, NULL, NULL), "never for a native ARM64 program");
    Check(D3d11GameClearAll() && Records() == 0 && All(L"game64", NULL, NULL, NULL) && All(L"game one", NULL, NULL, NULL),
          "off for all, both kinds");
    // A memory card taken out.
    D3d11GameSet(second, TRUE);
    MoveFileW(P(L"second", L"."), P(L"away", L"."));
    wchar_t from[600], to[600];
    swprintf_s(from, 600, L"%s\\second", Root);
    swprintf_s(to, 600, L"%s\\away", Root);
    MoveFileW(from, to);
    Check(D3d11GameState(second) == D3D11_NO_FOLDER && !D3d11GameRepair() && Records() == 1, "the folder is gone: kept in mind");
    MoveFileW(to, from);
    Check(D3d11GameRepair() && D3d11GameState(second) == D3D11_ON, "and right again when it is back");
    D3d11GameClearAll();

    Check(D3d11GameState(windows) == D3D11_NO_FOLDER && !D3d11GameSet(windows, TRUE), "never in the Windows folder");
    Check(D3d11GameState(L"Game.exe") == D3D11_NO_FOLDER && D3d11GameState(L"") == D3D11_NO_FOLDER, "a path without a folder is refused");

    // A link in place of one of the files (needs the right to make links).
    Write(P(L"second", L"target.txt"), "keep");
    // Wine's says it made one and has not.
    if (CreateSymbolicLinkW(P(L"second", Names[0]), P(L"second", L"target.txt"), 2) &&
        GetFileAttributesW(P(L"second", Names[0])) != INVALID_FILE_ATTRIBUTES) {
        Check(D3d11GameState(second) == D3D11_FOREIGN && !D3d11GameSet(second, TRUE) && Is(P(L"second", L"target.txt"), "keep"),
              "a link is not followed");
    } else {
        printf("SKIP  a link is not followed (cannot make one here: %lu)\n", GetLastError());
    }
    RegDeleteTreeW(HKEY_CURRENT_USER, KEY);
    printf("%d passed, %d failed\n", Passed, Failed);
    return Failed != 0;
}
