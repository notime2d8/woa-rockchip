// SPDX-License-Identifier: GPL-2.0-only
//
// d3d12test: checks d3d12games.c on made-up games in a scratch folder and under a
// scratch key in HKCU; no real game or setting is touched.
//
//   d3d12test.exe <empty folder>
//
// Exit code 0 when every check passed.
#include "d3d12games.h"
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define KEY L"Software\\D3d12GamesTest"
#define MACHINE L"Software\\D3d12GamesTestMachine"
static int Passed, Failed, Asked, Refuse;
static wchar_t Root[MAX_PATH];
static D3d12Result Last;
static const wchar_t *const Names[] = {L"d3d12.dll", L"d3d12core.dll", L"d3d11.dll", L"dxgi.dll", L"d3d10core.dll"};

static void Check(BOOL ok, const char *what)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    if (ok) ++Passed; else ++Failed;
}

static const wchar_t *P(const wchar_t *path)
{
    static wchar_t out[8][600];
    static int n;
    n = (n + 1) % 8;
    swprintf_s(out[n], 600, L"%s\\%s", Root, path);
    return out[n];
}

// With the folders before it.
static void Write(const wchar_t *path, const void *data, DWORD size)
{
    wchar_t full[600];
    DWORD wrote;
    wcscpy_s(full, 600, P(path));
    for (wchar_t *c = full + wcslen(Root) + 1; *c; ++c) {
        if (*c == L'\\') {
            *c = 0;
            CreateDirectoryW(full, NULL);
            *c = L'\\';
        }
    }
    HANDLE file = CreateFileW(full, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    WriteFile(file, data, size, &wrote, NULL);
    CloseHandle(file);
}

static void Say(const wchar_t *path, const char *text)
{
    Write(path, text, (DWORD)strlen(text));
}

enum { X86 = IMAGE_FILE_MACHINE_I386, X64 = IMAGE_FILE_MACHINE_AMD64, ARM = IMAGE_FILE_MACHINE_ARM64 };

// A program or DLL that imports kernel32.dll and, if given, another one, with text in it.
static void Pe(const wchar_t *path, WORD machine, const char *import, const void *text, DWORD textSize)
{
    static BYTE image[4096];
    ZeroMemory(image, sizeof(image));
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)image;
    dos->e_magic = IMAGE_DOS_SIGNATURE;
    dos->e_lfanew = 0x40;
    IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(image + 0x40);
    IMAGE_NT_HEADERS32 *nt32 = (IMAGE_NT_HEADERS32 *)nt;
    const BOOL is32 = machine == X86;
    nt->Signature = IMAGE_NT_SIGNATURE;
    nt->FileHeader.Machine = machine;
    nt->FileHeader.NumberOfSections = 1;
    nt->FileHeader.SizeOfOptionalHeader = is32 ? sizeof(nt32->OptionalHeader) : sizeof(nt->OptionalHeader);
    nt->OptionalHeader.Magic = is32 ? IMAGE_NT_OPTIONAL_HDR32_MAGIC : IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    (is32 ? nt32->OptionalHeader.DataDirectory : nt->OptionalHeader.DataDirectory)[1].VirtualAddress = 0x2000;
    IMAGE_SECTION_HEADER *section = (IMAGE_SECTION_HEADER *)((BYTE *)&nt->OptionalHeader + nt->FileHeader.SizeOfOptionalHeader);
    section->VirtualAddress = 0x2000;
    section->SizeOfRawData = 0xC00;
    section->PointerToRawData = 0x400;
    IMAGE_IMPORT_DESCRIPTOR *one = (IMAGE_IMPORT_DESCRIPTOR *)(image + 0x400);
    one[0].Name = 0x2100;
    strcpy_s((char *)image + 0x500, 32, "KERNEL32.dll");
    if (import) {
        one[1].Name = 0x2140;
        strcpy_s((char *)image + 0x540, 32, import);
    }
    if (text) {
        memcpy(image + 0x600, text, textSize);
    }
    Write(path, image, sizeof(image));
}
static const char Name8[] = "x d3d12.dll";
static const wchar_t Name16[] = L"D3D12.DLL";

