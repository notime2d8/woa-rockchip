// SPDX-License-Identifier: GPL-2.0-only
// Direct3D 9 and 8 through DXVK for 32-bit programs, and Direct3D 9 for x64 ones.
//
// The Mali user-mode driver has no Direct3D 9 driver interface, so Windows'
// own d3d9.dll finds no device (D3DERR_NOTAVAILABLE) and every Direct3D 9
// game fails. With the switch on, C:\Windows\SysWOW64\d3d9.dll and d3d8.dll
// are DXVK's 32-bit builds, which draw through the Vulkan driver.
//
// Files, all in VitaControl's folder:
//   d3d9\dxvk\d3d9.dll, d3d8.dll      DXVK, shipped with VitaControl
//   d3d9\windows\d3d9.dll, d3d8.dll   Windows' own, saved before the first swap
//   d3d9\windows-chpe\d3d9.dll        Windows' SyChpe32 build, moved out while on
// On ARM64, 32-bit programs load C:\Windows\SyChpe32\d3d9.dll (an x86 build made
// for the emulator) before SysWOW64's, so with the switch on that one is moved
// here and SysWOW64's DXVK copy is what loads; off, it goes back.
// System32\d3d9.dll serves x64 and ARM64 programs alike. With the switch on it is
// one ARM64X file (d3d9\dxvk64\d3d9.dll) that is DXVK for x64 programs and only
// hands ARM64 programs on to Windows' own, kept beside it as d3d9_windows.dll:
// Windows' own programs go on as before. Never put in place without that copy.
// If Windows' copies there are missing, they come from the component store
// (C:\Windows\WinSxS\wow64_microsoft-windows-directx-direct3d*).
//
// The wanted state is HKLM\SOFTWARE\VitaControl D3dDxvk (missing = on).
// D3dSwapRepair() makes SysWOW64 match it: at start, every 10 minutes and
// whenever the Graphics page is built, so a file replaced or deleted by
// anything else is put back. A file in use is renamed aside, never
// overwritten in place; the leftovers go at a later check.
//
// Built with DXVK_SWAP it is DxvkSwap.exe, the same for boards without
// VitaControl (RK3588): the files are then in DxvkSwap's own folder, the state
// in HKLM\SOFTWARE\DxvkSwap, and a task runs it at every start.
//   DxvkSwap.exe         make SysWOW64 match the wanted state
//   DxvkSwap.exe --on    DXVK from now on
//   DxvkSwap.exe --off   Windows' own files again

#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <wchar.h>
#include <stdio.h>
#ifdef DXVK_SWAP
#define APP L"DxvkSwap"
#define APP_TAG L".dxvkswap"
BOOL D3dSwapRepair(void);
BOOL DxvkConfigApply(void);
#else
#include "vitacontrol.h"
#define APP L"VitaControl"
#define APP_TAG L".vitacontrol"
#endif

#define D3D_KEY L"SOFTWARE\\" APP
#define D3D_VALUE L"D3dDxvk"
#define SYSWOW L"C:\\Windows\\SysWOW64\\"
#define SYSTEM L"C:\\Windows\\System32\\"
#define WINDOWS64 L"d3d9_windows.dll"      // the name the ARM64X file forwards to
#define OLD_TAG APP_TAG L"-old"
#define ENV_KEY L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment"

static const wchar_t *const Names[] = {L"d3d9.dll", L"d3d8.dll"};

static BOOL Privileges(void)
{
    static int done;
    if (done) {
        return done > 0;
    }
    HANDLE token;
    done = -1;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        return FALSE;
    }
    static const wchar_t *const names[] = {L"SeRestorePrivilege", L"SeBackupPrivilege", L"SeTakeOwnershipPrivilege"};
    BOOL ok = TRUE;
    for (int i = 0; i < (int)ARRAYSIZE(names); ++i) {
        TOKEN_PRIVILEGES tp = {.PrivilegeCount = 1};
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        ok &= LookupPrivilegeValueW(NULL, names[i], &tp.Privileges[0].Luid) &&
              AdjustTokenPrivileges(token, FALSE, &tp, 0, NULL, NULL) && GetLastError() == ERROR_SUCCESS;
    }
    CloseHandle(token);
    done = ok ? 1 : -1;
    return ok;
}

