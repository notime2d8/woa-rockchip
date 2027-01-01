// SPDX-License-Identifier: GPL-2.0-only
// Direct3D 10 and 11 through DXVK for one 32-bit or x64 game.
//
// Windows' d3d11.dll draws through the Mali user-mode driver. With the switch
// on for a game, DXVK's d3d11.dll, dxgi.dll and d3d10core.dll are put beside
// its exe, where the loader finds them before the system's, and the game draws
// through the Vulkan driver instead. The system folders are left alone (unlike
// d3dswap.c's Direct3D 9): the Vulkan driver itself uses Windows' d3d11.dll
// and dxgi.dll from there, and so does every program that is not a game.
//
// Two sets, by the exe's machine type: d3d11\dxvk for a 32-bit game (x86
// code, emulated like the game), d3d11\dxvk64 for an x64 game (ARM64EC:
// native ARM code an emulated x64 program can load). A native ARM64 program
// can load neither, so it has no such switch.
//
// The setting belongs to the exe's folder, since every program in it loads the
// same files. HKLM\SOFTWARE\VitaControl\D3d11Dxvk has one REG_BINARY per folder
// (name = its full path, data = Record): which set is wanted there (0 none,
// 1 the 32-bit one, 2 the x64 one) and which contents VitaControl put there.
// A file with other contents is the game's or the user's (ReShade, another
// DXVK): it is never replaced or deleted, and the switch cannot be turned on.
//
// D3d11GameRepair() runs where D3dSwapRepair() does. It puts back files that
// went missing (Steam's file check), replaces them after VitaControl brought a
// newer DXVK, and finishes changes that had to wait for the game to close.
//
// Folders come from the drivers' list of programs in HKCU, which any program of
// the user can write, while VitaControl runs elevated. So links are not
// followed, a file is checked and deleted through one handle, and nothing under
// the Windows folder is touched.
//
// Built with D3D12_GAMES it is part of D3d12Games.exe (tools/rkcontrol/d3d12),
// Direct3D 12 for the RK3588 boards: vkd3d-proton's d3d12.dll and d3d12core.dll
// as well, from files\x86 and files\x64 beside that program, with the records
// in that program's own key.

#include <windows.h>
#include <bcrypt.h>
#include <wchar.h>
#include "d3d11game.h"

#ifdef D3D12_GAMES
#define FILES 5
static const wchar_t *const Names[FILES] = {L"d3d12.dll", L"d3d12core.dll", L"d3d11.dll", L"dxgi.dll", L"d3d10core.dll"};
#define FRESH L".d3d12games-new"
#define KEY L"SOFTWARE\\D3d12Games\\Folders"
#define SOURCE_DIR L"\\files\\x86"
#else
#define FILES 3
static const wchar_t *const Names[FILES] = {L"d3d11.dll", L"dxgi.dll", L"d3d10core.dll"};
#define FRESH L".vitacontrol-new"
#define KEY L"SOFTWARE\\VitaControl\\D3d11Dxvk"
#define SOURCE_DIR L"\\d3d11\\dxvk"
#endif
#define RECORD_VERSION 1
#define PATH_LEN 1024

typedef struct {
    BYTE hash[32];
    ULONGLONG size, written;   // as put there: a match saves reading the file again
} Placed;

typedef struct {
    DWORD version, wanted;
    Placed file[FILES];
} Record;

static HKEY Hive = HKEY_LOCAL_MACHINE;
static const wchar_t *Key = KEY;
static wchar_t Source[MAX_PATH];
static BOOL Testing;

void D3d11GameTestRoot(HKEY hive, const wchar_t *key, const wchar_t *source)
{
    Hive = hive;
    Key = key;
    lstrcpynW(Source, source, ARRAYSIZE(Source));
    Testing = source[0] != 0;
}

// ---- Files ------------------------------------------------------------------

static HANDLE OpenPlain(const wchar_t *path, DWORD access, DWORD share)
{
    HANDLE file = CreateFileW(path, access, share, NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    BY_HANDLE_FILE_INFORMATION info;
    if (file != INVALID_HANDLE_VALUE &&
        (!GetFileInformationByHandle(file, &info) ||
         (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)))) {
        CloseHandle(file);
        SetLastError(ERROR_CANT_ACCESS_FILE);
        return INVALID_HANDLE_VALUE;
    }
    return file;
}

