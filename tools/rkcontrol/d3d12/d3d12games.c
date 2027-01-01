// SPDX-License-Identifier: GPL-2.0-only
// Direct3D 12 on the RK3588 boards: vkd3d-proton beside every Direct3D 12 game.
//
// The Mali driver has no Direct3D 12. vkd3d-proton (d3d12.dll, d3d12core.dll)
// draws it through the Vulkan driver, and shows it through DXVK's dxgi.dll. That
// one only works with DXVK's own d3d11.dll and d3d10core.dll, so they come along
// and the game's Direct3D 11 is DXVK too. The system folders are left alone,
// since the desktop uses the same files there; the five go beside each game's
// exe (tools/vitacontrol/d3d11game.c: only if none of them is there already, with
// a record of what was put, and only those are taken away).
//
// Games are found where the stores list them: Steam's libraries, Epic, GOG,
// Ubisoft, and in a folder "Games" on any drive. A folder counts when an exe
// (32-bit or x64) or a DLL of the game beside it imports d3d12.dll or has its name
// in it, for LoadLibrary, or when there is a D3D12 folder with D3D12Core.dll.
// Unreal's and Unity's programs always have the name, and most of their games are
// Direct3D 11, so for them only an import or that folder counts. Left alone: games
// with anti-cheat (a changed DLL can cost the account), Chromium and Firefox
// programs, some that are no games, everything under Windows, WindowsApps and
// XboxGames, native ARM64 programs, and what is behind a link.
//
// It runs as the user, without an administrator's rights: a link put into a game's
// folder can then lead nowhere the user could not write anyway. Folders the user
// may not write to are skipped, except for a program turned on by hand: then Windows
// asks, and a second copy does that one folder (--admin), with its record in HKLM.
//
// HKCU\SOFTWARE\D3d12Games:
//   On                  for all programs (missing: on)
//   Apps\<exe>\On       for one, before that; Path: where it is, if given
//   Folders             d3d11game.c's records (HKLM's: the administrator's)
//   Games               what was found in each game, so that a game is read once
//                       for each version: stamp, "ok" or why not, then its exes,
//                       "+" for Direct3D 12
//   Source, Quick       the shipped files and the game folders at the last full scan
//
//   D3d12Games.exe                                the task: at sign-in and every minute
//   D3d12Games.exe --set <exe or *> on|off|default [path] [--set ...]
//   D3d12Games.exe --admin on|off <path>          its own second copy
// Exit code 3: something waits for a game to close, the task does it later;
// 4: run by an administrator, the task does it; 5: permission was refused.

#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <wchar.h>
#include "d3d12games.h"
#include "../../vitacontrol/d3d11game.h"

#define LEN 1024
#define EXES 64
#define GAMES 1024
#define TEXT_SIZE (LEN * 32)
#define KEY L"SOFTWARE\\D3d12Games"

typedef struct {
    wchar_t root[MAX_PATH];
    ULONGLONG stamp;     // 0: being installed or updated, leave it as it is
    BOOL done, named;    // named: chosen by its path, not found; only a choice by hand counts
} Game;

typedef struct {
    wchar_t why[96];     // empty: a game to handle
    int count;
    struct { wchar_t path[MAX_PATH]; BOOL d3d12; } exe[EXES];
} Contents;

static HKEY Hive = HKEY_CURRENT_USER;
static const wchar_t *Base = KEY;
static const D3d12Places *Test;
static Game Games[GAMES];
static int GameCount;
static ULONGLONG Deadline;   // 0: none

// Whose records d3d11game.c works with.
static void Records(BOOL machine)
{
    static wchar_t folders[2][160];
    const wchar_t *base = !machine ? Base : Test ? Test->machineKey : KEY;
    swprintf_s(folders[machine], 160, L"%s\\Folders", base);
    D3d11GameTestRoot(machine && !Test ? HKEY_LOCAL_MACHINE : Hive, folders[machine], Test ? Test->source : L"");
}

void D3d12GamesTest(const D3d12Places *places)
{
    Test = places;
    Hive = places->hive;
    Base = places->key;
}

static BOOL Late(void)
{
    return Deadline && GetTickCount64() > Deadline;
}

static BOOL Starts(const wchar_t *text, const wchar_t *start)
{
    return _wcsnicmp(text, start, wcslen(start)) == 0;
}

static BOOL Contains(const wchar_t *text, const wchar_t *part)
{
    for (; *text; ++text) {
        if (Starts(text, part)) {
            return TRUE;
        }
    }
    return FALSE;
}

static BOOL Ends(const wchar_t *text, const wchar_t *end)
{
    size_t n = wcslen(text), m = wcslen(end);
    return n >= m && _wcsicmp(text + n - m, end) == 0;
}

static BOOL Under(const wchar_t *path, const wchar_t *root)
{
    size_t n = wcslen(root);
    return _wcsnicmp(path, root, n) == 0 && (path[n] == 0 || path[n] == L'\\');
}