// VitaControl's own folder, with a trailing backslash.
static void OwnDir(wchar_t *dir)
{
    GetModuleFileNameW(NULL, dir, MAX_PATH);
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (slash) {
        slash[1] = 0;
    }
}

static BYTE *ReadAll(const wchar_t *path, DWORD *size)
{
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                              FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return NULL;
    }
    LARGE_INTEGER length;
    BYTE *data = NULL;
    if (GetFileSizeEx(file, &length) && length.QuadPart > 0 && length.QuadPart < 64 * 1024 * 1024) {
        data = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)length.QuadPart);
        DWORD got = 0;
        if (data && (!ReadFile(file, data, (DWORD)length.QuadPart, &got, NULL) || got != length.QuadPart)) {
            HeapFree(GetProcessHeap(), 0, data);
            data = NULL;
        }
        *size = (DWORD)length.QuadPart;
    }
    CloseHandle(file);
    return data;
}

static void FreeAll(BYTE *data)
{
    if (data) {
        HeapFree(GetProcessHeap(), 0, data);
    }
}

static BOOL SameFile(const wchar_t *a, const wchar_t *b)
{
    DWORD sa = 0, sb = 0;
    BYTE *da = ReadAll(a, &sa), *db = da ? ReadAll(b, &sb) : NULL;
    BOOL same = da && db && sa == sb && memcmp(da, db, sa) == 0;
    FreeAll(da);
    FreeAll(db);
    return same;
}

// Writes data to path (created or truncated), even where only TrustedInstaller may write.
static BOOL WriteAll(const wchar_t *path, const BYTE *data, DWORD size)
{
    HANDLE file = CreateFileW(path, GENERIC_WRITE | DELETE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return FALSE;
    }
    DWORD wrote = 0;
    BOOL ok = WriteFile(file, data, size, &wrote, NULL) && wrote == size && FlushFileBuffers(file);
    if (!ok) {
        FILE_DISPOSITION_INFO gone = {TRUE};
        SetFileInformationByHandle(file, FileDispositionInfo, &gone, sizeof(gone));
    }
    CloseHandle(file);
    return ok;
}

static BOOL RenameTo(const wchar_t *from, const wchar_t *to)
{
    HANDLE file = CreateFileW(from, DELETE | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return FALSE;
    }
    BYTE buffer[sizeof(FILE_RENAME_INFO) + MAX_PATH * sizeof(wchar_t)] = {0};
    FILE_RENAME_INFO *info = (FILE_RENAME_INFO *)buffer;
    info->ReplaceIfExists = TRUE;
    info->FileNameLength = (DWORD)(wcslen(to) * sizeof(wchar_t));
    memcpy(info->FileName, to, info->FileNameLength);
    BOOL ok = SetFileInformationByHandle(file, FileRenameInfo, info, sizeof(buffer));
    CloseHandle(file);
    return ok;
}

static BOOL DeleteNow(const wchar_t *path)
{
    HANDLE file = CreateFileW(path, DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                              OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return GetLastError() == ERROR_FILE_NOT_FOUND;
    }
    FILE_DISPOSITION_INFO gone = {TRUE};
    BOOL ok = SetFileInformationByHandle(file, FileDispositionInfo, &gone, sizeof(gone));
    CloseHandle(file);
    return ok;
}