static BOOL Stamp(HANDLE file, Placed *placed)
{
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(file, &info)) {
        return FALSE;
    }
    placed->size = ((ULONGLONG)info.nFileSizeHigh << 32) | info.nFileSizeLow;
    placed->written = ((ULONGLONG)info.ftLastWriteTime.dwHighDateTime << 32) | info.ftLastWriteTime.dwLowDateTime;
    return TRUE;
}

// The contents (freed with HeapFree) and, in placed, their hash and stamp.
static BYTE *Load(HANDLE file, Placed *placed)
{
    if (!Stamp(file, placed) || placed->size == 0 || placed->size > 64 * 1024 * 1024) {
        return NULL;
    }
    DWORD size = (DWORD)placed->size, got = 0;
    BYTE *data = HeapAlloc(GetProcessHeap(), 0, size);
    LARGE_INTEGER start = {0};
    if (data && (!SetFilePointerEx(file, start, NULL, FILE_BEGIN) || !ReadFile(file, data, size, &got, NULL) ||
                 got != size || BCryptHash(BCRYPT_SHA256_ALG_HANDLE, NULL, 0, data, size, placed->hash, 32) != 0)) {
        HeapFree(GetProcessHeap(), 0, data);
        data = NULL;
    }
    return data;
}

static void Path(wchar_t *path, const wchar_t *folder, const wchar_t *name, const wchar_t *suffix)
{
    wcscpy_s(path, PATH_LEN, folder);
    wcscat_s(path, PATH_LEN, L"\\");
    wcscat_s(path, PATH_LEN, name);
    wcscat_s(path, PATH_LEN, suffix);
}

// 1 for a 32-bit x86 exe, 2 for an x64 one (ARM64EC too), 0 for anything else.
int D3d11GameKind(const wchar_t *exe)
{
    HANDLE file = OpenPlain(exe, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
    if (file == INVALID_HANDLE_VALUE) {
        return 0;
    }
    BYTE head[0x40], pe[6];
    DWORD got = 0;
    LARGE_INTEGER at = {0};
    int kind = 0;
    if (ReadFile(file, head, sizeof(head), &got, NULL) && got == sizeof(head) && head[0] == 'M' && head[1] == 'Z') {
        memcpy(&at.LowPart, head + 0x3C, 4);
        if (SetFilePointerEx(file, at, NULL, FILE_BEGIN) && ReadFile(file, pe, sizeof(pe), &got, NULL) &&
            got == sizeof(pe) && memcmp(pe, "PE\0\0", 4) == 0) {
            WORD machine = (WORD)(pe[4] | (pe[5] << 8));
            kind = machine == IMAGE_FILE_MACHINE_I386 ? 1 : machine == IMAGE_FILE_MACHINE_AMD64 ? 2 : 0;
        }
    }
    CloseHandle(file);
    return kind;
}

// VitaControl's own d3d11\dxvk (kind 1) or d3d11\dxvk64 (kind 2).
static BOOL SourceDir(wchar_t *dir, DWORD kind)
{
    if (!Source[0]) {
        GetModuleFileNameW(NULL, Source, MAX_PATH);
        wchar_t *slash = wcsrchr(Source, L'\\');
        if (!slash || slash - Source > MAX_PATH - 16) {
            Source[0] = 0;
            return FALSE;
        }
        lstrcpyW(slash, SOURCE_DIR);
    }
    if (kind != 1 && kind != 2) {
        return FALSE;
    }
    wcscpy_s(dir, PATH_LEN, Source);
#ifdef D3D12_GAMES
    if (kind == 2) {
        wcscpy_s(wcsrchr(dir, L'\\'), 5, L"\\x64");
    }
#else
    if (kind == 2) {
        wcscat_s(dir, PATH_LEN, L"64");
    }
#endif
    return TRUE;
}

static BYTE *LoadSource(int i, DWORD kind, Placed *placed)
{
    wchar_t path[PATH_LEN], dir[PATH_LEN];
    if (!SourceDir(dir, kind)) {
        return NULL;
    }
    Path(path, dir, Names[i], L"");
    HANDLE file = OpenPlain(path, GENERIC_READ, FILE_SHARE_READ);
    BYTE *data = file != INVALID_HANDLE_VALUE ? Load(file, placed) : NULL;
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
    }
    return data;
}

