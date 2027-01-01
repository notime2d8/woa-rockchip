/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Copyright (c) 2026, Notime2d8
 * Finds the eMMC: the disk whose controller runs an eMMC driver of ours. */
#include "internal.h"
#include <winioctl.h>
#include <initguid.h>
#include <cfgmgr32.h>
#include <devpkey.h>
#include <wchar.h>

/* The drivers of controllers that hold a soldered or plugged-in eMMC. */
static const WCHAR *const kControllers[] = { L"dwcsdhc" };

static HANDLE OpenForQuery(const WCHAR *path)
{
    return CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
}

/* Size, number and name of an open disk.  bus gets its STORAGE_BUS_TYPE. */
static BOOL Describe(HANDLE h, EMMC_DISK *disk, DWORD *bus)
{
    STORAGE_PROPERTY_QUERY query = { StorageDeviceProperty, PropertyStandardQuery, { 0 } };
    union { STORAGE_DEVICE_DESCRIPTOR d; char bytes[1024]; } u;
    union { DISK_GEOMETRY_EX g; char bytes[256]; } geometry;
    STORAGE_DEVICE_NUMBER number;
    DWORD got;
    char name[64] = "";
    size_t n = 0;

    ZeroMemory(&u, sizeof u);
    if (!DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof query, &u, sizeof u - 1, &got, NULL) ||
        !DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, &number, sizeof number, &got, NULL) ||
        !DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0, &geometry, sizeof geometry, &got, NULL) ||
        u.d.RemovableMedia) return FALSE;
    *bus = u.d.BusType;
    disk->number = number.DeviceNumber;
    disk->size = (UINT64)geometry.g.DiskSize.QuadPart;
    disk->sector = geometry.g.Geometry.BytesPerSector;
    const DWORD parts[] = { u.d.VendorIdOffset, u.d.ProductIdOffset };
    for (int i = 0; i < 2; i++) {
        if (!parts[i] || parts[i] >= sizeof u - 1 || !strncmp(u.bytes + parts[i], "VID:", 4)) continue;    /* a number, not a name */
        if (n && n < sizeof name - 1) name[n++] = ' ';
        for (const char *from = u.bytes + parts[i]; *from && n < sizeof name - 1; from++) name[n++] = *from >= 32 && *from < 127 ? *from : ' ';
        while (n && name[n - 1] == ' ') n--;
        name[n] = 0;
    }
    MultiByteToWideChar(CP_UTF8, 0, name, -1, disk->name, ARRAYSIZE(disk->name));
    return disk->size >= EMMC_LEAST && (disk->sector == 512 || disk->sector == 4096) && disk->size % disk->sector == 0;
}

/* The disk hangs on the card (service sdstor), and that on the controller. */
static BOOL OnEmmcController(const WCHAR *path)
{
    WCHAR id[MAX_DEVICE_ID_LEN], service[64];
    DEVPROPTYPE type;
    ULONG bytes = sizeof id;
    DEVINST node;

    if (CM_Get_Device_Interface_PropertyW(path, &DEVPKEY_Device_InstanceId, &type, (BYTE *)id, &bytes, 0) || type != DEVPROP_TYPE_STRING) return FALSE;
    if (CM_Locate_DevNodeW(&node, id, CM_LOCATE_DEVNODE_NORMAL)) return FALSE;
    for (int up = 0; up < 3 && !CM_Get_Parent(&node, node, 0); up++) {
        bytes = sizeof service;
        if (CM_Get_DevNode_PropertyW(node, &DEVPKEY_Device_Service, &type, (BYTE *)service, &bytes, 0) || type != DEVPROP_TYPE_STRING) continue;
        for (int i = 0; i < (int)ARRAYSIZE(kControllers); i++)
            if (!_wcsicmp(service, kControllers[i])) return TRUE;
    }
    return FALSE;
}

/* Whether a volume (\\?\Volume{...} without a backslash at the end) lies on this disk.  unknown is only ever set. */
static BOOL VolumeOnDisk(const WCHAR *volume, DWORD number, BOOL *unknown)
{
    union { VOLUME_DISK_EXTENTS e; char bytes[1024]; } u;
    DWORD got;
    BOOL on = FALSE;
    HANDLE h = OpenForQuery(volume);
    if (h == INVALID_HANDLE_VALUE) { *unknown = TRUE; return FALSE; }
    if (DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &u, sizeof u, &got, NULL))
        for (DWORD i = 0; i < u.e.NumberOfDiskExtents; i++) on |= u.e.Extents[i].DiskNumber == number;
    else {
        const DWORD error = GetLastError();    /* a reader without a card, a CD drive: no disk */
        if (error != ERROR_NOT_READY && error != ERROR_NO_MEDIA_IN_DRIVE && error != ERROR_INVALID_FUNCTION && error != ERROR_NOT_SUPPORTED) *unknown = TRUE;
    }
    CloseHandle(h);
    return on;
}