// Leftovers of earlier swaps that were in use then.
static void DeleteLeftovers(void)
{
    static const wchar_t *const dirs[] = {SYSWOW, SYSTEM, L"C:\\Windows\\SyChpe32\\"};
    for (int i = 0; i < (int)ARRAYSIZE(dirs); ++i) {
        WIN32_FIND_DATAW found;
        wchar_t pattern[MAX_PATH];
        wsprintfW(pattern, L"%sd3d*.dll" OLD_TAG L"*", dirs[i]);
        HANDLE find = FindFirstFileW(pattern, &found);
        if (find == INVALID_HANDLE_VALUE) {
            continue;
        }
        do {
            wchar_t path[MAX_PATH];
            wsprintfW(path, L"%s%s", dirs[i], found.cFileName);
            DeleteNow(path);
        } while (FindNextFileW(find, &found));
        FindClose(find);
    }
}

// Puts source's contents at dir\name, renaming the old file aside first.
static BOOL Install(const wchar_t *source, const wchar_t *dir, const wchar_t *name)
{
    DWORD size = 0;
    BYTE *data = ReadAll(source, &size);
    if (!data) {
        return FALSE;
    }
    wchar_t target[MAX_PATH], fresh[MAX_PATH], old[MAX_PATH];
    wsprintfW(target, L"%s%s", dir, name);
    wsprintfW(fresh, L"%s%s" APP_TAG L"-new", dir, name);
    wsprintfW(old, L"%s%s" OLD_TAG L"%lu", dir, name, GetTickCount());
    BOOL ok = WriteAll(fresh, data, size);
    FreeAll(data);
    if (ok) {
        BOOL had = GetFileAttributesW(target) != INVALID_FILE_ATTRIBUTES;
        if (had && !RenameTo(target, old)) {
            DeleteNow(fresh);
            return FALSE;
        }
        ok = RenameTo(fresh, target);
        if (!ok) {
            if (had) {
                RenameTo(old, target);
            }
            DeleteNow(fresh);
        } else if (had) {
            DeleteNow(old);   // fails while a program has it loaded: removed at a later check
        }
    }
    return ok;
}

static BOOL IsMicrosoft(const wchar_t *path)
{
    DWORD handle = 0, size = GetFileVersionInfoSizeW(path, &handle);
    BOOL yes = FALSE;
    BYTE *info = size ? HeapAlloc(GetProcessHeap(), 0, size) : NULL;
    if (info && GetFileVersionInfoW(path, 0, size, info)) {
        wchar_t *company = NULL;
        UINT length = 0;
        struct { WORD language, codepage; } *translation = NULL;
        if (VerQueryValueW(info, L"\\VarFileInfo\\Translation", (void **)&translation, &length) && length >= 4) {
            wchar_t query[64];
            wsprintfW(query, L"\\StringFileInfo\\%04x%04x\\CompanyName", translation->language, translation->codepage);
            yes = VerQueryValueW(info, query, (void **)&company, &length) && company &&
                  wcsstr(company, L"Microsoft") != NULL;
        }
    }
    if (info) {
        HeapFree(GetProcessHeap(), 0, info);
    }
    return yes;
}

// Windows' own file is at path, and not the DXVK copy mine.
static BOOL IsWindowsOwn(const wchar_t *path, const wchar_t *mine)
{
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES && IsMicrosoft(path) && !SameFile(path, mine);
}

// The newest copy of name in the component store, from components whose folder starts with one of the prefixes.
static BOOL StoreCopy(const wchar_t *const *prefixes, const wchar_t *name, wchar_t *path);

// Windows' own copy of name: VitaControl's saved one, else the component store's.
static BOOL WindowsCopy(const wchar_t *name, wchar_t *path)
{
    OwnDir(path);
    lstrcatW(path, L"d3d9\\windows\\");
    lstrcatW(path, name);
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES && IsMicrosoft(path)) {
        return TRUE;
    }
    // 32-bit components only: arm64.x86_ (d3d9 on ARM64), x86_ (d3d8), wow64_.
    static const wchar_t *const prefixes[] = {L"arm64.x86_", L"x86_", L"wow64_", NULL};
    return StoreCopy(prefixes, name, path);
}