static BOOL Exists(const wchar_t *folder, const wchar_t *name)
{
    wchar_t path[LEN];
    return _snwprintf_s(path, LEN, _TRUNCATE, L"%s\\%s", folder, name) > 0 && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

static ULONGLONG Hash(ULONGLONG hash, const void *data, size_t size)
{
    for (const BYTE *b = data; size--; ++b) {
        hash = (hash ^ *b) * 0x100000001B3ull;
    }
    return hash;
}
#define HASH_START 0xCBF29CE484222325ull

// ---- What is a Direct3D 12 game ----------------------------------------------

// The start of a file's or folder's name. Its presence anywhere in the game counts.
static const wchar_t *const Cheat[] = {
    L"EasyAntiCheat", L"start_protected_game", L"BattlEye", L"BEService", L"BEClient", L"EAAntiCheat", L"EAC_",
    L"AntiCheat", L"Anti-Cheat", L"ACE-Base", L"ACE-Guard", L"ACE-Setup", L"SGuard", L"TesSafe", L"GameGuard", L"npggNT", L"nProtect", L"XignCode", L"x3.xem",
    L"PunkBuster", L"pbsvc", L"FACEIT", L"vgk.sys", L"vgc.exe", L"Vanguard", L"mhyprot", L"HoYoKProtect", L"Randgrid",
    L"EQU8", L"BlackCipher", L"BlackCall", L"NeacSafe", L"NeacClient", L"Denuvo Anti-Cheat", L"denuvo-anti-cheat", L"Wellbia",
};
// Programs in a game's folder that are not the game, or programs that are no games.
static const wchar_t *const NotGames[] = {
    L"unins", L"setup", L"install", L"vc_redist", L"vcredist", L"dxsetup", L"dxwebsetup", L"dotnet", L"oalinst", L"touchup", L"cleanup",
    L"notification_helper", L"chrome", L"msedge", L"firefox", L"brave", L"opera", L"vivaldi", L"steam", L"epicgames", L"discord",
    L"obs64", L"obs32", L"blender", L"krita", L"gimp", L"wallpaper32", L"wallpaper64", L"vlc", L"vrserver", L"vrcompositor", L"vrmonitor",
};
static const wchar_t *const NotGamesAnywhere[] = { L"redist", L"prereq", L"crash", L"webhelper", L"subprocess", L"cefprocess" };
// DLLs that know d3d12.dll whatever the game does.
static const wchar_t *const CommonDlls[] = {
    L"UnityPlayer", L"d3d", L"dx", L"nv", L"sl.", L"amd", L"ffx", L"libxess", L"xess", L"igxess", L"xell", L"EOSSDK", L"steam", L"gameoverlay", L"libcef",
    L"chrome", L"vk", L"vulkan", L"PhysX", L"WinPixEvent", L"renderdoc", L"OpenImageDenoise", L"libEGL", L"libGLES", L"SDL", L"av", L"sw",
    L"ffmpeg", L"Qt", L"discord", L"galaxy", L"bink", L"fmod", L"openxr", L"openvr", L"dstorage", L"WebView2", L"msvc", L"vcruntime", L"ucrt", L"api-ms",
};

static BOOL InList(const wchar_t *name, const wchar_t *const *list, int count)
{
    for (int i = 0; i < count; ++i) {
        if (Starts(name, list[i])) {
            return TRUE;
        }
    }
    return FALSE;
}
#define INLIST(name, list) InList(name, list, ARRAYSIZE(list))

static BOOL IsHelper(const wchar_t *name)
{
    for (int i = 0; i < (int)ARRAYSIZE(NotGamesAnywhere); ++i) {
        if (Contains(name, NotGamesAnywhere[i])) {
            return TRUE;
        }
    }
    return INLIST(name, NotGames);
}

static BOOL IsCheat(const wchar_t *name)
{
    return INLIST(name, Cheat) || Ends(name, L"_BE.exe");
}

static BOOL ReadAt(HANDLE file, ULONGLONG at, void *data, DWORD size)
{
    LARGE_INTEGER where;
    DWORD got = 0;
    where.QuadPart = (LONGLONG)at;
    return SetFilePointerEx(file, where, NULL, FILE_BEGIN) && ReadFile(file, data, size, &got, NULL) && got == size;
}

// Whether its import table (not the delayed one) has d3d12.dll.
static BOOL Imports12(HANDLE file)
{
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS64 nt;       // the 32-bit one is shorter and has the directories 16 bytes earlier
    IMAGE_SECTION_HEADER section[64];
    if (!ReadAt(file, 0, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 ||
        !ReadAt(file, (ULONGLONG)dos.e_lfanew, &nt, sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE) {
        return FALSE;
    }
    const BOOL is32 = nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC;
    const DWORD imports = is32 ? ((const IMAGE_NT_HEADERS32 *)&nt)->OptionalHeader.DataDirectory[1].VirtualAddress
                               : nt.OptionalHeader.DataDirectory[1].VirtualAddress;
    const int sections = min(nt.FileHeader.NumberOfSections, ARRAYSIZE(section));
    if (!imports || !ReadAt(file, (ULONGLONG)dos.e_lfanew + 24 + nt.FileHeader.SizeOfOptionalHeader, section, (DWORD)(sections * sizeof(*section)))) {
        return FALSE;
    }
    for (int i = 0; i < 1024; ++i) {
        IMAGE_IMPORT_DESCRIPTOR one = {0};
        char name[10];
        ULONGLONG at[2] = {0};
        for (int pass = 0; pass < 2; ++pass) {
            const DWORD rva = pass ? one.Name : imports + (DWORD)i * sizeof(one);
            for (int s = 0; s < sections; ++s) {
                if (rva >= section[s].VirtualAddress && rva - section[s].VirtualAddress < section[s].SizeOfRawData) {
                    at[pass] = (ULONGLONG)(rva - section[s].VirtualAddress) + section[s].PointerToRawData;
                }
            }
            if (!at[pass] || !ReadAt(file, at[pass], pass ? (void *)name : (void *)&one, pass ? sizeof(name) : sizeof(one)) || !one.Name) {
                return FALSE;
            }
        }
        if (_strnicmp(name, "d3d12.dll", sizeof(name)) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

// The file imports d3d12.dll or, unless strict, has its name in it, in 8 or 16 bits
// a character. -1: out of time.
static int Names12(const wchar_t *path, BOOL strict, ULONGLONG *budget)
{
    static BYTE data[(1 << 20) + 32];
    static const char want[] = "d3d12.dll";
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                              FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return 0;
    }
    int found = Imports12(file);
    DWORD keep = 0, got = 0;
    LARGE_INTEGER start = {0};
    SetFilePointerEx(file, start, NULL, FILE_BEGIN);
    while (!strict && !found && *budget && ReadFile(file, data + keep, 1 << 20, &got, NULL) && got) {
        DWORD size = keep + got;
        *budget -= min(*budget, got);
        const BYTE *end = data + size;
        for (const BYTE *dot = data; !found && (dot = memchr(dot, '.', (size_t)(end - dot))) != NULL; ++dot) {
            for (int step = 1; step <= 2 && !found; ++step) {
                if (dot - data < 5 * step || end - dot < 4 * step) {
                    continue;
                }
                const BYTE *at = dot - 5 * step;
                int i = 0;
                while (i < 9 && (at[i * step] | (want[i] >= 'a' ? 0x20 : 0)) == want[i] && (step == 1 || at[i * 2 + 1] == 0)) {
                    ++i;
                }
                found = i == 9;
            }
        }
        keep = min(size, 17);
        memmove(data, data + size - keep, keep);
        if (!found && Late()) {
            found = -1;
        }
    }
    CloseHandle(file);
    return found;
}

// The exe, or a DLL of the game's own beside it. -1: out of time.
static int Uses12(const wchar_t *exe, ULONGLONG *budget)
{
    wchar_t folder[LEN], path[LEN], data[MAX_PATH];
    wcscpy_s(folder, LEN, exe);
    *wcsrchr(folder, L'\\') = 0;
    if (Exists(folder, L"xul.dll") || (!Exists(folder, L"libcef.dll") &&
        (Exists(folder, L"v8_context_snapshot.bin") || Exists(folder, L"chrome_100_percent.pak")))) {
        return 0;      // a browser, or a program made of one
    }
    if (Exists(folder, L"D3D12\\D3D12Core.dll") || Exists(folder, L"D3D12\\x64\\D3D12Core.dll")) {
        return 1;
    }
    // Unreal's programs are in ...\Binaries\Win64, Unity's have a folder <name>_Data.
    wcscpy_s(data, MAX_PATH, wcsrchr(exe, L'\\') + 1);
    data[wcslen(data) - 4] = 0;
    wcsncat_s(data, MAX_PATH, L"_Data", _TRUNCATE);
    const BOOL strict = Contains(folder, L"\\Binaries\\Win") || Exists(folder, L"UnityPlayer.dll") || Exists(folder, data);
    int found = Names12(exe, strict, budget);
    if (found) {
        return found;
    }
    WIN32_FIND_DATAW item;
    if (_snwprintf_s(path, LEN, _TRUNCATE, L"%s\\*.dll", folder) < 0) {
        return 0;
    }
    HANDLE find = FindFirstFileExW(path, FindExInfoBasic, &item, FindExSearchNameMatch, NULL, 0);
    if (find == INVALID_HANDLE_VALUE) {
        return 0;
    }
    do {
        if (!INLIST(item.cFileName, CommonDlls) && !(item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            _snwprintf_s(path, LEN, _TRUNCATE, L"%s\\%s", folder, item.cFileName) > 0) {
            found = Names12(path, strict, budget);
        }
    } while (!found && FindNextFileW(find, &item));
    FindClose(find);
    return found;
}

typedef BOOL (*Visit)(void *context, const wchar_t *folder, const WIN32_FIND_DATAW *item);

// Every file and folder down to a depth; links are not followed. FALSE when stopped.
static BOOL Walk(const wchar_t *folder, int depth, int *left, Visit visit, void *context)
{
    wchar_t path[MAX_PATH];
    WIN32_FIND_DATAW item;
    if (_snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s\\*", folder) < 0) {
        return TRUE;       // too long a path to handle: no exe of a game is there
    }
    HANDLE find = FindFirstFileExW(path, FindExInfoBasic, &item, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (find == INVALID_HANDLE_VALUE) {
        return TRUE;
    }
    BOOL on = TRUE;
    do {
        if (wcscmp(item.cFileName, L".") == 0 || wcscmp(item.cFileName, L"..") == 0) {
            continue;
        }
        on = --*left > 0 && !Late() && visit(context, folder, &item);
        if (on && depth > 1 && (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            !(item.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
            _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s\\%s", folder, item.cFileName) >= 0) {
            on = Walk(path, depth - 1, left, visit, context);
        }
    } while (on && FindNextFileW(find, &item));
    FindClose(find);
    return on;
}

static BOOL CheatHere(void *context, const wchar_t *folder, const WIN32_FIND_DATAW *item)
{
    (void)folder;
    if (IsCheat(item->cFileName)) {
        _snwprintf_s(((Contents *)context)->why, 96, _TRUNCATE, L"anti-cheat: %s", item->cFileName);
        return FALSE;
    }
    return TRUE;
}

static BOOL Collect(void *context, const wchar_t *folder, const WIN32_FIND_DATAW *item)
{
    Contents *c = context;
    if (!CheatHere(context, folder, item)) {
        return FALSE;
    }
    if (!(item->dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) && Ends(item->cFileName, L".exe") &&
        !IsHelper(item->cFileName) && c->count < EXES &&
        _snwprintf_s(c->exe[c->count].path, MAX_PATH, _TRUNCATE, L"%s\\%s", folder, item->cFileName) >= 0 &&
        D3d11GameKind(c->exe[c->count].path)) {
        c->exe[c->count++].d3d12 = FALSE;
    }
    return TRUE;
}

// FALSE: out of time, nothing is known.
static BOOL LookThrough(const wchar_t *root, Contents *c)
{
    int left = 300000;
    c->count = 0;
    c->why[0] = 0;
    if (!Walk(root, 12, &left, Collect, c)) {
        if (!c->why[0]) {
            if (Late()) {
                return FALSE;
            }
            wcscpy_s(c->why, ARRAYSIZE(c->why), L"too many files");
        }
        return TRUE;
    }
    // A program named by its path: the rest of its game is above it.
    wchar_t above[MAX_PATH];
    wcscpy_s(above, MAX_PATH, root);
    for (int i = 0; i < 3 && !c->why[0]; ++i) {
        wchar_t *slash = wcsrchr(above, L'\\');
        if (!slash || slash - above < 3) {
            break;
        }
        *slash = 0;
        if (Ends(above, L"\\common") || Ends(above, L"\\Games") || Ends(above, L"\\Program Files") || Ends(above, L"\\Program Files (x86)")) {
            break;         // the other games
        }
        int some = 2000;
        Walk(above, 1, &some, CheatHere, c);
    }
    // One exe with it is enough for its folder; the others there are not read.
    ULONGLONG budget = 3ull << 30;
    for (int i = 0; i < c->count && !c->why[0]; ++i) {
        size_t folder = (size_t)(wcsrchr(c->exe[i].path, L'\\') - c->exe[i].path) + 1;
        BOOL known = FALSE;
        for (int k = 0; k < i; ++k) {
            known |= c->exe[k].d3d12 && _wcsnicmp(c->exe[k].path, c->exe[i].path, folder) == 0 && !wcschr(c->exe[k].path + folder, L'\\');
        }
        int uses = known ? 0 : Uses12(c->exe[i].path, &budget);
        if (uses < 0) {
            return FALSE;
        }
        c->exe[i].d3d12 = uses;
    }
    return TRUE;
}

// ---- The settings and what was found before ------------------------------------

static const wchar_t *Sub(const wchar_t *name)
{
    static wchar_t path[2][512];
    static int n;
    n ^= 1;
    swprintf_s(path[n], 512, L"%s\\%s", Base, name);
    return path[n];
}

static BOOL ProgramName(const wchar_t *name)
{
    return wcslen(name) >= 5 && wcslen(name) < MAX_PATH && Ends(name, L".exe") && !wcspbrk(name, L"\\/:*?\"<>|");
}

static D3d12Choice ChoiceOf(const wchar_t *program)
{
    wchar_t name[MAX_PATH + 8] = L"";
    DWORD value, size = sizeof(value);
    if (program) {
        swprintf_s(name, ARRAYSIZE(name), L"Apps\\%s", program);
    }
    return RegGetValueW(Hive, program ? Sub(name) : Base, L"On", RRF_RT_REG_DWORD, NULL, &value, &size) != ERROR_SUCCESS
               ? D3D12_DEFAULT : value ? D3D12_ON : D3D12_OFF;
}

BOOL D3d12GamesSet(const wchar_t *program, D3d12Choice choice, const wchar_t *path)
{
    DWORD value = choice == D3D12_ON;
    if (!program) {
        if (choice != D3D12_OFF) {
            LSTATUS r = RegDeleteKeyValueW(Hive, Base, L"On");
            return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
        }
        return RegSetKeyValueW(Hive, Base, L"On", REG_DWORD, &value, sizeof(value)) == ERROR_SUCCESS;
    }
    wchar_t name[MAX_PATH + 8];
    if (!ProgramName(program)) {
        return FALSE;
    }
    swprintf_s(name, ARRAYSIZE(name), L"Apps\\%s", program);
    if (path) {
        const wchar_t *slash = wcsrchr(path, L'\\');
        if (wcslen(path) >= MAX_PATH || path[0] == L'\\' || path[0] == 0 || path[1] != L':' || !slash || _wcsicmp(slash + 1, program) != 0 ||
            RegSetKeyValueW(Hive, Sub(name), L"Path", REG_SZ, path, (DWORD)((wcslen(path) + 1) * sizeof(wchar_t))) != ERROR_SUCCESS) {
            return FALSE;
        }
    }
    if (choice == D3D12_DEFAULT) {
        // The path stays: it says where the program is when it must be turned off again.
        LSTATUS r = RegDeleteKeyValueW(Hive, Sub(name), L"On");
        return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
    }
    return RegSetKeyValueW(Hive, Sub(name), L"On", REG_DWORD, &value, sizeof(value)) == ERROR_SUCCESS;
}

static wchar_t Text[TEXT_SIZE];

static BOOL Remembered(const Game *game, Contents *c)
{
    wchar_t stamp[20];
    DWORD size = sizeof(Text);
    if (RegGetValueW(Hive, Sub(L"Games"), game->root, RRF_RT_REG_MULTI_SZ, NULL, Text, &size) != ERROR_SUCCESS) {
        return FALSE;
    }
    swprintf_s(stamp, ARRAYSIZE(stamp), L"%016llx", game->stamp);
    const wchar_t *at = Text;
    if (wcscmp(at, stamp) != 0) {
        return FALSE;
    }
    at += wcslen(at) + 1;
    wcsncpy_s(c->why, ARRAYSIZE(c->why), wcscmp(at, L"ok") == 0 ? L"" : at, _TRUNCATE);
    c->count = 0;
    for (at += wcslen(at) + 1; *at && c->count < EXES; at += wcslen(at) + 1) {
        c->exe[c->count].d3d12 = at[0] == L'+';
        if (_snwprintf_s(c->exe[c->count].path, MAX_PATH, _TRUNCATE, L"%s\\%s", game->root, at + 1) >= 0) {
            ++c->count;
        }
    }
    return TRUE;
}

static void Remember(const Game *game, const Contents *c)
{
    size_t at = 0;
    const size_t root = wcslen(game->root) + 1;
    at += (size_t)swprintf_s(Text, TEXT_SIZE, L"%016llx", game->stamp) + 1;
    at += (size_t)swprintf_s(Text + at, TEXT_SIZE - at, L"%s", c->why[0] ? c->why : L"ok") + 1;
    for (int i = 0; i < c->count; ++i) {
        at += (size_t)swprintf_s(Text + at, TEXT_SIZE - at, L"%c%s", c->exe[i].d3d12 ? L'+' : L'-', c->exe[i].path + root) + 1;
    }
    Text[at++] = 0;
    RegSetKeyValueW(Hive, Sub(L"Games"), game->root, REG_MULTI_SZ, Text, (DWORD)(at * sizeof(wchar_t)));
}

static ULONGLONG Number(const wchar_t *name)
{
    ULONGLONG value = 0;
    DWORD size = sizeof(value);
    return RegGetValueW(Hive, Base, name, RRF_RT_REG_QWORD, NULL, &value, &size) == ERROR_SUCCESS ? value : 0;
}

static void SetNumber(const wchar_t *name, ULONGLONG value)
{
    if (Number(name) != value) {
        RegSetKeyValueW(Hive, Base, name, REG_QWORD, &value, sizeof(value));
    }
}

// ---- Where the games are ---------------------------------------------------------

// A text file in UTF-8, freed with HeapFree.
static wchar_t *Read(const wchar_t *path)
{
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return NULL;
    }
    DWORD size = GetFileSize(file, NULL), got = 0;
    char *data = size < (4u << 20) ? HeapAlloc(GetProcessHeap(), 0, size + 1) : NULL;
    wchar_t *text = data ? HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (size + 1) * sizeof(wchar_t)) : NULL;
    if (text && ReadFile(file, data, size, &got, NULL) && got) {
        MultiByteToWideChar(CP_UTF8, 0, data, (int)got, text, (int)size);
    }
    if (data) {
        HeapFree(GetProcessHeap(), 0, data);
    }
    CloseHandle(file);
    return text;
}

static const wchar_t *Quoted(const wchar_t *at, wchar_t *out, size_t size)
{
    size_t n = 0;
    for (++at; *at && *at != L'"'; ++at) {
        if (*at == L'\\' && at[1]) {
            ++at;
        }
        if (n + 1 < size) {
            out[n++] = *at;
        }
    }
    out[n] = 0;
    return *at ? at + 1 : at;
}

// The next "name" "value" (Steam) or "name": "value" (Epic) from *at on.
static BOOL Value(const wchar_t **at, const wchar_t *name, wchar_t *value, size_t size)
{
    wchar_t word[128];
    const wchar_t *p = *at;
    while ((p = wcschr(p, L'"')) != NULL) {
        p = Quoted(p, word, ARRAYSIZE(word));
        const wchar_t *next = p + wcsspn(p, L" \t:");
        if (*next != L'"') {
            continue;
        }
        p = Quoted(next, value, size);
        if (_wcsicmp(word, name) == 0) {
            *at = p;
            return TRUE;
        }
    }
    value[0] = 0;
    return FALSE;
}

static BOOL StampItem(void *context, const wchar_t *folder, const WIN32_FIND_DATAW *item)
{
    (void)folder;
    static const wchar_t *const ours[] = {L"d3d12.dll", L"d3d12core.dll", L"d3d11.dll", L"dxgi.dll", L"d3d10core.dll"};
    ULONGLONG *hash = context;
    const BOOL dir = (item->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (!dir && !Ends(item->cFileName, L".exe") && !Ends(item->cFileName, L".dll")) {
        return TRUE;
    }
    for (int i = 0; i < (int)ARRAYSIZE(ours); ++i) {
        if (_wcsicmp(item->cFileName, ours[i]) == 0) {
            return TRUE;
        }
    }
    *hash = Hash(*hash, item->cFileName, wcslen(item->cFileName) * sizeof(wchar_t));
    if (!dir) {
        *hash = Hash(*hash, &item->nFileSizeLow, sizeof(DWORD));
        *hash = Hash(*hash, &item->ftLastWriteTime, sizeof(FILETIME));
    }
    return TRUE;
}

// stamp 0: made from the names, sizes and times of its programs.
static void Add(const wchar_t *folder, ULONGLONG stamp, BOOL ready)
{
    wchar_t root[MAX_PATH], windows[MAX_PATH], drive[4] = L"?:\\";
    if (GameCount == GAMES || wcslen(folder) >= MAX_PATH - 1 || folder[0] == L'\\' || folder[0] == 0 || folder[1] != L':' ||
        !GetFullPathNameW(folder, MAX_PATH, root, NULL)) {
        return;
    }
    size_t end = wcslen(root);
    while (end && root[end - 1] == L'\\') {
        root[--end] = 0;
    }
    drive[0] = root[0];
    UINT type = GetDriveTypeW(drive);
    if (end < 4 || (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) || !GetSystemWindowsDirectoryW(windows, MAX_PATH) || Under(root, windows) ||
        Contains(root, L"\\WindowsApps") || Contains(root, L"\\XboxGames") || GetFileAttributesW(root) == INVALID_FILE_ATTRIBUTES) {
        return;
    }
    for (int i = 0; i < GameCount; ++i) {
        if (Under(root, Games[i].root)) {
            return;
        }
    }
    Game *game = &Games[GameCount++];
    wcscpy_s(game->root, MAX_PATH, root);
    game->done = game->named = FALSE;
    game->stamp = 0;
    if (ready) {
        int left = 20000;
        game->stamp = stamp;
        if (!stamp) {
            game->stamp = HASH_START;
            Walk(root, 5, &left, StampItem, &game->stamp);
        }
        game->stamp += !game->stamp;
    }
}

typedef void (*One)(const wchar_t *path, const wchar_t *folder);

static void Each(const wchar_t *folder, const wchar_t *pattern, One one)
{
    wchar_t path[MAX_PATH];
    WIN32_FIND_DATAW item;
    if (_snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s\\%s", folder, pattern) < 0) {
        return;
    }
    HANDLE find = FindFirstFileExW(path, FindExInfoBasic, &item, FindExSearchNameMatch, NULL, 0);
    if (find == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        if (item.cFileName[0] != L'.' && _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s\\%s", folder, item.cFileName) >= 0) {
            one(path, folder);
        }
    } while (FindNextFileW(find, &item));
    FindClose(find);
}

static void SteamGame(const wchar_t *manifest, const wchar_t *steamapps)
{
    wchar_t *text = Read(manifest), value[MAX_PATH], name[MAX_PATH], path[MAX_PATH];
    if (!text) {
        return;
    }
    const wchar_t *at = text;
    if (Value(&at, L"installdir", name, MAX_PATH) && name[0] && !wcspbrk(name, L"\\/:") && wcscmp(name, L"..") != 0 && wcscmp(name, L".") != 0 &&
        !Starts(name, L"Steamworks Shared") && !Starts(name, L"SteamVR") && !Starts(name, L"Proton") &&
        _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s\\common\\%s", steamapps, name) >= 0) {
        // Not the file's time: Steam writes it at every play.
        ULONGLONG stamp = HASH_START;
        static const wchar_t *const parts[] = {L"buildid", L"SizeOnDisk"};
        for (int i = 0; i < (int)ARRAYSIZE(parts); ++i) {
            at = text;
            Value(&at, parts[i], value, MAX_PATH);
            stamp = Hash(stamp, value, wcslen(value) * sizeof(wchar_t));
        }
        at = text;
        Value(&at, L"StateFlags", value, MAX_PATH);
        unsigned long state = wcstoul(value, NULL, 10);
        // 4: installed. From 256 on: an update, a removal, a check or a move is going on.
        Add(path, stamp, (state & 4) && state < 256);
    }
    HeapFree(GetProcessHeap(), 0, text);
}

static void EpicGame(const wchar_t *item, const wchar_t *folder)
{
    (void)folder;
    wchar_t *text = Read(item), path[MAX_PATH];
    if (!text) {
        return;
    }
    const wchar_t *at = text, *incomplete = wcsstr(text, L"\"bIsIncompleteInstall\"");
    if (incomplete) {
        incomplete += 22;
        incomplete += wcsspn(incomplete, L" \t:");
    }
    if (Value(&at, L"InstallLocation", path, MAX_PATH)) {
        for (wchar_t *c = path; *c; ++c) {
            *c = *c == L'/' ? L'\\' : *c;
        }
        Add(path, 0, !incomplete || !Starts(incomplete, L"true"));
    }
    HeapFree(GetProcessHeap(), 0, text);
}

static void PlainGame(const wchar_t *path, const wchar_t *folder)
{
    (void)folder;
    DWORD a = GetFileAttributesW(path);
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT)) {
        Add(path, 0, TRUE);
    }
}

// Every subkey's value: GOG and Ubisoft list their games so.
static void RegistryGames(const wchar_t *path, const wchar_t *value)
{
    HKEY key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return;
    }
    wchar_t name[128], folder[MAX_PATH];
    for (DWORD i = 0, size; size = ARRAYSIZE(name), RegEnumKeyExW(key, i, name, &size, NULL, NULL, NULL, NULL) == ERROR_SUCCESS; ++i) {
        size = sizeof(folder);
        if (RegGetValueW(key, name, value, RRF_RT_REG_SZ, NULL, folder, &size) == ERROR_SUCCESS) {
            for (wchar_t *c = folder; *c; ++c) {
                *c = *c == L'/' ? L'\\' : *c;
            }
            Add(folder, 0, TRUE);
        }
    }
    RegCloseKey(key);
}

// Programs with a choice of their own that were chosen by their path. TRUE when any is turned on.
static BOOL NamedGames(void)
{
    HKEY key;
    BOOL any = FALSE;
    if (RegOpenKeyExW(Hive, Sub(L"Apps"), 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return FALSE;
    }
    wchar_t name[MAX_PATH], path[MAX_PATH];
    for (DWORD i = 0, size; size = ARRAYSIZE(name), RegEnumKeyExW(key, i, name, &size, NULL, NULL, NULL, NULL) == ERROR_SUCCESS; ++i) {
        size = sizeof(path);
        any |= ChoiceOf(name) == D3D12_ON;
        if (RegGetValueW(key, name, L"Path", RRF_RT_REG_SZ, NULL, path, &size) == ERROR_SUCCESS && wcsrchr(path, L'\\')) {
            *wcsrchr(path, L'\\') = 0;
            const int before = GameCount;
            Add(path, 0, TRUE);
            if (GameCount > before) {
                Games[before].named = TRUE;
            }
        }
    }
    RegCloseKey(key);
    return any;
}

static const wchar_t kGog[] = L"SOFTWARE\\WOW6432Node\\GOG.com\\Games", kUbisoft[] = L"SOFTWARE\\WOW6432Node\\Ubisoft\\Launcher\\Installs";
enum { STEAMAPPS = 16, PLAIN = 26 };
static struct {
    wchar_t steamapps[STEAMAPPS][MAX_PATH], epic[MAX_PATH], games[PLAIN][MAX_PATH];
    int steamCount, gamesCount;
} Where;

static void AddSteamapps(const wchar_t *steam)
{
    wchar_t *path = Where.steamapps[Where.steamCount];
    if (Where.steamCount == STEAMAPPS - 1 || steam[0] == 0 || steam[1] != L':' ||
        _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s\\steamapps", steam) < 0) {
        return;
    }
    for (int i = 0; i < Where.steamCount; ++i) {
        if (_wcsicmp(Where.steamapps[i], path) == 0) {
            return;
        }
    }
    ++Where.steamCount;
}

static void FindPlaces(void)
{
    wchar_t path[MAX_PATH] = L"";
    DWORD size = sizeof(path);
    ZeroMemory(&Where, sizeof(Where));
    if (Test) {
        wcscpy_s(path, MAX_PATH, Test->steam ? Test->steam : L"");
    } else if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath", RRF_RT_REG_SZ, NULL, path, &size) != ERROR_SUCCESS) {
        path[0] = 0;
    }
    if (path[0]) {
        AddSteamapps(path);
        wchar_t file[MAX_PATH];
        if (_snwprintf_s(file, MAX_PATH, _TRUNCATE, L"%s\\steamapps\\libraryfolders.vdf", path) >= 0) {
            wchar_t *text = Read(file);
            const wchar_t *at = text;
            while (text && Value(&at, L"path", path, MAX_PATH)) {
                AddSteamapps(path);
            }
            if (text) {
                HeapFree(GetProcessHeap(), 0, text);
            }
        }
    }
    if (Test) {
        wcscpy_s(Where.epic, MAX_PATH, Test->epic ? Test->epic : L"");
        if (Test->games) {
            wcscpy_s(Where.games[Where.gamesCount++], MAX_PATH, Test->games);
        }
        return;
    }
    size = sizeof(path);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Shell Folders", L"Common AppData", RRF_RT_REG_SZ,
                     NULL, path, &size) == ERROR_SUCCESS && _snwprintf_s(Where.epic, MAX_PATH, _TRUNCATE,
                     L"%s\\Epic\\EpicGamesLauncher\\Data\\Manifests", path) < 0) {
        Where.epic[0] = 0;
    }
    const DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        wchar_t drive[] = L"A:\\";
        drive[0] = (wchar_t)(L'A' + i);
        UINT type = drives >> i & 1 ? GetDriveTypeW(drive) : DRIVE_NO_ROOT_DIR;
        if (type == DRIVE_FIXED || type == DRIVE_REMOVABLE) {
            swprintf_s(Where.games[Where.gamesCount++], MAX_PATH, L"%sGames", drive);
        }
    }
}

// TRUE when a program is turned on by hand.
static BOOL FindGames(void)
{
    GameCount = 0;
    for (int i = 0; i < Where.steamCount; ++i) {
        Each(Where.steamapps[i], L"appmanifest_*.acf", SteamGame);
    }
    if (Where.epic[0]) {
        Each(Where.epic, L"*.item", EpicGame);
    }
    if (!Test) {
        RegistryGames(kGog, L"path");
        RegistryGames(kUbisoft, L"InstallDir");
    }
    for (int i = 0; i < Where.gamesCount; ++i) {
        Each(Where.games[i], L"*", PlainGame);
    }
    return NamedGames();
}

// ---- Whether anything changed --------------------------------------------------------

static ULONGLONG StampFiles(ULONGLONG hash, const wchar_t *folder, const wchar_t *pattern)
{
    wchar_t path[MAX_PATH];
    WIN32_FIND_DATAW item;
    if (_snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s\\%s", folder, pattern) < 0) {
        return hash;
    }
    HANDLE find = FindFirstFileExW(path, FindExInfoBasic, &item, FindExSearchNameMatch, NULL, 0);
    if (find == INVALID_HANDLE_VALUE) {
        return hash;
    }
    do {
        hash = Hash(hash, item.cFileName, wcslen(item.cFileName) * sizeof(wchar_t));
        hash = Hash(hash, &item.nFileSizeLow, sizeof(DWORD));
        hash = Hash(hash, &item.ftLastWriteTime, sizeof(FILETIME));
    } while (FindNextFileW(find, &item));
    FindClose(find);
    return hash;
}

static ULONGLONG SourceStamp(void)
{
    wchar_t dir[MAX_PATH + 16];
    if (Test) {
        wcscpy_s(dir, ARRAYSIZE(dir), Test->source);
    } else {
        GetModuleFileNameW(NULL, dir, MAX_PATH);
        wcscpy_s(wcsrchr(dir, L'\\'), 12, L"\\files\\x86");
    }
    ULONGLONG hash = StampFiles(HASH_START, dir, L"*.dll");
    wcscpy_s(wcsrchr(dir, L'\\'), 5, L"\\x64");
    return StampFiles(hash, dir, L"*.dll");
}

// The stores' lists of games by their dates, the "Games" folders' dates, and the sign-in,
// so that the first look of each session is a full one.
static ULONGLONG QuickStamp(ULONGLONG hash)
{
    WIN32_FILE_ATTRIBUTE_DATA file;
    for (int i = 0; i < Where.steamCount; ++i) {
        hash = StampFiles(hash, Where.steamapps[i], L"appmanifest_*.acf");
    }
    if (Where.epic[0]) {
        hash = StampFiles(hash, Where.epic, L"*.item");
    }
    for (int i = 0; i < Where.gamesCount; ++i) {
        if (GetFileAttributesExW(Where.games[i], GetFileExInfoStandard, &file)) {
            hash = Hash(hash, &i, sizeof(i));
            hash = Hash(hash, &file.ftLastWriteTime, sizeof(FILETIME));
        }
    }
    static const wchar_t *const keys[] = {kGog, kUbisoft};
    for (int i = 0; i < 2 && !Test; ++i) {
        HKEY key;
        FILETIME time;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, keys[i], 0, KEY_READ, &key) == ERROR_SUCCESS) {
            if (RegQueryInfoKeyW(key, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &time) == ERROR_SUCCESS) {
                hash = Hash(hash, &time, sizeof(time));
            }
            RegCloseKey(key);
        }
    }
    HANDLE token;
    TOKEN_STATISTICS who;
    DWORD size;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        if (GetTokenInformation(token, TokenStatistics, &who, sizeof(who), &size)) {
            hash = Hash(hash, &who.AuthenticationId, sizeof(LUID));
        }
        CloseHandle(token);
    }
    return hash + !hash;
}