static BOOL HaveSource(DWORD kind)
{
    for (int i = 0; i < FILES; ++i) {
        wchar_t path[PATH_LEN], dir[PATH_LEN];
        if (!SourceDir(dir, kind)) {
            return FALSE;
        }
        Path(path, dir, Names[i], L"");
        if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) {
            return FALSE;
        }
    }
    return TRUE;
}

typedef enum { NONE, OURS, FOREIGN, UNREADABLE } Found;

// What is at folder\Names[i]. Ours: what the record says VitaControl put there.
static Found Look(const wchar_t *folder, int i, const Placed *ours, BOOL thorough)
{
    static const Placed nothing;
    wchar_t path[PATH_LEN];
    Path(path, folder, Names[i], L"");
    HANDLE file = OpenPlain(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE);
    if (file == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND ? NONE : error == ERROR_CANT_ACCESS_FILE ? FOREIGN : UNREADABLE;
    }
    Placed now = {0};
    Found found = UNREADABLE;
    if (memcmp(ours, &nothing, sizeof(nothing)) == 0) {
        found = FOREIGN;
    } else if (Stamp(file, &now)) {
        if (!thorough && now.size == ours->size && now.written == ours->written) {
            found = OURS;
        } else if (now.size != ours->size) {
            found = FOREIGN;
        } else {
            BYTE *data = Load(file, &now);
            if (data) {
                found = memcmp(now.hash, ours->hash, 32) == 0 ? OURS : FOREIGN;
                HeapFree(GetProcessHeap(), 0, data);
            }
        }
    }
    CloseHandle(file);
    return found;
}

// A DLL a running program has loaded cannot be opened for writing.
static BOOL Busy(const wchar_t *folder, int i)
{
    wchar_t path[PATH_LEN];
    Path(path, folder, Names[i], L"");
    HANDLE file = OpenPlain(path, GENERIC_WRITE | DELETE, 0);
    if (file == INVALID_HANDLE_VALUE) {
        return GetLastError() != ERROR_FILE_NOT_FOUND;
    }
    CloseHandle(file);
    return FALSE;
}

// Deletes folder\Names[i] if it is still what the record says; gone or not ours is fine too.
static BOOL Take(const wchar_t *folder, int i, const Placed *ours)
{
    wchar_t path[PATH_LEN];
    Path(path, folder, Names[i], L"");
    HANDLE file = OpenPlain(path, GENERIC_READ | DELETE, FILE_SHARE_READ);
    if (file == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_CANT_ACCESS_FILE;
    }
    Placed now;
    if (Stamp(file, &now) && now.size != ours->size) {
        CloseHandle(file);
        return TRUE;
    }
    BYTE *data = Load(file, &now);
    BOOL ok = data != NULL;
    if (data && memcmp(now.hash, ours->hash, 32) == 0) {
        FILE_DISPOSITION_INFO gone = {TRUE};
        ok = SetFileInformationByHandle(file, FileDispositionInfo, &gone, sizeof(gone));
    }
    if (data) {
        HeapFree(GetProcessHeap(), 0, data);
    }
    CloseHandle(file);
    return ok;
}