static BOOL StoreCopy(const wchar_t *const *prefixes, const wchar_t *name, wchar_t *path)
{
    WIN32_FIND_DATAW found;
    HANDLE find = FindFirstFileW(L"C:\\Windows\\WinSxS\\*microsoft-windows-directx-direct3d*", &found);
    BOOL got = FALSE;
    wchar_t best[MAX_PATH] = L"";
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const wchar_t *const *prefix = prefixes;
            while (*prefix && wcsncmp(found.cFileName, *prefix, wcslen(*prefix)) != 0) {
                ++prefix;
            }
            if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !*prefix) {
                continue;
            }
            wchar_t candidate[MAX_PATH];
            wsprintfW(candidate, L"C:\\Windows\\WinSxS\\%s\\%s", found.cFileName, name);
            // The newest version sorts last within one component name.
            if (GetFileAttributesW(candidate) != INVALID_FILE_ATTRIBUTES && IsMicrosoft(candidate) &&
                lstrcmpiW(candidate, best) > 0) {
                lstrcpyW(best, candidate);
                got = TRUE;
            }
        } while (FindNextFileW(find, &found));
        FindClose(find);
    }
    if (got) {
        lstrcpyW(path, best);
    }
    return got;
}

static void DxvkCopy(const wchar_t *name, wchar_t *path)
{
    OwnDir(path);
    lstrcatW(path, L"d3d9\\dxvk\\");
    lstrcatW(path, name);
}

// VitaControl's ARM64X d3d9.dll. FALSE when it is not shipped.
static BOOL Dxvk64(wchar_t *path)
{
    OwnDir(path);
    lstrcatW(path, L"d3d9\\dxvk64\\d3d9.dll");
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

// System32's d3d9.dll. Windows' own is copied to WINDOWS64 before it is replaced, and again after an update.
static BOOL Repair64(BOOL on)
{
    static const wchar_t target[] = SYSTEM L"d3d9.dll", keep[] = SYSTEM WINDOWS64;
    static const wchar_t *const prefixes[] = {L"arm64_", NULL};
    wchar_t mine[MAX_PATH], store[MAX_PATH];
    BOOL have = Dxvk64(mine);
    if (IsWindowsOwn(target, mine)) {
        if (!on || !have) {
            return TRUE;
        }
        if (!SameFile(target, keep) && !Install(target, SYSTEM, WINDOWS64)) {
            return FALSE;
        }
    } else if (!IsMicrosoft(keep) && (!StoreCopy(prefixes, L"d3d9.dll", store) || !Install(store, SYSTEM, WINDOWS64))) {
        return FALSE;                      // neither place has Windows' file
    }
    if (on && have) {
        return SameFile(mine, target) || Install(mine, SYSTEM, L"d3d9.dll");
    }
    return Install(keep, SYSTEM, L"d3d9.dll");
}

BOOL D3dSwapWanted(void)
{
    DWORD value = 1, size = sizeof(value);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, D3D_KEY, D3D_VALUE, RRF_RT_REG_DWORD, NULL, &value, &size) != ERROR_SUCCESS) {
        value = 1;
    }
    return value != 0;
}

// 1: DXVK in place, 0: Windows' own, -1: neither (changed or missing), -2: DXVK's files missing here.
int D3dSwapState(void)
{
    int dxvk = 0, windows = 0;
    for (int i = 0; i < (int)ARRAYSIZE(Names); ++i) {
        wchar_t mine[MAX_PATH], target[MAX_PATH];
        DxvkCopy(Names[i], mine);
        if (GetFileAttributesW(mine) == INVALID_FILE_ATTRIBUTES) {
            return -2;
        }
        wsprintfW(target, SYSWOW L"%s", Names[i]);
        if (SameFile(mine, target)) {
            ++dxvk;
        } else if (IsWindowsOwn(target, mine)) {
            ++windows;
        }
    }
    wchar_t mine[MAX_PATH];
    int both = (int)ARRAYSIZE(Names);
    if (Dxvk64(mine)) {
        ++both;
        if (SameFile(mine, SYSTEM L"d3d9.dll")) {
            ++dxvk;
        } else if (IsWindowsOwn(SYSTEM L"d3d9.dll", mine)) {
            ++windows;
        }
    }
    BOOL chpe = GetFileAttributesW(L"C:\\Windows\\SyChpe32\\d3d9.dll") != INVALID_FILE_ATTRIBUTES;
    return dxvk == both && !chpe ? 1 : windows == both ? 0 : -1;
}