// ---- The scan ----------------------------------------------------------------------

static wchar_t (*Decided)[MAX_PATH];
static int DecidedCount, DecidedRoom, Flags;

static void Decide(const wchar_t *folder)
{
    if (DecidedCount == DecidedRoom) {
        int room = DecidedRoom + 256;
        void *more = Decided ? HeapReAlloc(GetProcessHeap(), 0, Decided, (SIZE_T)room * sizeof(*Decided))
                             : HeapAlloc(GetProcessHeap(), 0, (SIZE_T)room * sizeof(*Decided));
        if (!more) {
            ExitProcess(1);       // before anything is taken away for not being in this list
        }
        Decided = more;
        DecidedRoom = room;
    }
    wcsncpy_s(Decided[DecidedCount++], MAX_PATH, folder, _TRUNCATE);
}

static BOOL IsDecided(const wchar_t *folder)
{
    for (int i = 0; i < DecidedCount; ++i) {
        if (_wcsicmp(Decided[i], folder) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

// The exe's folder, if its path has no link in it.
static BOOL PlainFolder(const wchar_t *exe, wchar_t *folder)
{
    const wchar_t *slash = wcsrchr(exe, L'\\');
    return slash && D3d11GameFolder(exe, folder) && wcslen(folder) == (size_t)(slash - exe) &&
           _wcsnicmp(folder, exe, (size_t)(slash - exe)) == 0;
}

static BOOL Writable(const wchar_t *folder)
{
    if (Test && Test->locked && _wcsicmp(folder, Test->locked) == 0) {
        return FALSE;
    }
    HANDLE dir = CreateFileW(folder, FILE_ADD_FILE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (dir == INVALID_HANDLE_VALUE) {
        return GetLastError() != ERROR_ACCESS_DENIED;
    }
    CloseHandle(dir);
    return TRUE;
}

// What the administrator's copy put here.
static BOOL ByAdmin(const wchar_t *exe, int *state)
{
    wchar_t folder[LEN], one[LEN];
    BOOL known = FALSE;
    Records(TRUE);
    if (D3d11GameFolder(exe, folder)) {
        for (DWORD i = 0; !known && D3d11GameRecord(i, one); ++i) {
            known = _wcsicmp(one, folder) == 0;
        }
        *state = known ? D3d11GameState(exe) : D3D11_OFF;
    }
    Records(FALSE);
    return known;
}

static void Elevate(const wchar_t *exe, BOOL on, D3d12Result *result)
{
    if (!(Flags & D3D12_ASK)) {
        ++result->denied;
        return;
    }
    DWORD code = 1;
    if (Test) {
        code = Test->elevate ? (DWORD)Test->elevate(exe, on) : 1;
    } else {
        wchar_t self[MAX_PATH], line[MAX_PATH + 32];
        GetModuleFileNameW(NULL, self, MAX_PATH);
        swprintf_s(line, ARRAYSIZE(line), L"--admin %s \"%s\"", on ? L"on" : L"off", exe);
        SHELLEXECUTEINFOW run = {sizeof(run)};
        run.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        run.lpVerb = L"runas";
        run.lpFile = self;
        run.lpParameters = line;
        if (!ShellExecuteExW(&run)) {
            code = GetLastError() == ERROR_CANCELLED ? 5 : 1;
        } else if (run.hProcess) {
            if (WaitForSingleObject(run.hProcess, 30000) != WAIT_OBJECT_0 || !GetExitCodeProcess(run.hProcess, &code)) {
                code = 1;
            }
            CloseHandle(run.hProcess);
        }
    }
    result->refused |= code == 5;
    if (code) {
        ++result->denied;
    } else {
        result->on += on;
    }
}

BOOL D3d12GamesAdmin(const wchar_t *exe, BOOL on)
{
    static Contents c;
    wchar_t folder[LEN];
    BOOL ok = FALSE;
    Deadline = 0;
    if (wcslen(exe) < MAX_PATH && Ends(exe, L".exe") && PlainFolder(exe, folder) && !Contains(folder, L"\\WindowsApps") &&
        (!on || (LookThrough(folder, &c) && !Starts(c.why, L"anti-cheat")))) {
        Records(TRUE);
        ok = D3d11GameSet(exe, on);
        Records(FALSE);
    }
    return ok;
}

static void Give(const wchar_t *exe, const wchar_t *folder, BOOL byHand, D3d12Result *result)
{
    int state = D3D11_OFF;
    if (ByAdmin(exe, &state)) {
        if (state == D3D11_ON) {
            ++result->on;
        } else if (byHand) {
            Elevate(exe, TRUE, result);
        } else {
            ++result->denied;
        }
        return;
    }
    state = D3d11GameState(exe);
    if (state == D3D11_ON) {
        ++result->on;
    } else if (state == D3D11_NO_FILES) {
        ++result->denied;
    } else if (state == D3D11_FOREIGN) {
        // The game, a mod or an update brought a file of its own: ours go. If it was the
        // set for the other kind of program, the game has changed and gets its own.
        BOOL ours = D3d11GameWanted(exe);
        D3d11GameSet(exe, FALSE);
        if (ours || !D3d11GameSet(exe, TRUE)) {
            ++result->own;
        } else {
            ++result->on;
        }
    } else if (!Writable(folder)) {
        if (byHand) {
            Elevate(exe, TRUE, result);
        } else {
            ++result->denied;
        }
    } else if (D3d11GameSet(exe, TRUE)) {
        ++result->on;
    } else {
        ++result->later;
    }
}

static void Handle(const Contents *c, BOOL all, D3d12Result *result)
{
    result->cheat += Starts(c->why, L"anti-cheat");
    for (int i = 0; i < c->count; ++i) {
        wchar_t folder[LEN], other[LEN];
        if (!PlainFolder(c->exe[i].path, folder) || IsDecided(folder)) {
            continue;
        }
        // Off for one of the programs in a folder is off for the folder: they share the files.
        const wchar_t *pick = NULL;
        BOOL off = c->why[0] != 0, byHand = FALSE;
        for (int k = i; k < c->count; ++k) {
            if (!PlainFolder(c->exe[k].path, other) || _wcsicmp(folder, other) != 0) {
                continue;
            }
            D3d12Choice choice = ChoiceOf(wcsrchr(c->exe[k].path, L'\\') + 1);
            off |= choice == D3D12_OFF;
            if (choice == D3D12_ON && !byHand) {
                byHand = TRUE;
                pick = c->exe[k].path;
            } else if (all && c->exe[k].d3d12 && !pick) {
                pick = c->exe[k].path;
            }
        }
        Decide(folder);
        int state;
        if (pick && !off) {
            Give(pick, folder, byHand, result);
        } else if (ByAdmin(c->exe[i].path, &state)) {
            Elevate(c->exe[i].path, FALSE, result);
        } else if (!D3d11GameSet(c->exe[i].path, FALSE)) {
            ++result->later;
        }
    }
}

// Records of folders that no game has any more.
static void Leftovers(D3d12Result *result)
{
    static wchar_t gone[256][LEN];
    int count = 0;
    wchar_t folder[LEN], exe[LEN + 4];
    for (DWORD i = 0; count < (int)ARRAYSIZE(gone) && D3d11GameRecord(i, folder); ++i) {
        BOOL leave = IsDecided(folder);
        for (int k = 0; k < GameCount && !leave; ++k) {
            leave = !Games[k].done && Under(folder, Games[k].root);     // not looked at this time
        }
        if (!leave) {
            wcscpy_s(gone[count++], LEN, folder);
        }
    }
    for (int i = 0; i < count; ++i) {
        wchar_t *slash;
        wcscpy_s(folder, LEN, gone[i]);
        if (GetFileAttributesW(folder) == INVALID_FILE_ATTRIBUTES) {
            // Forgotten when a folder it was in is still there; else its card may be out.
            while ((slash = wcsrchr(folder, L'\\')) != NULL && slash - folder > 2) {
                *slash = 0;
                if (GetFileAttributesW(folder) != INVALID_FILE_ATTRIBUTES) {
                    D3d11GameForget(gone[i]);
                    break;
                }
            }
            continue;
        }
        swprintf_s(exe, ARRAYSIZE(exe), L"%s\\x", folder);
        if (!D3d11GameSet(exe, FALSE)) {
            ++result->later;
            continue;
        }
        // An uninstalled game leaves folders that only had our files in them. A folder that is not empty stays.
        while ((slash = wcsrchr(folder, L'\\')) != NULL && slash - folder > 2 && !Ends(folder, L"\\common") && !Ends(folder, L"\\Games") &&
               RemoveDirectoryW(folder)) {
            *slash = 0;
        }
    }
}

// What was found in games that are gone.
static void ForgetGames(void)
{
    HKEY key;
    static wchar_t name[LEN];
    DWORD count = 0;
    if (RegOpenKeyExW(Hive, Sub(L"Games"), 0, KEY_READ | KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
        return;
    }
    RegQueryInfoKeyW(key, NULL, NULL, NULL, NULL, NULL, NULL, &count, NULL, NULL, NULL, NULL);
    while (count-- > 0) {
        DWORD size = LEN;
        BOOL known = FALSE;
        if (RegEnumValueW(key, count, name, &size, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
            continue;
        }
        for (int i = 0; i < GameCount; ++i) {
            known |= _wcsicmp(name, Games[i].root) == 0;
        }
        if (!known) {
            RegDeleteValueW(key, name);
        }
    }
    RegCloseKey(key);
}

void D3d12GamesScan(int seconds, int flags, D3d12Result *result)
{
    static Contents c;
    ZeroMemory(result, sizeof(*result));
    Flags = flags;
    Deadline = 0;
    DecidedCount = 0;
    Records(FALSE);
    FindPlaces();
    const ULONGLONG source = SourceStamp(), quick = QuickStamp(source);
    if ((flags & D3D12_QUICK) && quick == Number(L"Quick")) {
        result->same = TRUE;
        return;
    }
    const BOOL named = FindGames(), all = ChoiceOf(NULL) != D3D12_OFF;
    Deadline = seconds ? GetTickCount64() + (ULONGLONG)seconds * 1000 : 0;
    result->found = GameCount;

    // Those known from before first, which takes no time.
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < GameCount; ++i) {
            Game *game = &Games[i];
            if (game->done || !game->stamp || (pass && Late())) {
                continue;
            }
            if (pass && !all && !named) {
                game->done = TRUE;           // nothing to know about it: its records go
                continue;
            }
            if (!pass ? !Remembered(game, &c) : !LookThrough(game->root, &c)) {
                continue;
            }
            if (pass) {
                Remember(game, &c);
                ++result->read;
            }
            game->done = TRUE;
            Handle(&c, all && !game->named, result);
        }
    }
    Leftovers(result);
    ForgetGames();
    for (int i = 0; i < GameCount; ++i) {
        // Not one its store is still changing: the store's list changes when that ends.
        result->later += !Games[i].done && Games[i].stamp;
    }
    // Newer files were installed: into every folder that has the old ones.
    if (source != Number(L"Source")) {
        if (D3d11GameRepair()) {
            SetNumber(L"Source", source);
        } else {
            ++result->later;
        }
    }
    SetNumber(L"Quick", result->later ? 0 : quick);
}

#ifndef D3D12_TEST
static BOOL IsAdmin(void)
{
    HANDLE token;
    TOKEN_ELEVATION elevation = {0};
    DWORD size;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size);
        CloseHandle(token);
    }
    return elevation.TokenIsElevated != 0;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, LPWSTR commandLine, int show)
{
    (void)instance, (void)previous, (void)commandLine, (void)show;
    int count = 0;
    wchar_t **arg = CommandLineToArgvW(GetCommandLineW(), &count);
    if (arg && count == 4 && wcscmp(arg[1], L"--admin") == 0) {
        const BOOL on = wcscmp(arg[2], L"on") == 0;
        const int code = !IsAdmin() || (!on && wcscmp(arg[2], L"off") != 0) || !D3d12GamesAdmin(arg[3], on);
        D3d11GameWarmWait(5);          // Elevate waits 30 s for this program
        return code;
    }
    if (!arg) {
        return 2;
    }
    const BOOL set = count > 1;
    if (set) {
        for (int i = 1; i < count;) {
            if (count - i < 3 || wcscmp(arg[i], L"--set") != 0) {
                return 2;
            }
            const wchar_t *program = wcscmp(arg[i + 1], L"*") == 0 ? NULL : arg[i + 1], *word = arg[i + 2], *path = NULL;
            D3d12Choice choice = wcscmp(word, L"on") == 0 ? D3D12_ON : wcscmp(word, L"off") == 0 ? D3D12_OFF : D3D12_DEFAULT;
            i += 3;
            if (i < count && !Starts(arg[i], L"--")) {
                path = arg[i++];
            }
            if ((choice == D3D12_DEFAULT && wcscmp(word, L"default") != 0) || !D3d12GamesSet(program, choice, path)) {
                return 2;
            }
        }
        SetNumber(L"Quick", 0);        // if this scan does not finish, the task does
    } else {
        SetPriorityClass(GetCurrentProcess(), PROCESS_MODE_BACKGROUND_BEGIN);
    }
    if (IsAdmin()) {
        return 4;
    }
    HANDLE one = CreateMutexW(NULL, FALSE, L"Local\\D3d12Games");
    DWORD got = one ? WaitForSingleObject(one, set ? 15000 : 0) : WAIT_FAILED;
    if (got != WAIT_OBJECT_0 && got != WAIT_ABANDONED) {
        return 3;      // the other one, or the next, does it
    }
    D3d12Result result;
    D3d12GamesScan(set ? 25 : 0, set ? D3D12_ASK : D3D12_QUICK, &result);
    ReleaseMutex(one);
    D3d11GameWarmWait(set ? 10 : 120);     // RK3588 Control waits for a change by hand, nobody for the task
    return result.refused ? 5 : result.later ? 3 : 0;
}
#endif