// Writes data to a new file beside the target, then renames it there. replace:
// the target is ours and may go; else an existing target makes this fail.
static BOOL Put(const wchar_t *folder, int i, const BYTE *data, Placed *placed, BOOL replace)
{
    wchar_t fresh[PATH_LEN], path[PATH_LEN];
    Path(fresh, folder, Names[i], FRESH);
    Path(path, folder, Names[i], L"");
    HANDLE file = CreateFileW(fresh, GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_EXISTS) {
        // Left by a crash or a power cut: only VitaControl uses this name. A link is removed, not followed.
        DeleteFileW(fresh);
        file = CreateFileW(fresh, GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    }
    if (file == INVALID_HANDLE_VALUE) {
        return FALSE;
    }
    DWORD size = (DWORD)placed->size, wrote = 0;
    BOOL ok = WriteFile(file, data, size, &wrote, NULL) && wrote == size && FlushFileBuffers(file);
    if (ok) {
        BYTE buffer[sizeof(FILE_RENAME_INFO) + PATH_LEN * sizeof(wchar_t)] = {0};
        FILE_RENAME_INFO *info = (FILE_RENAME_INFO *)buffer;
        info->ReplaceIfExists = (BOOLEAN)replace;
        info->FileNameLength = (DWORD)(wcslen(path) * sizeof(wchar_t));
        memcpy(info->FileName, path, info->FileNameLength);
        ok = SetFileInformationByHandle(file, FileRenameInfo, info, sizeof(buffer)) && Stamp(file, placed);
    }
    if (!ok) {
        FILE_DISPOSITION_INFO gone = {TRUE};
        SetFileInformationByHandle(file, FileDispositionInfo, &gone, sizeof(gone));
    }
    CloseHandle(file);
    return ok;
}

static volatile LONG Warming;      // threads at work

// Windows scans a program file when it is first loaded as one, not when it is written: about half a
// minute for DXVK's 32-bit files, which the game's first start would spend waiting. So the new files
// are mapped once in the background (their code never runs here).
static DWORD WINAPI WarmThread(void *folder)
{
    for (int i = 0; i < FILES; ++i) {
        wchar_t path[PATH_LEN];
        Path(path, folder, Names[i], L"");
        HMODULE mapped = LoadLibraryExW(path, NULL, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
        if (mapped) {
            FreeLibrary(mapped);
        }
    }
    HeapFree(GetProcessHeap(), 0, folder);
    InterlockedDecrement(&Warming);
    return 0;
}

static void Warm(const wchar_t *folder)
{
    if (Testing) {
        return;                            // d3d11test looks at the files right away
    }
    SIZE_T size = (wcslen(folder) + 1) * sizeof(wchar_t);
    wchar_t *copy = HeapAlloc(GetProcessHeap(), 0, size);
    if (copy) {
        memcpy(copy, folder, size);
        InterlockedIncrement(&Warming);
        HANDLE thread = CreateThread(NULL, 0, WarmThread, copy, 0, NULL);
        if (thread) {
            SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL);
            CloseHandle(thread);
        } else {
            InterlockedDecrement(&Warming);
            HeapFree(GetProcessHeap(), 0, copy);
        }
    }
}

#ifdef D3D12_GAMES
void D3d11GameWarmWait(DWORD seconds)
{
    const ULONGLONG end = GetTickCount64() + (ULONGLONG)seconds * 1000;
    while (InterlockedCompareExchange(&Warming, 0, 0) != 0 && GetTickCount64() < end) {
        Sleep(50);
    }
}
#endif

// ---- Records ----------------------------------------------------------------

static BOOL RecordGet(const wchar_t *folder, Record *record)
{
    DWORD size = sizeof(*record);
    if (RegGetValueW(Hive, Key, folder, RRF_RT_REG_BINARY, NULL, record, &size) == ERROR_SUCCESS &&
        size == sizeof(*record) && record->version == RECORD_VERSION) {
        return TRUE;
    }
    ZeroMemory(record, sizeof(*record));
    record->version = RECORD_VERSION;
    return FALSE;
}

static BOOL RecordPut(const wchar_t *folder, const Record *record)
{
    return RegSetKeyValueW(Hive, Key, folder, REG_BINARY, record, sizeof(*record)) == ERROR_SUCCESS;
}

// The folder of an exe, as its real path (links resolved). FALSE if it is
// missing, on a network drive or under the Windows folder.
static BOOL Folder(const wchar_t *exe, wchar_t *folder)
{
    wchar_t given[PATH_LEN], real[PATH_LEN], windows[MAX_PATH];
    if (wcslen(exe) >= PATH_LEN) {
        return FALSE;
    }
    wcscpy_s(given, PATH_LEN, exe);
    wchar_t *slash = wcsrchr(given, L'\\');
    if (!slash || slash == given) {
        return FALSE;
    }
    slash[1] = 0;
    HANDLE dir = CreateFileW(given, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                             OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (dir == INVALID_HANDLE_VALUE) {
        return FALSE;
    }
    DWORD length = GetFinalPathNameByHandleW(dir, real, PATH_LEN, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(dir);
    // "\\?\C:\Games\Name"; a network path is "\\?\UNC\...". Room is left for the file names.
    if (length < 7 || length > PATH_LEN - 48 || wcsncmp(real, L"\\\\?\\", 4) != 0 || real[5] != L':') {
        return FALSE;
    }
    wcscpy_s(folder, PATH_LEN, real + 4);
    size_t end = wcslen(folder);
    if (folder[end - 1] == L'\\') {
        folder[end - 1] = 0;
    }
    UINT w = GetSystemWindowsDirectoryW(windows, MAX_PATH);
    return w == 0 || _wcsnicmp(folder, windows, w) != 0 || (folder[w] != 0 && folder[w] != L'\\');
}

// ---- Making a folder match its record ---------------------------------------

static BOOL Remove(const wchar_t *folder, const Record *record)
{
    // All or nothing: DXVK's d3d11.dll with Windows' dxgi.dll would not start.
    for (int i = 0; i < FILES; ++i) {
        if (Look(folder, i, &record->file[i], FALSE) == OURS && Busy(folder, i)) {
            return FALSE;
        }
    }
    BOOL ok = TRUE;
    for (int i = 0; i < FILES; ++i) {
        ok &= Take(folder, i, &record->file[i]);
    }
    return ok;
}

// Puts DXVK's files in place. FALSE: another program's file is there, or the game is running.
static BOOL Place(const wchar_t *folder, Record *record)
{
    BYTE *data[FILES] = {0};
    Placed wanted[FILES] = {0};
    Found found[FILES];
    BOOL ok = TRUE, change = FALSE;
    for (int i = 0; ok && i < FILES; ++i) {
        found[i] = Look(folder, i, &record->file[i], FALSE);
        data[i] = LoadSource(i, record->wanted, &wanted[i]);
        BOOL same = data[i] && found[i] == OURS && memcmp(wanted[i].hash, record->file[i].hash, 32) == 0;
        ok = data[i] && (found[i] == NONE || found[i] == OURS) && (same || found[i] == NONE || !Busy(folder, i));
        if (same) {
            HeapFree(GetProcessHeap(), 0, data[i]);
            data[i] = NULL;
        } else {
            change = TRUE;
        }
    }
    Record before = *record;
    for (int i = 0; ok && change && i < FILES; ++i) {
        if (!data[i]) {
            continue;
        }
        // The record goes first, so that a file is never there without being known as ours.
        // An old file of ours is taken away before that, while the record still knows it.
        ok = found[i] != OURS || Take(folder, i, &record->file[i]);
        if (ok) {
            record->file[i] = wanted[i];
            ok = RecordPut(folder, record) && Put(folder, i, data[i], &record->file[i], FALSE) &&
                 RecordPut(folder, record);
        }
    }
    if (!ok && change && memcmp(&before, record, sizeof(before)) != 0) {
        Remove(folder, record);   // no half set: the game goes back to Windows' files until the next try
    } else if (ok && change) {
        Warm(folder);
    }
    for (int i = 0; i < FILES; ++i) {
        if (data[i]) {
            HeapFree(GetProcessHeap(), 0, data[i]);
        }
    }
    return ok;
}

static BOOL Apply(const wchar_t *folder, Record *record)
{
    if (record->wanted) {
        return Place(folder, record);
    }
    // The record is kept while the files cannot be deleted, so that a later check finishes it.
    return Remove(folder, record) && RegDeleteKeyValueW(Hive, Key, folder) == ERROR_SUCCESS;
}

// ---- For the Graphics page --------------------------------------------------

int D3d11GameState(const wchar_t *exe)
{
    wchar_t folder[PATH_LEN];
    Record record;
    if (!Folder(exe, folder)) {
        return D3D11_NO_FOLDER;
    }
    BOOL known = RecordGet(folder, &record);
    DWORD kind = (DWORD)D3d11GameKind(exe);
    if (known && record.wanted && kind && record.wanted != kind) {
        return D3D11_FOREIGN;              // in place for a program of the other kind in this folder
    }
    int there = 0;
    for (int i = 0; i < FILES; ++i) {
        Found found = Look(folder, i, &record.file[i], FALSE);
        if (found == FOREIGN) {
            return D3D11_FOREIGN;
        }
        there += found == OURS;
    }
    if (known && !record.wanted) {
        return D3D11_OFF_LATER;
    }
    if (!known) {
        return HaveSource(kind) ? D3D11_OFF : D3D11_NO_FILES;
    }
    return there == FILES ? D3D11_ON : D3D11_ON_LATER;
}

BOOL D3d11GameWanted(const wchar_t *exe)
{
    wchar_t folder[PATH_LEN];
    Record record;
    DWORD kind = (DWORD)D3d11GameKind(exe);
    return Folder(exe, folder) && RecordGet(folder, &record) && record.wanted && (!kind || record.wanted == kind);
}

BOOL D3d11GameSet(const wchar_t *exe, BOOL on)
{
    wchar_t folder[PATH_LEN];
    Record record;
    if (!Folder(exe, folder)) {
        return FALSE;
    }
    BOOL known = RecordGet(folder, &record);
    DWORD kind = (DWORD)D3d11GameKind(exe);
    if (!on && !known) {
        return TRUE;
    }
    if (on && (!kind || (known && record.wanted && record.wanted != kind))) {
        return FALSE;                      // not a program DXVK's files fit, or the folder has the other set
    }
    if (on && !known) {
        // Nothing is noted, let alone written, beside another program's files.
        for (int i = 0; i < FILES; ++i) {
            if (Look(folder, i, &record.file[i], FALSE) != NONE) {
                return FALSE;
            }
        }
        if (!HaveSource(kind)) {
            return FALSE;
        }
    }
    record.wanted = on ? kind : 0;
    if (!RecordPut(folder, &record)) {
        return FALSE;
    }
    BOOL ok = Apply(folder, &record);
    if (on && !known && !ok) {
        // A first try that fails (a write-protected card, say) leaves nothing behind.
        record.wanted = 0;
        RecordPut(folder, &record);
        Apply(folder, &record);
    }
    return ok;
}

// off: turn it off everywhere; else make every folder match its record.
static BOOL ForAll(BOOL off)
{
    HKEY key;
    LONG status = RegOpenKeyExW(Hive, Key, 0, KEY_QUERY_VALUE, &key);
    if (status != ERROR_SUCCESS) {
        return status == ERROR_FILE_NOT_FOUND;
    }
    BOOL all = TRUE;
    // From the last to the first: a value deleted on the way does not move the ones still to come.
    DWORD count = 0;
    RegQueryInfoKeyW(key, NULL, NULL, NULL, NULL, NULL, NULL, &count, NULL, NULL, NULL, NULL);
    while (count-- > 0) {
        wchar_t folder[PATH_LEN], exe[PATH_LEN + 2], now[PATH_LEN];
        DWORD length = ARRAYSIZE(folder);
        Record record;
        if (RegEnumValueW(key, count, folder, &length, NULL, NULL, NULL, NULL) != ERROR_SUCCESS ||
            !RecordGet(folder, &record)) {
            continue;
        }
        if (off && record.wanted) {
            record.wanted = 0;
            RecordPut(folder, &record);
        }
        // The folder must still be what was recorded: a card may be out, or a link put in its place.
        wcscpy_s(exe, ARRAYSIZE(exe), folder);
        wcscat_s(exe, ARRAYSIZE(exe), L"\\");
        if (Folder(exe, now) && _wcsicmp(now, folder) == 0) {
            all &= Apply(folder, &record);
        } else {
            all = FALSE;
        }
    }
    RegCloseKey(key);
    return all;
}

BOOL D3d11GameRepair(void)
{
    return ForAll(FALSE);
}

BOOL D3d11GameClearAll(void)
{
    return ForAll(TRUE);
}

#ifdef D3D12_GAMES
BOOL D3d11GameFolder(const wchar_t *exe, wchar_t *folder)
{
    return Folder(exe, folder);
}

BOOL D3d11GameRecord(DWORD index, wchar_t *folder)
{
    HKEY key;
    DWORD length = PATH_LEN;
    if (RegOpenKeyExW(Hive, Key, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return FALSE;
    }
    BOOL ok = RegEnumValueW(key, index, folder, &length, NULL, NULL, NULL, NULL) == ERROR_SUCCESS;
    RegCloseKey(key);
    return ok;
}

void D3d11GameForget(const wchar_t *folder)
{
    RegDeleteKeyValueW(Hive, Key, folder);
}
#endif