// Makes SysWOW64 and System32 match the wanted state. Returns TRUE when it does.
BOOL D3dSwapRepair(void)
{
    if (!Privileges()) {
        return FALSE;
    }
    BOOL on = D3dSwapWanted(), ok = TRUE;
    wchar_t dir[MAX_PATH];
    OwnDir(dir);
    lstrcatW(dir, L"d3d9\\windows");
    for (int i = 0; i < (int)ARRAYSIZE(Names); ++i) {
        wchar_t mine[MAX_PATH], theirs[MAX_PATH], target[MAX_PATH];
        DxvkCopy(Names[i], mine);
        wsprintfW(target, SYSWOW L"%s", Names[i]);
        // Save Windows' file before it is replaced, again after a Windows update brought a newer one.
        wchar_t saved[MAX_PATH];
        wsprintfW(saved, L"%s\\%s", dir, Names[i]);
        if (IsWindowsOwn(target, mine) && !SameFile(target, saved)) {
            CreateDirectoryW(dir, NULL);
            CopyFileW(target, saved, FALSE);
        }
        if (on) {
            if (GetFileAttributesW(mine) == INVALID_FILE_ATTRIBUTES) {
                ok = FALSE;
            } else if (!SameFile(mine, target)) {
                ok &= Install(mine, SYSWOW, Names[i]);
            }
        } else if (!IsWindowsOwn(target, mine)) {
            ok &= WindowsCopy(Names[i], theirs) && Install(theirs, SYSWOW, Names[i]);
        }
    }
    ok &= Repair64(on);
    // SyChpe32\d3d9.dll: absent while on, Windows' own while off.
    {
        wchar_t chpe[MAX_PATH], keep[MAX_PATH], keepDir[MAX_PATH];
        lstrcpyW(chpe, L"C:\\Windows\\SyChpe32\\d3d9.dll");
        OwnDir(keepDir);
        lstrcatW(keepDir, L"d3d9\\windows-chpe");
        wsprintfW(keep, L"%s\\d3d9.dll", keepDir);
        BOOL there = GetFileAttributesW(chpe) != INVALID_FILE_ATTRIBUTES;
        if (on && there) {
            if (IsMicrosoft(chpe) && !SameFile(chpe, keep)) {
                CreateDirectoryW(keepDir, NULL);
                CopyFileW(chpe, keep, FALSE);
            }
            wchar_t old[MAX_PATH];
            wsprintfW(old, L"C:\\Windows\\SyChpe32\\d3d9.dll" OLD_TAG L"%lu", GetTickCount());
            if (GetFileAttributesW(keep) == INVALID_FILE_ATTRIBUTES || !RenameTo(chpe, old)) {
                ok = FALSE;
            } else {
                DeleteNow(old);
            }
        } else if (!on && !there && GetFileAttributesW(keep) != INVALID_FILE_ATTRIBUTES) {
            DWORD size = 0;
            BYTE *data = ReadAll(keep, &size);
            ok &= data && WriteAll(chpe, data, size);
            FreeAll(data);
        }
    }
    DeleteLeftovers();
    ok &= DxvkConfigApply();
    // DXVK writes a log beside every program by default: not here.
    if (on && RegGetValueW(HKEY_LOCAL_MACHINE, ENV_KEY, L"DXVK_LOG_LEVEL", RRF_RT_REG_SZ, NULL, NULL, NULL) != ERROR_SUCCESS) {
        static const wchar_t none[] = L"none";
        if (RegSetKeyValueW(HKEY_LOCAL_MACHINE, ENV_KEY, L"DXVK_LOG_LEVEL", REG_SZ, none, sizeof(none)) == ERROR_SUCCESS) {
            DWORD_PTR result;
            SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"Environment", SMTO_ABORTIFHUNG, 2000, &result);
        }
    }
    return ok;
}