static void CutBackslash(WCHAR *text)
{
    const size_t n = wcslen(text);
    if (n && text[n - 1] == L'\\') text[n - 1] = 0;
}

int EmmcVolumes(DWORD number, WCHAR (*volumes)[64], int most, BOOL *unknown)
{
    WCHAR name[64];
    int count = 0;
    HANDLE find = FindFirstVolumeW(name, ARRAYSIZE(name));
    *unknown = find == INVALID_HANDLE_VALUE;
    if (*unknown) return 0;
    do {
        CutBackslash(name);
        if (VolumeOnDisk(name, number, unknown)) {
            if (count < most) wcscpy_s(volumes[count], 64, name);
            count++;
        }
    } while (FindNextVolumeW(find, name, ARRAYSIZE(name)));
    FindVolumeClose(find);
    return count;
}

BOOL EmmcPathOnDisk(const WCHAR *path, DWORD number, BOOL *known)
{
    WCHAR root[MAX_PATH], volume[64];
    *known = TRUE;
    if (number == MAXDWORD) return FALSE;    /* a test file */
    *known = GetVolumePathNameW(path, root, ARRAYSIZE(root));
    if (!*known || GetDriveTypeW(root) == DRIVE_REMOTE) return FALSE;
    *known = GetVolumeNameForVolumeMountPointW(root, volume, ARRAYSIZE(volume));
    if (!*known) return FALSE;
    CutBackslash(volume);
    BOOL unknown = FALSE;
    const BOOL on = VolumeOnDisk(volume, number, &unknown);
    *known = !unknown;
    return on;
}

/* Windows' folder, the partition it started from, or a paging file. */
static BOOL UsedByWindows(DWORD number, WCHAR (*volumes)[64], int count)
{
    WCHAR text[1024], device[MAX_PATH];
    DWORD bytes;
    BOOL known;

    if (!GetSystemWindowsDirectoryW(text, ARRAYSIZE(text)) || EmmcPathOnDisk(text, number, &known) || !known) return TRUE;
    bytes = sizeof text;
    if (!RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\Setup", L"SystemPartition", RRF_RT_REG_SZ, NULL, text, &bytes))
        for (int i = 0; i < count; i++)
            if (QueryDosDeviceW(volumes[i] + 4, device, ARRAYSIZE(device)) && !_wcsicmp(device, text)) return TRUE;
    ZeroMemory(text, sizeof text);
    bytes = sizeof text;
    if (!RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management", L"ExistingPageFiles",
                      RRF_RT_REG_MULTI_SZ, NULL, text, &bytes))
        for (const WCHAR *p = text; *p; p += wcslen(p) + 1)
            if (EmmcPathOnDisk(wcsncmp(p, L"\\??\\", 4) ? p : p + 4, number, &known) || !known) return TRUE;
    return FALSE;
}

/* Needs administrator rights; else FALSE. */
static BOOL HasOurWindows(const WCHAR *path)
{
    BYTE *first = VirtualAlloc(NULL, MB, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    DWORD got = 0;
    BOOL ours = FALSE;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        ours = first && ReadFile(h, first, MB, &got, NULL) && got == MB && GptIsWindows(first);
        CloseHandle(h);
    }
    if (first) VirtualFree(first, 0, MEM_RELEASE);
    return ours;
}

static void Usage(EMMC_DISK *disk)
{
    WCHAR (*volumes)[64] = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, EMMC_VOLUMES * sizeof *volumes), paths[512], root[72];
    DWORD got;
    disk->windows = TRUE;
    disk->letters[0] = 0;
    if (!volumes) return;
    const int count = EmmcVolumes(disk->number, volumes, EMMC_VOLUMES, &disk->unknown);
    disk->windows = count > EMMC_VOLUMES || UsedByWindows(disk->number, volumes, min(count, EMMC_VOLUMES));
    for (int i = 0; i < min(count, EMMC_VOLUMES); i++) {
        swprintf_s(root, ARRAYSIZE(root), L"%ls\\", volumes[i]);
        if (!GetVolumePathNamesForVolumeNameW(root, paths, ARRAYSIZE(paths), &got)) {
            if (GetLastError() != ERROR_MORE_DATA) continue;
            wcscpy_s(paths, ARRAYSIZE(paths), L"a folder");
        }
        CutBackslash(paths);
        if (!paths[0]) continue;
        if (disk->letters[0]) wcsncat_s(disk->letters, ARRAYSIZE(disk->letters), L" ", _TRUNCATE);
        wcsncat_s(disk->letters, ARRAYSIZE(disk->letters), paths, _TRUNCATE);
    }
    HeapFree(GetProcessHeap(), 0, volumes);
}