static BOOL Is(const wchar_t *path, const char *text)
{
    char data[64] = {0};
    DWORD got = 0;
    HANDLE file = CreateFileW(P(path), GENERIC_READ, 7, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return text == NULL;
    }
    ReadFile(file, data, sizeof(data) - 1, &got, NULL);
    CloseHandle(file);
    return text != NULL && strcmp(data, text) == 0;
}

// Whether folder has the five files, each "<kind><version> <name>", or none (kind NULL).
static const char *Version = "1";
static BOOL Has(const wchar_t *folder, const char *kind)
{
    for (int i = 0; i < 5; ++i) {
        wchar_t path[300];
        char text[64];
        swprintf_s(path, 300, L"%s\\%s", folder, Names[i]);
        sprintf_s(text, 64, "%s%s %ls", kind ? kind : "", Version, Names[i]);
        if (!Is(path, kind ? text : NULL)) {
            return FALSE;
        }
    }
    return TRUE;
}

static void Ship(const char *version)
{
    Version = version;
    for (int k = 0; k < 2; ++k) {
        for (int i = 0; i < 5; ++i) {
            wchar_t path[300];
            char text[64];
            swprintf_s(path, 300, L"files\\%s\\%s", k ? L"x64" : L"x86", Names[i]);
            sprintf_s(text, 64, "%s%s %ls", k ? "x64-" : "x86-", version, Names[i]);
            Say(path, text);
        }
    }
}

static void Manifest(int id, const char *dir, int state, int build)
{
    char text[400];
    wchar_t path[100];
    sprintf_s(text, 400, "\"AppState\"\n{\n\t\"appid\"\t\t\"%d\"\n\t\"name\"\t\t\"A \\\"game\\\"\"\n\t\"StateFlags\"\t\t\"%d\"\n\t\"installdir\"\t\t\"%s\"\n"
              "\t\"SizeOnDisk\"\t\t\"1\"\n\t\"buildid\"\t\t\"%d\"\n}\n", id, state, dir, build);
    swprintf_s(path, 100, L"Library\\steamapps\\appmanifest_%d.acf", id);
    Say(path, text);
}

static double Took;     // milliseconds

static void Scan(int flags)
{
    LARGE_INTEGER a, b, f;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    D3d12GamesScan(0, flags, &Last);
    QueryPerformanceCounter(&b);
    Took = (double)(b.QuadPart - a.QuadPart) * 1000 / (double)f.QuadPart;
}

static int Permission(const wchar_t *exe, BOOL on)
{
    ++Asked;
    return Refuse ? 5 : D3d12GamesAdmin(exe, on) ? 0 : 1;
}

// Every name, size and time below the root, and both keys: to see that nothing was written.
static ULONGLONG Sum(const wchar_t *folder, ULONGLONG h)
{
    wchar_t path[600];
    WIN32_FIND_DATAW item;
    swprintf_s(path, 600, L"%s\\*", folder);
    HANDLE find = FindFirstFileW(path, &item);
    if (find == INVALID_HANDLE_VALUE) {
        return h;
    }
    do {
        if (item.cFileName[0] == L'.') {
            continue;
        }
        for (const wchar_t *c = item.cFileName; *c; ++c) {
            h = h * 31 + *c;
        }
        h = h * 31 + item.nFileSizeLow;
        h = h * 31 + item.ftLastWriteTime.dwLowDateTime;
        if (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            swprintf_s(path, 600, L"%s\\%s", folder, item.cFileName);
            h = Sum(path, h);
        }
    } while (FindNextFileW(find, &item));
    FindClose(find);
    return h;
}