// The shared DXVK settings: one file for every program, named by the machine-wide
// DXVK_CONFIG_FILE (DXVK then reads it instead of a dxvk.conf beside the game).
#define DXVK_CONF L"C:\\ProgramData\\" APP L"\\dxvk.conf"
#define FPS_VALUE L"DxvkMaxFps"

int DxvkMaxFpsGet(void)
{
    DWORD value = 60, size = sizeof(value);   // missing = 60 fps
    if (RegGetValueW(HKEY_LOCAL_MACHINE, D3D_KEY, FPS_VALUE, RRF_RT_REG_DWORD, NULL, &value, &size) != ERROR_SUCCESS) {
        value = 60;
    }
    return (int)value;
}

static void SetEnv(const wchar_t *name, const wchar_t *value)
{
    wchar_t current[MAX_PATH] = L"";
    DWORD size = sizeof(current);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, ENV_KEY, name, RRF_RT_REG_SZ, NULL, current, &size) == ERROR_SUCCESS &&
        lstrcmpiW(current, value) == 0) {
        return;
    }
    if (RegSetKeyValueW(HKEY_LOCAL_MACHINE, ENV_KEY, name, REG_SZ, value,
                        (DWORD)((wcslen(value) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS) {
        DWORD_PTR result;
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"Environment", SMTO_ABORTIFHUNG, 2000, &result);
    }
}

// Full pipelines (dxvk.enableGraphicsPipelineLibrary = False): DXVK builds every pipeline
// whole, so the Vulkan driver compiles each pixel shader with its vertex shader and can
// leave out work the pair does not need, such as the clip-plane test every Direct3D 9
// vertex shader carries. Missing = on.
#define FULL_VALUE L"DxvkFullPipelines"

BOOL DxvkFullPipelinesGet(void)
{
    DWORD value = 1, size = sizeof(value);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, D3D_KEY, FULL_VALUE, RRF_RT_REG_DWORD, NULL, &value, &size) != ERROR_SUCCESS) {
        value = 1;
    }
    return value != 0;
}

// The folder and the file are what every program, elevated ones too, is sent to:
// only administrators may change them, and nothing planted there is followed.

static BOOL TrustedOwner(HANDLE handle)
{
    PSID owner = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    BOOL ok = GetSecurityInfo(handle, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION, &owner, NULL, NULL, NULL, &sd) ==
                  ERROR_SUCCESS && owner &&
              (IsWellKnownSid(owner, WinBuiltinAdministratorsSid) || IsWellKnownSid(owner, WinLocalSystemSid));
    LocalFree(sd);
    return ok;
}