BOOL EmmcFind(EMMC_DISK *disk)
{
    ULONG count = 0;
    WCHAR *list;
    int found = 0;

    ZeroMemory(disk, sizeof *disk);
    if (CM_Get_Device_Interface_List_SizeW(&count, (GUID *)&GUID_DEVINTERFACE_DISK, NULL, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) || !count) return FALSE;
    list = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (count + 1) * sizeof(WCHAR));
    if (!list) return FALSE;
    if (!CM_Get_Device_Interface_ListW((GUID *)&GUID_DEVINTERFACE_DISK, NULL, list, count, CM_GET_DEVICE_INTERFACE_LIST_PRESENT))
        for (const WCHAR *path = list; *path; path += wcslen(path) + 1) {
            EMMC_DISK one = { 0 };
            DWORD bus = 0;
            HANDLE h;
            if (wcslen(path) >= ARRAYSIZE(one.path) || !OnEmmcController(path) || (h = OpenForQuery(path)) == INVALID_HANDLE_VALUE) continue;
            if (Describe(h, &one, &bus) && (bus == BusTypeSd || bus == BusTypeMmc)) {
                wcscpy_s(one.path, ARRAYSIZE(one.path), path);
                one.present = TRUE;
                *disk = one;
                found++;
            }
            CloseHandle(h);
        }
    HeapFree(GetProcessHeap(), 0, list);
    if (found != 1) {    /* with two it would be left to chance */
        ZeroMemory(disk, sizeof *disk);
        return FALSE;
    }
    Usage(disk);
    disk->ours = disk->sector == 512 && HasOurWindows(disk->path);
    return TRUE;
}

#ifdef EMMC_TEST
/* A virtual disk or an ordinary file.  A real disk is refused. */
BOOL EmmcFindTest(const WCHAR *path, EMMC_DISK *disk)
{
    DWORD bus = 0;
    LARGE_INTEGER size;
    HANDLE h;

    ZeroMemory(disk, sizeof *disk);
    if (wcslen(path) >= ARRAYSIZE(disk->path) || (h = OpenForQuery(path)) == INVALID_HANDLE_VALUE) return FALSE;
    if (!wcsncmp(path, L"\\\\", 2)) {
        disk->present = Describe(h, disk, &bus) && (bus == BusTypeVirtual || bus == BusTypeFileBackedVirtual);
        if (disk->present) Usage(disk);
    } else if (GetFileSizeEx(h, &size) && size.QuadPart >= (LONGLONG)EMMC_LEAST) {
        disk->present = TRUE;
        disk->number = MAXDWORD;
        disk->size = (UINT64)size.QuadPart;
        disk->sector = 512;
        wcscpy_s(disk->name, ARRAYSIZE(disk->name), L"test file");
    }
    CloseHandle(h);
    wcscpy_s(disk->path, ARRAYSIZE(disk->path), path);
    disk->ours = disk->present && HasOurWindows(path);
    return disk->present;
}
#endif

/* The open disk still is the one that was looked at. */
BOOL EmmcSameDisk(HANDLE h, const EMMC_DISK *disk)
{
    EMMC_DISK now = { 0 };
    DWORD bus;
    if (disk->number == MAXDWORD) return TRUE;
    return Describe(h, &now, &bus) && now.number == disk->number && now.size == disk->size && !wcscmp(now.name, disk->name);
}

BOOL EmmcElevated(void)
{
    TOKEN_ELEVATION elevation = { 0 };
    DWORD got;
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return FALSE;
    GetTokenInformation(token, TokenElevation, &elevation, sizeof elevation, &got);
    CloseHandle(token);
    return elevation.TokenIsElevated != 0;
}

void EmmcBoard(WCHAR *board, int count)
{
    DWORD bytes = (DWORD)count * sizeof(WCHAR);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"SystemProductName", RRF_RT_REG_SZ, NULL, board, &bytes) || !*board)
        wcscpy_s(board, (size_t)count, L"Unknown board");
}