static ULONGLONG SumKey(HKEY root, const wchar_t *name, ULONGLONG h)
{
    HKEY key;
    static BYTE data[65536];
    wchar_t text[1024];
    if (RegOpenKeyExW(root, name, 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return h;
    }
    FILETIME time;
    RegQueryInfoKeyW(key, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &time);
    h = h * 31 + time.dwLowDateTime;
    for (DWORD i = 0, n = 1024, size = sizeof(data); RegEnumValueW(key, i, text, &n, NULL, NULL, data, &size) == ERROR_SUCCESS;
         ++i, n = 1024, size = sizeof(data)) {
        for (DWORD k = 0; k < size; ++k) {
            h = h * 31 + data[k];
        }
    }
    for (DWORD i = 0, n = 1024; RegEnumKeyExW(key, i, text, &n, NULL, NULL, NULL, NULL) == ERROR_SUCCESS; ++i, n = 1024) {
        h = SumKey(key, text, h);
    }
    RegCloseKey(key);
    return h;
}

static ULONGLONG Everything(void)
{
    return SumKey(HKEY_CURRENT_USER, MACHINE, SumKey(HKEY_CURRENT_USER, KEY, Sum(Root, 1)));
}

#define S L"Library\\steamapps\\common\\"

int wmain(int argc, wchar_t **argv)
{
    if (argc != 2 || !GetFullPathNameW(argv[1], 200, Root, NULL)) {
        printf("d3d12test.exe <empty folder>\n");
        return 2;
    }
    static wchar_t source[600], steam[600], epic[600], games[600], locked[600];
    CreateDirectoryW(Root, NULL);
    wcscpy_s(source, 600, P(L"files\\x86"));
    wcscpy_s(steam, 600, P(L"Steam"));
    wcscpy_s(epic, 600, P(L"Epic"));
    wcscpy_s(games, 600, P(L"Games"));
    wcscpy_s(locked, 600, P(L"Games\\Locked"));
    const D3d12Places places = {HKEY_CURRENT_USER, KEY, MACHINE, source, steam, epic, games, locked, Permission};
    RegDeleteTreeW(HKEY_CURRENT_USER, KEY);
    RegDeleteTreeW(HKEY_CURRENT_USER, MACHINE);
    D3d12GamesTest(&places);

    // Steam: a second library, named in libraryfolders.vdf with double backslashes.
    char vdf[1200] = "\"libraryfolders\"\n{\n\t\"0\"\n\t{\n\t\t\"path\"\t\t\"";
    for (const wchar_t *c = P(L"Library"); *c; ++c) {
        char one[3] = {(char)*c, *c == L'\\' ? '\\' : 0, 0};
        strcat_s(vdf, sizeof(vdf), one);
    }
    strcat_s(vdf, sizeof(vdf), "\"\n\t\t\"label\"\t\t\"\"\n\t}\n}\n");
    Say(L"Steam\\steamapps\\libraryfolders.vdf", vdf);
    Pe(S L"Import\\bin\\game.exe", X64, "D3D12.dll", NULL, 0);             Manifest(1, "Import", 4, 1);
    Pe(S L"Import\\bin\\unins000.exe", X64, NULL, NULL, 0);
    Pe(S L"Import\\setup\\tool.exe", X64, NULL, NULL, 0);
    Pe(S L"Load\\game.exe", X86, NULL, Name16, sizeof(Name16));            Manifest(2, "Load", 4, 1);
    Pe(S L"Module\\game.exe", X64, NULL, NULL, 0);                         Manifest(3, "Module", 4, 1);
    Pe(S L"Module\\engine.dll", X64, NULL, Name8, sizeof(Name8));
    Pe(S L"Old\\game.exe", X64, "d3d11.dll", "d3d12_dll d3d12.txt", 20);   Manifest(4, "Old", 4, 1);
    Pe(S L"Old\\SDL3.dll", X64, NULL, Name8, sizeof(Name8));
    Pe(S L"Unity\\Fun.exe", X64, NULL, NULL, 0);                           Manifest(5, "Unity", 4, 1);
    Pe(S L"Unity\\UnityPlayer.dll", X64, NULL, Name8, sizeof(Name8));
    Pe(S L"Unity6\\Fun.exe", X64, NULL, NULL, 0);                          Manifest(6, "Unity6", 4, 1);
    Pe(S L"Unity6\\UnityPlayer.dll", X64, NULL, Name8, sizeof(Name8));
    Say(S L"Unity6\\D3D12\\D3D12Core.dll", "sdk");
    Pe(S L"Unreal4\\Fun\\Binaries\\Win64\\Fun-Win64-Shipping.exe", X64, NULL, Name8, sizeof(Name8));  Manifest(7, "Unreal4", 4, 1);
    Pe(S L"Unreal5\\Fun.exe", X64, NULL, NULL, 0);                         Manifest(8, "Unreal5", 4, 1);
    Pe(S L"Unreal5\\Fun\\Binaries\\Win64\\Fun-Win64-Shipping.exe", X64, NULL, Name8, sizeof(Name8));
    Say(S L"Unreal5\\Fun\\Binaries\\Win64\\D3D12\\x64\\D3D12Core.dll", "sdk");
    Pe(S L"UnrealImport\\Fun\\Binaries\\Win64\\Fun.exe", X64, "d3d12.dll", NULL, 0);  Manifest(9, "UnrealImport", 4, 1);
    Pe(S L"Cheat\\fair.exe", X64, "d3d12.dll", NULL, 0);                   Manifest(10, "Cheat", 4, 1);
    Say(S L"Cheat\\EasyAntiCheat\\Settings.json", "{}");
    Pe(S L"BattlEye\\deep\\game.exe", X64, "d3d12.dll", NULL, 0);          Manifest(11, "BattlEye", 4, 1);
    Pe(S L"BattlEye\\deep\\game_BE.exe", X64, NULL, NULL, 0);
    Pe(S L"Own\\game.exe", X64, "d3d12.dll", NULL, 0);                     Manifest(12, "Own", 4, 1);
    Say(S L"Own\\dxgi.dll", "ReShade");
    Pe(S L"Electron\\app.exe", X64, "d3d12.dll", NULL, 0);                 Manifest(13, "Electron", 4, 1);
    Say(S L"Electron\\v8_context_snapshot.bin", "v8");
    Pe(S L"Arm\\game.exe", ARM, "d3d12.dll", NULL, 0);                     Manifest(14, "Arm", 4, 1);
    Pe(S L"Updating\\game.exe", X64, "d3d12.dll", NULL, 0);                Manifest(15, "Updating", 1026, 1);
    Pe(L"Library\\outside\\game.exe", X64, "d3d12.dll", NULL, 0);          Manifest(16, "..\\\\..\\\\outside", 4, 1);
    // Epic and a "Games" folder.
    char item[1200] = "{\n\t\"FormatVersion\": 0,\n\t\"bIsIncompleteInstall\": false,\n\t\"InstallLocation\": \"";
    for (const wchar_t *c = P(L"Store\\Fun"); *c; ++c) {
        char one[3] = {(char)*c, *c == L'\\' ? '\\' : 0, 0};
        strcat_s(item, sizeof(item), one);
    }
    strcat_s(item, sizeof(item), "\"\n}\n");
    Say(L"Epic\\A1.item", item);
    Pe(L"Store\\Fun\\fun.exe", X64, "d3d12.dll", NULL, 0);
    Pe(L"Games\\Plain\\game.exe", X64, "d3d12.dll", NULL, 0);
    Pe(L"Games\\Locked\\game.exe", X64, "d3d12.dll", NULL, 0);
    Pe(L"Else\\tool\\tool.exe", X64, "d3d12.dll", NULL, 0);
    const ULONGLONG first = Sum(Root, 1);

    // Nothing shipped yet.
    Scan(0);
    Check(Last.on == 0 && Sum(Root, 1) == first, "no files shipped: nothing is put anywhere");
    Ship("1");
    Scan(0);
    Check(Has(S L"Import\\bin", "x64-"), "on by default: a game that imports d3d12.dll");
    Check(Has(S L"Load", "x86-"), "a 32-bit one that loads it by name, in 16-bit characters");
    Check(Has(S L"Module", "x64-"), "one whose own DLL has the name");
    Check(Has(S L"Old", NULL), "not a Direct3D 11 game with SDL3");
    Check(Has(S L"Unity", NULL) && Has(S L"Unity6", "x64-"), "Unity: only with a D3D12 folder");
    Check(Has(S L"Unreal4\\Fun\\Binaries\\Win64", NULL) && Has(S L"Unreal5\\Fun\\Binaries\\Win64", "x64-") && Has(S L"Unreal5", NULL) &&
          Has(S L"UnrealImport\\Fun\\Binaries\\Win64", "x64-"), "Unreal: only with that or a real import");
    Check(Has(S L"Import", NULL) && Has(S L"Import\\setup", NULL), "nothing in the game's other folders");
    Check(Has(S L"Cheat", NULL) && Has(S L"BattlEye\\deep", NULL) && Last.cheat == 2, "not with anti-cheat");
    Check(Is(S L"Own\\dxgi.dll", "ReShade") && Is(S L"Own\\d3d12.dll", NULL) && Last.own == 1, "not beside a dxgi.dll of the game's own");
    Check(Has(S L"Electron", NULL) && Has(S L"Arm", NULL), "not for a browser program or an ARM64 one");
    Check(Has(S L"Updating", NULL) && Has(L"Library\\outside", NULL), "not while Steam updates it, nor outside the library");
    Check(Has(L"Store\\Fun", "x64-") && Has(L"Games\\Plain", "x64-") && Has(L"Else\\tool", NULL), "Epic's and the Games folder's, nothing elsewhere");
    Check(Has(L"Games\\Locked", NULL) && Last.denied == 1 && !Asked, "a folder without permission is skipped, nobody is asked");
    Check(Last.later == 0, "the one being updated does not keep the task busy");
    Scan(D3D12_QUICK);
    Check(Last.same, "and the quick look has nothing to do until Steam has finished");

    Manifest(15, "Updating", 4, 2);
    Scan(D3D12_QUICK);
    Check(Has(S L"Updating", "x64-") && Last.read == 1 && Last.later == 0, "it is done when Steam has finished, and only it is read");
    ULONGLONG all = Everything();
    Scan(0);
    Check(!Last.same && Last.read == 0 && Everything() == all, "a second full scan writes nothing");
    printf("      %d games: a full scan without changes took %.1f ms", Last.found, Took);
    Scan(D3D12_QUICK);
    printf(", a quick look %.2f ms\n", Took);
    Check(Last.same && Everything() == all, "and the quick look sees no change and writes nothing");
    Manifest(17, "New", 4, 1);
    Pe(S L"New\\game.exe", X64, "d3d12.dll", NULL, 0);
    Scan(D3D12_QUICK);
    Check(!Last.same && Last.read == 1 && Has(S L"New", "x64-"), "a new game: seen by the quick look");

    // One program, both ways.
    D3d12GamesSet(L"game.exe", D3D12_OFF, NULL);
    Scan(D3D12_ASK);
    Check(Has(S L"Import\\bin", NULL) && Has(S L"New", NULL) && Has(S L"Unreal5\\Fun\\Binaries\\Win64", "x64-"), "off for one program: only its files go");
    D3d12GamesSet(L"game.exe", D3D12_DEFAULT, NULL);
    Scan(D3D12_ASK);
    Check(Has(S L"Import\\bin", "x64-") && Has(S L"New", "x64-"), "back to the default: on again");
    D3d12GamesSet(NULL, D3D12_OFF, NULL);
    Scan(0);
    Check(Has(S L"Import\\bin", NULL) && Has(S L"Load", NULL) && Has(L"Store\\Fun", NULL) && Has(S L"New", NULL), "off for all: none is left");
    Check(Is(S L"Own\\dxgi.dll", "ReShade"), "the game's own file is untouched");
    D3d12GamesSet(L"Fun-Win64-Shipping.exe", D3D12_ON, NULL);
    Scan(0);
    Check(Has(S L"Unreal4\\Fun\\Binaries\\Win64", "x64-") && Has(S L"Import\\bin", NULL), "on for one while off for all, also where it was not recognized");
    D3d12GamesSet(L"Fun-Win64-Shipping.exe", D3D12_DEFAULT, NULL);
    Scan(0);
    DeleteFileW(P(L"Library\\steamapps\\appmanifest_17.acf"));
    DeleteFileW(P(S L"New\\game.exe"));
    RemoveDirectoryW(P(S L"New"));
    Manifest(15, "Updating", 1026, 1);
    Check(Has(S L"Unreal4\\Fun\\Binaries\\Win64", NULL) && Has(S L"Unreal5\\Fun\\Binaries\\Win64", NULL) &&
          GetFileAttributesW(P(S L"Unreal5\\Fun\\Binaries\\Win64\\D3D12\\x64\\D3D12Core.dll")) != INVALID_FILE_ATTRIBUTES, "default again: gone, the game's own files stay");
    Manifest(15, "Updating", 4, 2);

    // Programs elsewhere, by their path.
    wchar_t tool[600];
    wcscpy_s(tool, 600, P(L"Else\\tool\\tool.exe"));
    Check(D3d12GamesSet(L"tool.exe", D3D12_ON, tool) && !D3d12GamesSet(L"other.exe", D3D12_ON, tool) && !D3d12GamesSet(L"tool.exe", D3D12_ON, L"\\\\pc\\share\\tool.exe") &&
          !D3d12GamesSet(L"a\\b.exe", D3D12_ON, NULL) && !D3d12GamesSet(L"a.dll", D3D12_ON, NULL), "names and paths are checked");
    Scan(D3D12_ASK);
    Check(Has(L"Else\\tool", "x64-"), "a program elsewhere, by its path");
    D3d12GamesSet(L"tool.exe", D3D12_DEFAULT, NULL);
    D3d12GamesSet(NULL, D3D12_DEFAULT, NULL);
    Scan(D3D12_ASK);
    Check(Has(L"Else\\tool", NULL) && Has(S L"Import\\bin", "x64-"), "its default is off, since it was not found but named");
    D3d12GamesSet(L"fair.exe", D3D12_ON, P(S L"Cheat\\fair.exe"));
    Scan(D3D12_ASK);
    Check(Has(S L"Cheat", NULL), "anti-cheat stays off even by hand");
    D3d12GamesSet(L"fair.exe", D3D12_DEFAULT, NULL);

    // A folder that needs an administrator.
    Asked = 0;
    wcscpy_s(tool, 600, P(L"Games\\Locked\\game.exe"));
    MoveFileW(tool, P(L"Games\\Locked\\locked.exe"));
    Scan(0);
    D3d12GamesSet(L"locked.exe", D3D12_ON, NULL);
    Scan(D3D12_QUICK);
    Refuse = 1;
    Scan(D3D12_ASK);
    Check(Asked == 1 && Last.refused && Has(L"Games\\Locked", NULL), "on by hand where the user may not write: asked, and refused");
    Refuse = 0;
    Scan(D3D12_ASK);
    Check(Asked == 2 && !Last.refused && Has(L"Games\\Locked", "x64-"), "asked and allowed: done");
    Scan(D3D12_ASK);
    Check(Asked == 2 && Has(L"Games\\Locked", "x64-"), "nobody is asked when it is in place");
    D3d12GamesSet(L"locked.exe", D3D12_OFF, NULL);
    Scan(0);
    Check(Asked == 2 && Has(L"Games\\Locked", "x64-"), "the task leaves the administrator's files alone");
    Scan(D3D12_ASK);
    Check(Asked == 3 && Has(L"Games\\Locked", NULL), "off by hand: asked, and gone");
    Check(!D3d12GamesAdmin(P(S L"Cheat\\fair.exe"), TRUE) && Has(S L"Cheat", NULL), "the administrator's copy refuses anti-cheat too");
    D3d12GamesSet(L"locked.exe", D3D12_DEFAULT, NULL);

    // Newer files, and a game that runs.
    HANDLE used = CreateFileW(P(S L"Load\\dxgi.dll"), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    Ship("2, longer");
    Scan(0);
    Version = "1";
    BOOL waits = Has(S L"Load", "x86-") && Last.later > 0;
    Version = "2, longer";
    Check(waits && Has(S L"Import\\bin", "x64-"), "newer files: replaced, except in the game that runs");
    D3d12GamesSet(NULL, D3D12_OFF, NULL);
    Scan(0);
    Version = "1";
    waits = Has(S L"Load", "x86-") && Last.later > 0;
    Check(waits && Has(S L"Import\\bin", NULL), "off while it runs: it waits, whole");
    CloseHandle(used);
    Scan(D3D12_QUICK);
    Check(Has(S L"Load", NULL) && Last.later == 0, "closed: the next quick look does it");
    D3d12GamesSet(NULL, D3D12_DEFAULT, NULL);
    Version = "2, longer";
    Scan(0);
    Check(Has(S L"Load", "x86-"), "on again, with the newer files");

    // Updates and removals by the store.
    DeleteFileW(P(S L"Import\\bin\\d3d12.dll"));
    Scan(0);
    Check(Has(S L"Import\\bin", "x64-"), "a file that went missing is put back");
    DeleteFileW(P(S L"Module\\dxgi.dll"));
    Say(S L"Module\\dxgi.dll", "the game's now");
    Scan(0);
    Check(Is(S L"Module\\dxgi.dll", "the game's now") && Is(S L"Module\\d3d12.dll", NULL) && Is(S L"Module\\d3d11.dll", NULL), "an update brought its own dxgi.dll: it stays, ours go");
    Pe(S L"Load\\game.exe", X64, "d3d12.dll", NULL, 0);
    Manifest(2, "Load", 4, 2);
    Scan(0);
    Check(Has(S L"Load", "x64-"), "a 32-bit game became an x64 one: the other set");
    Say(S L"Load\\EasyAntiCheat_EOS_Setup.exe", "eac");
    Manifest(2, "Load", 4, 3);
    Scan(0);
    Check(Has(S L"Load", NULL), "an update brought anti-cheat: ours go");
    Pe(S L"Import\\bin\\game.exe", X64, "d3d11.dll", NULL, 0);
    Manifest(1, "Import", 4, 2);
    Scan(0);
    Check(Has(S L"Import\\bin", NULL), "an update without Direct3D 12: ours go");
    DeleteFileW(P(S L"UnrealImport\\Fun\\Binaries\\Win64\\Fun.exe"));
    DeleteFileW(P(L"Library\\steamapps\\appmanifest_9.acf"));
    Scan(D3D12_QUICK);
    Check(GetFileAttributesW(P(S L"UnrealImport")) == INVALID_FILE_ATTRIBUTES && GetFileAttributesW(P(L"Library\\steamapps\\common")) != INVALID_FILE_ATTRIBUTES,
          "uninstalled: our files and the empty folders go, the library stays");

    wchar_t link[1400];
    swprintf_s(link, 1400, L"mklink /J \"%s\" \"%s\" >nul 2>nul", P(S L"Linked"), P(L"Else\\tool"));     // needs no administrator
    _wsystem(link);
    if (GetFileAttributesW(P(S L"Linked\\tool.exe")) != INVALID_FILE_ATTRIBUTES) {
        Manifest(20, "Linked", 4, 1);
        Scan(0);
        Check(Has(L"Else\\tool", NULL), "a link out of the library is not followed");
    } else {
        printf("SKIP  a link out of the library (cannot make one here)\n");
    }
    D3d12GamesSet(NULL, D3D12_OFF, NULL);
    Scan(0);
    BOOL none = TRUE;
    HKEY key;
    DWORD values = 1;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, KEY L"\\Folders", 0, KEY_READ, &key) == ERROR_SUCCESS) {
        RegQueryInfoKeyW(key, NULL, NULL, NULL, NULL, NULL, NULL, &values, NULL, NULL, NULL, NULL);
        RegCloseKey(key);
        none = values == 0;
    }
    Check(none && Is(S L"Own\\dxgi.dll", "ReShade") && Is(S L"Module\\dxgi.dll", "the game's now"), "off for all at the end: no record left, the games' files as they were");
    RegDeleteTreeW(HKEY_CURRENT_USER, KEY);
    RegDeleteTreeW(HKEY_CURRENT_USER, MACHINE);
    printf("%d passed, %d failed\n", Passed, Failed);
    return Failed != 0;
}