// Opens dxvk.conf's folder, made or closed to other users first. NULL when it is
// a link or somebody else's. While the handle is open it cannot be replaced.
static HANDLE ConfFolder(void)
{
    static const wchar_t path[] = L"C:\\ProgramData\\" APP;
    const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE, flags = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT;
    PSECURITY_DESCRIPTOR sd = NULL, now = NULL;
    // Administrators and SYSTEM: everything; Users: read. Nothing from ProgramData, where Users may add files.
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)", SDDL_REVISION_1, &sd, NULL)) {
        return NULL;
    }
    SECURITY_ATTRIBUTES attributes = {sizeof(attributes), sd, FALSE};
    CreateDirectoryW(path, &attributes);
    BY_HANDLE_FILE_INFORMATION info;
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision;
    HANDLE folder = CreateFileW(path, READ_CONTROL | FILE_READ_ATTRIBUTES | FILE_LIST_DIRECTORY, share, NULL,
                                OPEN_EXISTING, flags, NULL);
    BOOL ok = folder != INVALID_HANDLE_VALUE && GetFileInformationByHandle(folder, &info) &&
              (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
              !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && TrustedOwner(folder) &&
              GetSecurityInfo(folder, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, NULL, NULL, &now) ==
                  ERROR_SUCCESS && GetSecurityDescriptorControl(now, &control, &revision);
    if (ok && !(control & SE_DACL_PROTECTED)) {
        // From an older version, with ProgramData's permissions.
        HANDLE change = CreateFileW(path, WRITE_DAC, share, NULL, OPEN_EXISTING, flags, NULL);
        ok = change != INVALID_HANDLE_VALUE &&
             SetKernelObjectSecurity(change, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, sd);
        if (change != INVALID_HANDLE_VALUE) {
            CloseHandle(change);
        }
    }
    LocalFree(now);
    LocalFree(sd);
    if (!ok && folder != INVALID_HANDLE_VALUE) {
        CloseHandle(folder);
    }
    return ok ? folder : NULL;
}

// dxvk.conf is an administrator's plain file with these contents.
static BOOL ConfSame(const char *text, DWORD length)
{
    char now[2048];
    DWORD got = 0;
    BY_HANDLE_FILE_INFORMATION info;
    HANDLE file = CreateFileW(DXVK_CONF, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                              FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return FALSE;
    }
    BOOL same = GetFileInformationByHandle(file, &info) &&
                !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
                info.nNumberOfLinks == 1 && info.nFileSizeHigh == 0 && info.nFileSizeLow == length &&
                length <= sizeof(now) && TrustedOwner(file) && ReadFile(file, now, length, &got, NULL) &&
                got == length && memcmp(now, text, length) == 0;
    CloseHandle(file);
    return same;
}

// Always a new file: the old one, or a link in its place, is deleted, never written through.
static BOOL ConfWrite(const char *text, DWORD length)
{
    FILE_DISPOSITION_INFO gone = {TRUE};
    HANDLE file = CreateFileW(DXVK_CONF, DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                              OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file != INVALID_HANDLE_VALUE) {
        SetFileInformationByHandle(file, FileDispositionInfo, &gone, sizeof(gone));
        CloseHandle(file);
    }
    file = CreateFileW(DXVK_CONF, GENERIC_WRITE | DELETE, 0, NULL, CREATE_NEW,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return FALSE;
    }
    DWORD wrote = 0;
    BOOL ok = WriteFile(file, text, length, &wrote, NULL) && wrote == length && FlushFileBuffers(file);
    if (!ok) {
        SetFileInformationByHandle(file, FileDispositionInfo, &gone, sizeof(gone));
    }
    CloseHandle(file);
    return ok;
}

// Writes the shared dxvk.conf when its contents change. TRUE when it is in place.
BOOL DxvkConfigApply(void)
{
    char text[2048];
#ifdef DXVK_SWAP
    // No frame cap and full texture filtering: these boards are desktop computers.
    snprintf(text, sizeof(text),
              "# Written by DxvkSwap: shared by every DXVK program (DXVK_CONFIG_FILE).\r\n"
              "# Edits here are replaced.\r\n"
              "\r\n"
              "%s", DxvkFullPipelinesGet()
                  ? "# Full pipelines: no fast pipeline libraries. A new scene may stutter the first\r\n"
                    "# time, but the driver compiles each pixel shader with its vertex shader.\r\n"
                    "dxvk.enableGraphicsPipelineLibrary = False\r\n"
                  : "");
#else
    int fps = DxvkMaxFpsGet();
    snprintf(text, sizeof(text),
              "# Written by VitaControl: shared by every DXVK program (DXVK_CONFIG_FILE).\r\n"
              "# Edits here are replaced; change these on VitaControl's Graphics tab.\r\n"
              "\r\n"
              "# The video memory Direct3D 9 games are told about. The Vita has 4 GB of RAM in all,\r\n"
              "# shared with Windows; DXVK's 4096 made games plan for more than there is.\r\n"
              "d3d9.maxAvailableMemory = 2048\r\n"
              "\r\n"
              "# Frame cap (0 = none): less heat and battery. 60 by default.\r\n"
              "dxvk.maxFrameRate = %d\r\n"
              "\r\n"
              "# No anisotropic filtering: cheaper texture sampling on the Mali; textures seen\r\n"
              "# at a slant are a little blurrier. Changes no game's behaviour.\r\n"
              "d3d9.samplerAnisotropy = 0\r\n"
              "d3d11.samplerAnisotropy = 0\r\n"
              "\r\n"
              "# What DXVK 3.2.1's Auto picks on this Mali Vulkan driver, stated outright:\r\n"
              "# tile-based GPU tuning (render pass ops, cached memory),\r\n"
              "dxvk.tilerMode = True\r\n"
              "# the fast multiply-by-zero emulation (the driver has no exact one),\r\n"
              "d3d9.floatEmulation = True\r\n"
              "# and no shader constants in device-local memory (it shares memory with the CPU).\r\n"
              "d3d9.deviceLocalConstantBuffers = False\r\n"
              "%s", fps,
              DxvkFullPipelinesGet()
                  ? "\r\n"
                    "# Full pipelines (Graphics tab): no fast pipeline libraries. A new scene may\r\n"
                    "# stutter the first time, but the driver compiles each pixel shader with its\r\n"
                    "# vertex shader and draws faster (Borderlands 2's menu: 18 -> 25 fps).\r\n"
                    "dxvk.enableGraphicsPipelineLibrary = False\r\n"
                  : "");
#endif
    DWORD length = (DWORD)lstrlenA(text);
    HANDLE folder = ConfFolder();
    BOOL ok = folder && (ConfSame(text, length) || ConfWrite(text, length));
    if (folder) {
        CloseHandle(folder);
    }
    if (ok) {
        SetEnv(L"DXVK_CONFIG_FILE", DXVK_CONF);
    }
    return ok;
}

BOOL DxvkMaxFpsSet(int fps)
{
    DWORD value = (DWORD)fps;
    if (RegSetKeyValueW(HKEY_LOCAL_MACHINE, D3D_KEY, FPS_VALUE, REG_DWORD, &value, sizeof(value)) != ERROR_SUCCESS) {
        return FALSE;
    }
    return DxvkConfigApply();
}

BOOL DxvkFullPipelinesSet(BOOL on)
{
    DWORD value = on ? 1 : 0;
    if (RegSetKeyValueW(HKEY_LOCAL_MACHINE, D3D_KEY, FULL_VALUE, REG_DWORD, &value, sizeof(value)) != ERROR_SUCCESS) {
        return FALSE;
    }
    return DxvkConfigApply();
}

BOOL D3dSwapSet(BOOL on)
{
    DWORD value = on ? 1 : 0;
    if (RegSetKeyValueW(HKEY_LOCAL_MACHINE, D3D_KEY, D3D_VALUE, REG_DWORD, &value, sizeof(value)) != ERROR_SUCCESS) {
        return FALSE;
    }
    return D3dSwapRepair();
}

#ifdef DXVK_SWAP
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, LPWSTR commandLine, int show)
{
    (void)instance, (void)previous, (void)show;
    if (wcsstr(commandLine, L"--on")) {
        return !D3dSwapSet(TRUE);
    }
    if (wcsstr(commandLine, L"--off")) {
        return !D3dSwapSet(FALSE);
    }
    return !D3dSwapRepair();
}
#endif
