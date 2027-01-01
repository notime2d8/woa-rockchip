/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Copyright (c) 2026, Notime2d8
 * Backs up, checks and restores.  One thread reads, several (un)pack, one
 * hashes and one writes, all below the other programs' priority. */
#include "internal.h"
#include <winioctl.h>
#include <bcrypt.h>
#include <stdio.h>
#include <wchar.h>

#define CHUNK (4 * MB)
#define PACKED_MOST (CHUNK + CHUNK / 8 + 65536)
#define EDGE MB                 /* the first and the last of the eMMC, written at the very end */
#define THREADS_MOST 16

/* ---- the file ---- */

#pragma pack(push, 1)
#define KEPT_MOST 8
#define KEPT_BYTES (64ull * MB)

typedef struct KEPT { UINT64 at, bytes; char name[16]; } KEPT;

typedef struct INFO_RAW {
    UINT32 version, flags;      /* 1 = Android without user data, 2 = no partition table */
    UINT64 size, file;          /* of the eMMC and of the backup; file 0 = not finished */
    UINT32 chunk, sector, changed, keptCount;
    KEPT kept[KEPT_MOST];       /* zeros in the file, left alone on the eMMC */
    BYTE sha256[32];
    BYTE state[32];             /* SHA-256 of what changes whenever the eMMC is used: see Ranges */
    char board[64], disk[64], date[32];
    UINT32 crc;                 /* of all before it */
} INFO_RAW;

typedef struct MEMBER {
    BYTE magic[4], time[4], hint, system;
    UINT16 extra;               /* bytes that follow, up to the packed data */
    char id[2];
    UINT16 length;
    UINT32 bytes, raw;          /* the whole member; what it unpacks to */
} MEMBER;

typedef struct FIRST {
    MEMBER member;
    char id[2];
    UINT16 length;
    INFO_RAW info;
} FIRST;

/* In the wiped first MB while Android without user data is being restored: the
 * partition table is gone then, and a second try must still know what to keep. */
typedef struct MARK { char magic[16]; UINT32 count; KEPT kept[KEPT_MOST]; UINT32 crc; } MARK;
#define MARK_AT (EDGE / 2)
static const char kMark[16] = "EMMC UNFINISHED";
#pragma pack(pop)

static void MakeMember(MEMBER *m, DWORD header, DWORD bytes, DWORD raw)
{
    const MEMBER made = { { 0x1f, 0x8b, 8, 4 }, { 0 }, 4, 255, (UINT16)(header - 12), { 'E', 'M' }, 8, bytes, raw };
    *m = made;
}

static BOOL IsMember(const MEMBER *m, DWORD header)
{
    static const BYTE magic[4] = { 0x1f, 0x8b, 8, 4 };
    return !memcmp(m->magic, magic, 4) && m->extra == header - 12 && m->id[0] == 'E' && m->id[1] == 'M' && m->length == 8 &&
           m->bytes > header + 8 && m->bytes <= PACKED_MOST && m->raw && m->raw <= CHUNK;
}

UINT32 EmmcCrc(UINT32 crc, const void *data, size_t bytes) { return (UINT32)mz_crc32(crc, data, bytes); }

static EMMC_RESULT ParseInfo(const FIRST *first, INFO_RAW *raw, EMMC_INFO *info)
{
    ZeroMemory(info, sizeof *info);
    if (!IsMember(&first->member, sizeof *first) || first->id[0] != 'E' || first->id[1] != 'I' || first->length != sizeof(INFO_RAW)) return EMMC_NOT_BACKUP;
    *raw = first->info;
    if (raw->crc != EmmcCrc(0, raw, offsetof(INFO_RAW, crc))) return EMMC_DAMAGED;
    if (raw->version != 1 || raw->flags > 2 || raw->chunk != CHUNK) return EMMC_NOT_BACKUP;
    if (!raw->file) return EMMC_CUT_OFF;
    if (raw->size < EMMC_LEAST || (raw->sector != 512 && raw->sector != 4096) || raw->size % raw->sector) return EMMC_DAMAGED;
    UINT64 kept = 0;
    if (raw->keptCount > KEPT_MOST || (raw->flags == 1 && (!raw->keptCount || raw->sector != 512)) || (raw->flags != 1 && raw->keptCount)) return EMMC_DAMAGED;
    for (UINT32 i = 0; i < raw->keptCount; i++) {
        KEPT *k = &raw->kept[i];
        WCHAR name[16];
        if (!k->bytes || k->bytes > KEPT_BYTES || (kept += k->bytes) > KEPT_BYTES || k->at % 512 || k->bytes % 512 || k->at < EDGE || k->at > raw->size - EDGE - k->bytes) return EMMC_DAMAGED;
        k->name[15] = 0;
        MultiByteToWideChar(CP_UTF8, 0, k->name, -1, name, 16);
        swprintf_s(info->kept + wcslen(info->kept), ARRAYSIZE(info->kept) - wcslen(info->kept), L"%ls%ls", i ? L", " : L"", name);
    }
    info->factory = raw->flags == 1;
    info->broken = raw->flags == 2;
    info->changed = raw->changed != 0;
    raw->board[63] = raw->disk[63] = raw->date[31] = 0;
    info->size = raw->size;
    memcpy(info->sha256, raw->sha256, 32);
    MultiByteToWideChar(CP_UTF8, 0, raw->board, -1, info->board, 64);
    MultiByteToWideChar(CP_UTF8, 0, raw->disk, -1, info->disk, 64);
    MultiByteToWideChar(CP_UTF8, 0, raw->date, -1, info->date, 32);
    return EMMC_OK;
}

static EMMC_RESULT ReadInfo(HANDLE file, INFO_RAW *raw, EMMC_INFO *info)
{
    FIRST first;
    LARGE_INTEGER zero = { 0 }, size;
    DWORD got;
    if (!SetFilePointerEx(file, zero, NULL, FILE_BEGIN) || !ReadFile(file, &first, sizeof first, &got, NULL) || !GetFileSizeEx(file, &size)) return EMMC_READ_FILE;
    if (got < sizeof first) return EMMC_NOT_BACKUP;
    const EMMC_RESULT result = ParseInfo(&first, raw, info);
    if (result == EMMC_OK && (UINT64)size.QuadPart != raw->file) return (UINT64)size.QuadPart < raw->file ? EMMC_CUT_OFF : EMMC_DAMAGED;
    return result;
}

/* Nobody can change it while it is open.  direct: from the drive, not from what Windows has in memory of it. */
static HANDLE OpenBackup(const WCHAR *file, BOOL direct)
{
    return CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, direct ? FILE_FLAG_NO_BUFFERING : FILE_FLAG_SEQUENTIAL_SCAN, NULL);
}

EMMC_RESULT EmmcReadInfo(const WCHAR *file, EMMC_INFO *info)
{
    INFO_RAW raw;
    ZeroMemory(info, sizeof *info);
    HANDLE h = OpenBackup(file, FALSE);
    if (h == INVALID_HANDLE_VALUE) return EMMC_READ_FILE;
    const EMMC_RESULT result = ReadInfo(h, &raw, info);
    CloseHandle(h);
    return result;
}

/* "x.img.gz" -> "x.txt" */
static void ListName(const WCHAR *file, WCHAR *list)
{
    static const WCHAR end[] = L".img.gz";
    const size_t n = wcslen(file), e = ARRAYSIZE(end) - 1;
    wcscpy_s(list, MAX_PATH, file);
    if (n > e && !_wcsicmp(list + n - e, end)) list[n - e] = 0;
    wcsncat_s(list, MAX_PATH, L".txt", _TRUNCATE);
}

static void Hex(const BYTE digest[32], char text[65])
{
    for (int i = 0; i < 32; i++) sprintf_s(text + 2 * i, 3, "%02x", digest[i]);
}

static const char kHashLine[] = "SHA-256 of the unpacked image: ";

static BOOL WriteList(const EMMC_JOB *job)
{
    WCHAR list[MAX_PATH], size[32];
    char hex[65], text[1024];
    DWORD done;
    ListName(job->file, list);
    HANDLE h = CreateFileW(list, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    Hex(job->info.sha256, hex);
    EmmcSizeText(job->info.size, size, ARRAYSIZE(size));
    const WCHAR *name = wcsrchr(job->file, L'\\');
    const int n = sprintf_s(text, sizeof text,
        "%ls\r\n\r\n"
        "%hsFile: %ls\r\nBoard: %ls\r\neMMC: %ls\r\nSize: %llu bytes (%ls)\r\nDate: %ls\r\n%s%s\r\n",
        !job->info.factory ? L"Backup of a whole eMMC. It holds everything on it, also accounts, files and passwords." :
        job->info.changed ? L"Android from an eMMC, without user data, serial number and keys. Its boot files are not as the maker signed them." :
                            L"Android from an eMMC, without user data, serial number and keys. Its boot files are as the maker signed them; the rest was not checked.",
        job->info.broken ? "The eMMC had no partition table: something was written to it only in part.\r\n" :
        job->inUse ? "A program used a drive on the eMMC meanwhile: its newest files can be missing or damaged.\r\n" : "",
        name ? name + 1 : job->file, job->info.board, job->info.disk, job->info.size, size, job->info.date, kHashLine, hex);
    const BOOL ok = n > 0 && WriteFile(h, text, (DWORD)n, &done, NULL) && done == (DWORD)n;
    CloseHandle(h);
    return ok;
}

/* The text file may be missing; if it is there, it must be this backup's. */
static BOOL ListAgrees(const WCHAR *file, const BYTE digest[32])
{
    WCHAR list[MAX_PATH];
    char text[2048], hex[65];
    DWORD got = 0;
    ListName(file, list);
    HANDLE h = CreateFileW(list, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return TRUE;
    if (!ReadFile(h, text, sizeof text - 1, &got, NULL)) got = 0;
    CloseHandle(h);
    text[got] = 0;
    const char *line = strstr(text, kHashLine);
    Hex(digest, hex);
    return !line || !_strnicmp(line + sizeof kHashLine - 1, hex, 64);
}

/* ---- jobs ---- */

typedef struct SLOT {
    BYTE *raw, *packed;
    UINT64 at;
    DWORD rawBytes, packedBytes;
    BOOL ready;
} SLOT;

typedef struct WORK {
    EMMC_JOB *job;
    HANDLE disk, file;
    EMMC_DISK target;
    UINT64 size;
    int threads, slots;
    SLOT slot[THREADS_MOST + 3];
    BYTE *memory;

    SRWLOCK lock;
    CONDITION_VARIABLE moved;
    LONG64 read, taken, passed[2], end;    /* counted in chunks; end -1 = not known yet */
    BOOL stopped;
    BOOL (*source)(struct WORK *, SLOT *);      /* FALSE: stopped, or nothing left */
    BOOL (*pack)(struct WORK *, SLOT *, void *scratch);
    BOOL (*sink)(struct WORK *, SLOT *);
    BCRYPT_ALG_HANDLE algorithm;
    BCRYPT_HASH_HANDLE hash;

    UINT64 at, fileAt;                  /* where the source is */
    BYTE *zeroMember;                   /* an empty chunk, packed once */
    DWORD zeroBytes;
    UINT64 freeChecked, reserve;
    UINT32 *crc;                        /* of every chunk written, for the comparison */
    BYTE *edge;                         /* first and last EDGE bytes as they should be */
    BYTE *bounce;
    BYTE *blank;                        /* the first EDGE bytes until the end: zeros, and the mark */
    ANDROID_LAYOUT *android;            /* backup without user data */
    KEPT kept[KEPT_MOST];
    int keptCount;
    STREAM *stream;                     /* an image that is a .gz */
    const WCHAR *volatile board;        /* what an image says it is for */
    UINT64 imageLast, limit;            /* limit: of the eMMC it is for, 0 = only looking */
    BYTE *keptData;                     /* as it was before, one after the other */
    UINT64 written;
    HANDLE volumes[EMMC_VOLUMES];
    int volumeCount;

    struct { UINT64 from, to; } range[130];
    int ranges;
    BCRYPT_HASH_HANDLE stateHash;
    BYTE *window;                       /* the part of the backup file read last, in whole sectors */
    UINT64 windowAt;
    DWORD windowBytes;
    int edges;
} WORK;

static BOOL Fail(WORK *w, EMMC_RESULT result, DWORD error, UINT64 at)
{
    AcquireSRWLockExclusive(&w->lock);
    if (!w->stopped) {
        w->stopped = TRUE;
        w->job->result = result;
        w->job->error = error;
        w->job->at = at;
    }
    ReleaseSRWLockExclusive(&w->lock);
    WakeAllConditionVariable(&w->moved);
    return FALSE;
}

static BOOL Cancelled(WORK *w) { return w->job->cancel ? !Fail(w, EMMC_CANCELLED, 0, 0) : FALSE; }

static void Phase(EMMC_JOB *job, EMMC_PHASE phase, UINT64 total)
{
    InterlockedExchange64(&job->done, 0);
    InterlockedExchange64(&job->total, (LONG64)total);
    InterlockedExchange64(&job->phaseStart, (LONG64)GetTickCount64());
    InterlockedExchange(&job->phase, phase);
}

static BOOL ReadAt(HANDLE h, UINT64 at, void *data, DWORD bytes)
{
    OVERLAPPED where = { 0 };
    DWORD got = 0;
    where.Offset = (DWORD)at;
    where.OffsetHigh = (DWORD)(at >> 32);
    if (!ReadFile(h, data, bytes, &got, &where)) return FALSE;
    if (got != bytes) SetLastError(ERROR_HANDLE_EOF);
    return got == bytes;
}

static BOOL WriteAt(HANDLE h, UINT64 at, const void *data, DWORD bytes)
{
    OVERLAPPED where = { 0 };
    DWORD done = 0;
    where.Offset = (DWORD)at;
    where.OffsetHigh = (DWORD)(at >> 32);
    return WriteFile(h, data, bytes, &done, &where) && done == bytes;
}

static DWORD WINAPI PackThread(void *context)
{
    WORK *w = context;
    void *scratch = VirtualAlloc(NULL, max(sizeof(tdefl_compressor), sizeof(tinfl_decompressor)), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    if (!scratch) { Fail(w, EMMC_FAILED, ERROR_NOT_ENOUGH_MEMORY, 0); return 0; }
    for (;;) {
        AcquireSRWLockExclusive(&w->lock);
        while (!w->stopped && w->taken == w->read && w->taken != w->end) SleepConditionVariableSRW(&w->moved, &w->lock, INFINITE, 0);
        const BOOL leave = w->stopped || w->taken == w->read;
        SLOT *slot = &w->slot[w->taken % w->slots];
        if (!leave) w->taken++;
        ReleaseSRWLockExclusive(&w->lock);
        if (leave || (w->pack && !w->pack(w, slot, scratch))) break;
        AcquireSRWLockExclusive(&w->lock);
        slot->ready = TRUE;
        ReleaseSRWLockExclusive(&w->lock);
        WakeAllConditionVariable(&w->moved);
    }
    VirtualFree(scratch, 0, MEM_RELEASE);
    return 0;
}

static void Sink(WORK *w, int which)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (LONG64 i = 0;; i++) {
        SLOT *slot = &w->slot[i % w->slots];
        AcquireSRWLockExclusive(&w->lock);
        while (!w->stopped && i != w->end && !(i < w->read && slot->ready)) SleepConditionVariableSRW(&w->moved, &w->lock, INFINITE, 0);
        const BOOL leave = w->stopped || i == w->end;
        ReleaseSRWLockExclusive(&w->lock);
        if (leave) return;
        if (which) {
            if (w->sink && !w->sink(w, slot)) return;
        } else if (BCryptHashData(w->hash, slot->raw, slot->rawBytes, 0)) {
            Fail(w, EMMC_FAILED, ERROR_INTERNAL_ERROR, 0);
            return;
        }
        AcquireSRWLockExclusive(&w->lock);
        w->passed[which] = i + 1;
        if (w->passed[0] > i && w->passed[1] > i) InterlockedExchangeAdd64(&w->job->done, slot->rawBytes);
        ReleaseSRWLockExclusive(&w->lock);
        WakeAllConditionVariable(&w->moved);
    }
}

static DWORD WINAPI HashThread(void *context) { Sink(context, 0); return 0; }
static DWORD WINAPI SinkThread(void *context) { Sink(context, 1); return 0; }

/* Runs one pass over the whole eMMC or file; digest gets the SHA-256 of the unpacked data. */
static BOOL Pass(WORK *w, EMMC_PHASE phase, BOOL (*source)(WORK *, SLOT *), BOOL (*pack)(WORK *, SLOT *, void *), BOOL (*sink)(WORK *, SLOT *), BYTE digest[32])
{
    HANDLE thread[THREADS_MOST + 2];
    int count = 0;

    if (Cancelled(w) || w->stopped) return FALSE;
    Phase(w->job, phase, w->size);
    w->read = w->taken = w->passed[0] = w->passed[1] = 0;
    w->end = -1;
    w->at = w->fileAt = 0;
    w->source = source, w->pack = pack, w->sink = sink;
    if (BCryptCreateHash(w->algorithm, &w->hash, NULL, 0, NULL, 0, 0)) return Fail(w, EMMC_FAILED, ERROR_NOT_ENOUGH_MEMORY, 0);
    for (int i = 0; i < w->threads + 2; i++) {
        thread[count] = CreateThread(NULL, 0, i == 0 ? HashThread : i == 1 ? SinkThread : PackThread, w, 0, NULL);
        if (thread[count]) count++;
        else Fail(w, EMMC_FAILED, GetLastError(), 0);
    }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    while (!Cancelled(w) && w->at < w->size) {
        AcquireSRWLockExclusive(&w->lock);
        while (!w->stopped && w->read - min(w->passed[0], w->passed[1]) >= w->slots) SleepConditionVariableSRW(&w->moved, &w->lock, INFINITE, 0);
        const BOOL leave = w->stopped;
        SLOT *slot = &w->slot[w->read % w->slots];
        slot->ready = FALSE;
        ReleaseSRWLockExclusive(&w->lock);
        slot->at = w->at;
        slot->rawBytes = (DWORD)min((UINT64)CHUNK, w->size - w->at);
        if (leave || !w->source(w, slot)) break;
        w->at += slot->rawBytes;
        AcquireSRWLockExclusive(&w->lock);
        w->read++;
        ReleaseSRWLockExclusive(&w->lock);
        WakeAllConditionVariable(&w->moved);
    }
    AcquireSRWLockExclusive(&w->lock);
    w->end = w->read;
    ReleaseSRWLockExclusive(&w->lock);
    WakeAllConditionVariable(&w->moved);
    WaitForMultipleObjects((DWORD)count, thread, TRUE, INFINITE);
    for (int i = 0; i < count; i++) CloseHandle(thread[i]);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
    const BOOL hashed = !BCryptFinishHash(w->hash, digest, 32, 0);
    BCryptDestroyHash(w->hash);
    w->hash = NULL;
    return !w->stopped && (hashed || Fail(w, EMMC_FAILED, ERROR_INTERNAL_ERROR, 0));
}

/* ---- is it still what was saved? ---- */

#define RANGE (16ull * MB)

/* The start of the eMMC and of each partition: ext4, f2fs and NTFS write there each time they are used.  FALSE: no partition table. */
static BOOL Ranges(WORK *w, const BYTE *first)
{
    const UINT32 count = w->target.sector == 512 ? GptEntries(first, NULL) : 0;
    w->range[0].from = 0, w->range[0].to = EDGE;
    w->ranges = 1;
    for (UINT32 i = 0; i < count; i++) {
        UINT64 from, to;
        memcpy(&from, first + 1024 + (size_t)i * 128 + 32, 8);
        memcpy(&to, first + 1024 + (size_t)i * 128 + 40, 8);
        if (!from || to < from || to >= w->size / 512) continue;
        from *= 512, to = min(from + RANGE, (to + 1) * 512);
        int at = w->ranges++;
        for (; at && w->range[at - 1].from > from; at--) w->range[at] = w->range[at - 1];
        w->range[at].from = from, w->range[at].to = to;
    }
    int kept = 0;
    for (int i = 1; i < w->ranges; i++)
        if (w->range[i].from <= w->range[kept].to) w->range[kept].to = max(w->range[kept].to, w->range[i].to);
        else w->range[++kept] = w->range[i];
    w->ranges = kept + 1;
    return count != 0;
}

/* Data of the eMMC goes by, from the start to the end. */
static BOOL AddState(WORK *w, UINT64 at, const BYTE *data, DWORD bytes)
{
    for (int i = 0; i < w->ranges; i++) {
        const UINT64 from = max(at, w->range[i].from), to = min(at + bytes, w->range[i].to);
        if (from < to && BCryptHashData(w->stateHash, (BYTE *)data + (from - at), (ULONG)(to - from), 0)) return Fail(w, EMMC_FAILED, ERROR_INTERNAL_ERROR, at);
    }
    return TRUE;
}

static BOOL StartState(WORK *w) { return !BCryptCreateHash(w->algorithm, &w->stateHash, NULL, 0, NULL, 0, 0) || Fail(w, EMMC_FAILED, ERROR_NOT_ENOUGH_MEMORY, 0); }

static BOOL EndState(WORK *w, BYTE state[32])
{
    const BOOL ok = !BCryptFinishHash(w->stateHash, state, 32, 0);
    BCryptDestroyHash(w->stateHash);
    w->stateHash = NULL;
    return ok || Fail(w, EMMC_FAILED, ERROR_INTERNAL_ERROR, 0);
}

/* The same of what is on the eMMC (disk) now. */
static BOOL StateNow(WORK *w, HANDLE disk, UINT64 size, BYTE state[32])
{
    BYTE *data = w->slot[0].raw;
    const UINT64 before = w->size;
    w->size = size;
    if (!ReadAt(disk, 0, data, EDGE)) return Fail(w, EMMC_READ_DISK, GetLastError(), 0);
    Ranges(w, data);
    w->size = before;
    if (!StartState(w)) return FALSE;
    for (int i = 0; i < w->ranges; i++)
        for (UINT64 at = w->range[i].from; at < w->range[i].to; at += CHUNK) {
            const DWORD bytes = (DWORD)min((UINT64)CHUNK, w->range[i].to - at);
            if (Cancelled(w)) return FALSE;
            if (!ReadAt(disk, at, data, bytes)) return Fail(w, EMMC_READ_DISK, GetLastError(), at);
            if (!AddState(w, at, data, bytes)) return FALSE;
        }
    return EndState(w, state);
}

/* ---- backup ---- */

static BOOL Layout(WORK *w, const char *problem)
{
    strcpy_s(w->job->problem, sizeof w->job->problem, problem);
    return Fail(w, EMMC_LAYOUT, 0, 0);
}

static BOOL ReadPart(WORK *w, UINT64 at, BYTE *data, DWORD bytes)
{
    if (!ReadAt(w->disk, at, data, bytes)) return Fail(w, EMMC_READ_DISK, GetLastError(), at);
    return !w->android || AndroidStrip(w->android, at, data, bytes) || Layout(w, "backup is not empty");
}

static BOOL ReadDisk(WORK *w, SLOT *slot)
{
    if (w->android) return ReadPart(w, slot->at, slot->raw, slot->rawBytes);
    if (!ReadPart(w, slot->at, slot->raw, slot->rawBytes)) return FALSE;
    if (!slot->at) w->job->info.broken = !Ranges(w, slot->raw) && w->target.sector == 512;
    return AddState(w, slot->at, slot->raw, slot->rawBytes);
}

/* Without user data: which partitions there are, and whether the system was changed. */
static BOOL Android(WORK *w)
{
    BYTE *first = w->slot[0].raw;
    ANDROID_LAYOUT *layout = VirtualAlloc(NULL, sizeof *layout, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!layout) return Fail(w, EMMC_FAILED, ERROR_NOT_ENOUGH_MEMORY, 0);
    w->android = layout;
    if (!ReadAt(w->disk, 0, first, EDGE)) return Fail(w, EMMC_READ_DISK, GetLastError(), 0);
    if (!AndroidLayout(first, w->size, w->target.sector, layout)) return Layout(w, layout->problem);
    if (!AndroidNewTable(first, w->size, layout)) return Layout(w, "partition table");
    if (!AndroidSuperPlain(w->disk, ReadAt, layout)) return Layout(w, "super was changed");
    UINT64 kept = 0;
    for (int i = 0; i < layout->count; i++) {
        const ANDROID_PART *p = &layout->part[i];
        if (p->what != ANDROID_KEEP) continue;
        if (w->keptCount == KEPT_MOST || (kept += p->bytes) > KEPT_BYTES || p->at < EDGE || p->at + p->bytes > w->size - EDGE) return Layout(w, p->name);
        KEPT *k = &w->kept[w->keptCount++];
        k->at = p->at, k->bytes = p->bytes;
        strncpy_s(k->name, sizeof k->name, p->name, _TRUNCATE);
        const size_t n = wcslen(w->job->info.kept);
        swprintf_s(w->job->info.kept + n, ARRAYSIZE(w->job->info.kept) - n, L"%ls%hs", n ? L", " : L"", k->name);
    }
    w->job->info.factory = TRUE;
    w->job->info.changed = AndroidChanged(w->disk, ReadAt, layout, &w->job->cancel);
    return !Cancelled(w);
}

static BOOL IsZero(const BYTE *data, DWORD bytes)
{
    const UINT64 *p = (const UINT64 *)data, *end = p + bytes / 8;
    for (; p + 8 <= end; p += 8)
        if (p[0] | p[1] | p[2] | p[3] | p[4] | p[5] | p[6] | p[7]) return FALSE;
    for (; p < end; p++)
        if (*p) return FALSE;
    return TRUE;
}

/* A whole gzip member; 0 = failed */
static DWORD PackMember(tdefl_compressor *c, DWORD header, const BYTE *raw, DWORD rawBytes, BYTE *out)
{
    size_t in = rawBytes, made = PACKED_MOST - header - 8;
    const UINT32 crc = EmmcCrc(0, raw, rawBytes);
    tdefl_init(c, NULL, NULL, (int)tdefl_create_comp_flags_from_zip_params(1, -15, MZ_DEFAULT_STRATEGY));
    if (tdefl_compress(c, raw, &in, out + header, &made, TDEFL_FINISH) != TDEFL_STATUS_DONE || in != rawBytes) return 0;
    const DWORD bytes = header + (DWORD)made + 8;
    MakeMember((MEMBER *)out, header, bytes, rawBytes);
    memcpy(out + bytes - 8, &crc, 4);
    memcpy(out + bytes - 4, &rawBytes, 4);
    return bytes;
}

static BOOL Pack(WORK *w, SLOT *slot, void *scratch)
{
    const BOOL zero = IsZero(slot->raw, slot->rawBytes);
    if (zero) InterlockedExchangeAdd64(&w->job->zeros, slot->rawBytes);
    if (zero && slot->at && slot->rawBytes == CHUNK) {
        memcpy(slot->packed, w->zeroMember, w->zeroBytes);
        slot->packedBytes = w->zeroBytes;
        return TRUE;
    }
    const DWORD header = slot->at ? sizeof(MEMBER) : sizeof(FIRST);
    if (!slot->at) ZeroMemory(slot->packed, header);    /* EmmcRun fills it in at the end */
    slot->packedBytes = PackMember(scratch, header, slot->raw, slot->rawBytes, slot->packed);
    return slot->packedBytes || Fail(w, EMMC_FAILED, ERROR_INTERNAL_ERROR, slot->at);
}

static BOOL Room(WORK *w, UINT64 bytes)
{
    ULARGE_INTEGER left;
    WCHAR folder[MAX_PATH];
    if (w->freeChecked >= bytes) {    /* asked for a good amount before */
        w->freeChecked -= bytes;
        return TRUE;
    }
    wcscpy_s(folder, ARRAYSIZE(folder), w->job->file);
    WCHAR *name = wcsrchr(folder, L'\\');
    if (name) name[1] = 0;
    if (!GetDiskFreeSpaceExW(folder, &left, NULL, NULL)) return TRUE;    /* the write will tell */
    if (left.QuadPart < w->reserve + bytes) return FALSE;
    w->freeChecked = min(64ull * MB, left.QuadPart - w->reserve - bytes);
    return TRUE;
}

static BOOL WriteMember(WORK *w, SLOT *slot)
{
    DWORD done;
    const UINT64 size = (UINT64)w->job->packed + slot->packedBytes;
    if (!Room(w, slot->packedBytes) || (w->job->limit && size > w->job->limit)) return Fail(w, EMMC_SPACE, ERROR_DISK_FULL, slot->at);
    if (!WriteFile(w->file, slot->packed, slot->packedBytes, &done, NULL) || done != slot->packedBytes) {
        const DWORD error = GetLastError();
        return Fail(w, error == ERROR_DISK_FULL || error == ERROR_HANDLE_DISK_FULL ? EMMC_SPACE : EMMC_WRITE_FILE, error, slot->at);
    }
    InterlockedExchange64(&w->job->packed, (LONG64)size);
    return TRUE;
}

/* Packs samples from all over the eMMC: the size a backup will have, give or take. */
static BOOL Estimate(WORK *w)
{
    const DWORD sample = 256 * 1024;
    const int count = (int)min(384, w->size / sample);
    UINT64 packed = 0;
    BYTE *raw = w->slot[0].raw;
    tdefl_compressor *c = VirtualAlloc(NULL, sizeof *c, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!c) return Fail(w, EMMC_FAILED, ERROR_NOT_ENOUGH_MEMORY, 0);
    Phase(w->job, EMMC_LOOKING, (UINT64)count * sample);
    for (int i = 0; i < count && !Cancelled(w); i++) {
        const UINT64 step = w->size / count;
        const UINT64 at = (step * i + (step - sample) * ((i * 37) % 64) / 64) / 4096 * 4096;    /* not at even distances */
        if (!ReadPart(w, at, raw, sample)) break;
        if (!IsZero(raw, sample)) packed += PackMember(c, sizeof(MEMBER), raw, sample, w->slot[0].packed);
        InterlockedExchangeAdd64(&w->job->done, sample);
    }
    VirtualFree(c, 0, MEM_RELEASE);
    w->job->estimate = (UINT64)((double)packed / ((double)count * sample) * (double)w->size) + w->size / CHUNK * w->zeroBytes;
    return !w->stopped;
}

/* The folder: exists, is not on the eMMC, takes large files.  job->file becomes the name to write. */
static BOOL ChooseName(WORK *w, WCHAR *part)
{
    EMMC_JOB *job = w->job;
    WCHAR root[MAX_PATH], windows[MAX_PATH], system[32], board[64], base[MAX_PATH];
    SYSTEMTIME now;
    BOOL known;

    const DWORD attributes = GetFileAttributesW(job->file);
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return Fail(w, EMMC_FOLDER, GetLastError(), 0);
    if (EmmcPathOnDisk(job->file, w->target.number, &known)) return Fail(w, EMMC_ON_ITSELF, 0, 0);
    if (!known || !GetVolumePathNameW(job->file, root, ARRAYSIZE(root))) return Fail(w, EMMC_FOLDER, GetLastError(), 0);
    if (GetVolumeInformationW(root, NULL, 0, NULL, NULL, NULL, system, ARRAYSIZE(system)) && !_wcsnicmp(system, L"FAT", 3)) return Fail(w, EMMC_FAT, 0, 0);
    w->reserve = 16ull * MB;
    if (GetSystemWindowsDirectoryW(windows, ARRAYSIZE(windows)) && GetVolumePathNameW(windows, windows, ARRAYSIZE(windows)) && !_wcsicmp(root, windows))
        w->reserve = 1024ull * MB;    /* Windows needs some to go on */

    wcscpy_s(board, ARRAYSIZE(board), job->info.board);
    for (WCHAR *p = board; *p; p++)
        if (!iswascii(*p) || !iswalnum(*p)) *p = L'-';
    GetLocalTime(&now);
    swprintf_s(job->info.date, ARRAYSIZE(job->info.date), L"%04d-%02d-%02d %02d:%02d", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute);
    const size_t n = wcslen(job->file);
    if (_snwprintf_s(base, ARRAYSIZE(base), _TRUNCATE, L"%ls%ls%ls-%ls-%.10ls", job->file, n && job->file[n - 1] == L'\\' ? L"" : L"\\", board, job->factory ? L"Android" : L"eMMC", job->info.date) < 0 ||
        wcslen(base) > MAX_PATH - 20) return Fail(w, EMMC_FOLDER, ERROR_FILENAME_EXCED_RANGE, 0);
    for (int i = 1;; i++) {
        WCHAR more[8] = L"";
        if (i > 1) swprintf_s(more, ARRAYSIZE(more), L"-%d", i);
        swprintf_s(job->file, ARRAYSIZE(job->file), L"%ls%ls.img.gz", base, more);
        if (GetFileAttributesW(job->file) == INVALID_FILE_ATTRIBUTES) break;
        if (i == 999) return Fail(w, EMMC_FOLDER, ERROR_FILE_EXISTS, 0);
    }
    swprintf_s(part, MAX_PATH, L"%ls.part", job->file);
    return TRUE;
}

static void ToUtf8(const WCHAR *from, char *to, int bytes)
{
    if (!WideCharToMultiByte(CP_UTF8, 0, from, -1, to, bytes - 1, NULL, NULL)) to[0] = 0;    /* 64 characters that do not fit */
}

/* Nothing changes the eMMC meanwhile.  write: all of its volumes have to be free.  For a backup they are opened to read only. */
static BOOL LockVolumes(WORK *w, BOOL write)
{
    WCHAR (*names)[64] = (WCHAR (*)[64])w->bounce;    /* free at this time */
    DWORD got;
    BOOL unknown, all = TRUE;
    w->job->problem[0] = 0;
    if (w->target.number == MAXDWORD) return TRUE;
    const int count = EmmcVolumes(w->target.number, names, EMMC_VOLUMES, &unknown);
    if (unknown) return Fail(w, EMMC_UNKNOWN_DRIVE, 0, 0);
    if (count > EMMC_VOLUMES) return Fail(w, EMMC_VOLUME_BUSY, 0, 0);
    for (int i = 0; i < count; i++) {
        HANDLE h = CreateFileW(names[i], write ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        BOOL locked = h != INVALID_HANDLE_VALUE;
        if (locked) {
            w->volumes[w->volumeCount++] = h;
            if (write) FlushFileBuffers(h);
            locked = DeviceIoControl(h, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &got, NULL);
        }
        if (!locked) {
            const DWORD error = GetLastError();
            WCHAR root[72], paths[64] = L"";
            swprintf_s(root, ARRAYSIZE(root), L"%ls\\", names[i]);
            GetVolumePathNamesForVolumeNameW(root, paths, ARRAYSIZE(paths), &got);
            sprintf_s(w->job->problem, sizeof w->job->problem, "%.2ls", paths);
            if (write) return Fail(w, EMMC_VOLUME_BUSY, error, 0);
        }
        all = all && locked;
    }
    if (all) return TRUE;
    w->job->inUse = TRUE;
    return w->job->evenInUse || Fail(w, EMMC_IN_USE, 0, 0);
}

/* Windows gives the volumes up; else it refuses writes to them.  Not before the backup was compared: this writes to them. */
static BOOL Dismount(WORK *w)
{
    DWORD got;
    for (int i = 0; i < w->volumeCount; i++)
        if (!DeviceIoControl(w->volumes[i], FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &got, NULL)) return Fail(w, EMMC_VOLUME_BUSY, GetLastError(), 0);
    return TRUE;
}

static void Backup(WORK *w)
{
    EMMC_JOB *job = w->job;
    WCHAR part[MAX_PATH], root[MAX_PATH];
    ULARGE_INTEGER left;
    FIRST first;

    if (!ChooseName(w, part) || !Estimate(w)) return;
    if (GetVolumePathNameW(job->file, root, ARRAYSIZE(root)) && GetDiskFreeSpaceExW(root, &left, NULL, NULL) &&
        left.QuadPart < w->reserve + job->estimate / 10 * 9) { Fail(w, EMMC_SPACE, 0, 0); return; }    /* no hope */
    w->file = CreateFileW(part, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (w->file == INVALID_HANDLE_VALUE) { Fail(w, EMMC_WRITE_FILE, GetLastError(), 0); return; }
    BYTE state[32] = { 0 };
    if ((w->android || StartState(w)) && Pass(w, EMMC_SAVING, ReadDisk, Pack, WriteMember, job->info.sha256) && (w->android || EndState(w, state))) {
        Phase(job, EMMC_FINISHING, 0);
        job->info.size = w->size;
        BOOL ok = ReadAt(w->file, 0, &first, sizeof first);
        ZeroMemory(&first.info, sizeof first.info);
        first.id[0] = 'E', first.id[1] = 'I', first.length = sizeof first.info;
        first.info.version = 1;
        first.info.flags = job->factory ? 1 : job->info.broken ? 2 : 0;
        memcpy(first.info.state, state, sizeof state);
        first.info.changed = job->info.changed != 0;
        first.info.keptCount = (UINT32)w->keptCount;
        memcpy(first.info.kept, w->kept, sizeof first.info.kept);
        first.info.size = w->size;
        first.info.file = (UINT64)job->packed;
        first.info.chunk = CHUNK;
        first.info.sector = w->target.sector;
        memcpy(first.info.sha256, job->info.sha256, 32);
        ToUtf8(job->info.board, first.info.board, sizeof first.info.board);
        ToUtf8(job->info.disk, first.info.disk, sizeof first.info.disk);
        ToUtf8(job->info.date, first.info.date, sizeof first.info.date);
        first.info.crc = EmmcCrc(0, &first.info, offsetof(INFO_RAW, crc));
        ok = ok && FlushFileBuffers(w->file) && WriteAt(w->file, 0, &first, sizeof first) && FlushFileBuffers(w->file);
        if (!ok) Fail(w, EMMC_WRITE_FILE, GetLastError(), 0);
    }
    CloseHandle(w->file);
    w->file = INVALID_HANDLE_VALUE;
    if (!w->stopped && !MoveFileExW(part, job->file, MOVEFILE_WRITE_THROUGH)) Fail(w, EMMC_WRITE_FILE, GetLastError(), 0);
    if (w->stopped) DeleteFileW(part);
    else job->noList = !WriteList(job);
}

/* ---- check ---- */

/* From the backup file, which may be open for whole sectors only. */
static BOOL ReadSaved(WORK *w, UINT64 at, BYTE *to, DWORD bytes)
{
    while (bytes) {
        if (at < w->windowAt || at >= w->windowAt + w->windowBytes) {
            OVERLAPPED where = { 0 };
            w->windowAt = at / 65536 * 65536;
            w->windowBytes = 0;
            where.Offset = (DWORD)w->windowAt;
            where.OffsetHigh = (DWORD)(w->windowAt >> 32);
            if (!ReadFile(w->file, w->window, CHUNK, &w->windowBytes, &where)) return FALSE;
            if (at >= w->windowAt + w->windowBytes) { SetLastError(ERROR_HANDLE_EOF); return FALSE; }
        }
        const DWORD skip = (DWORD)(at - w->windowAt), part = min(bytes, w->windowBytes - skip);
        memcpy(to, w->window + skip, part);
        to += part, at += part, bytes -= part;
    }
    return TRUE;
}

static BOOL ReadMember(WORK *w, SLOT *slot)
{
    const DWORD header = slot->at ? sizeof(MEMBER) : sizeof(FIRST);
    const MEMBER *m = (const MEMBER *)slot->packed;
    if (!ReadSaved(w, w->fileAt, slot->packed, header)) return Fail(w, GetLastError() == ERROR_HANDLE_EOF ? EMMC_CUT_OFF : EMMC_READ_FILE, GetLastError(), slot->at);
    if (!IsMember(m, header) || m->raw != slot->rawBytes) return Fail(w, EMMC_DAMAGED, 0, slot->at);
    if (!ReadSaved(w, w->fileAt + header, slot->packed + header, m->bytes - header))
        return Fail(w, GetLastError() == ERROR_HANDLE_EOF ? EMMC_CUT_OFF : EMMC_READ_FILE, GetLastError(), slot->at);
    slot->packedBytes = m->bytes;
    w->fileAt += m->bytes;
    return TRUE;
}

static BOOL Unpack(WORK *w, SLOT *slot, void *scratch)
{
    tinfl_decompressor *d = scratch;
    const DWORD header = slot->at ? sizeof(MEMBER) : sizeof(FIRST), end = slot->packedBytes - 8;
    size_t in = end - header, out = slot->rawBytes;
    UINT32 crc, raw;
    memcpy(&crc, slot->packed + end, 4);
    memcpy(&raw, slot->packed + end + 4, 4);
    tinfl_init(d);
    if (tinfl_decompress(d, slot->packed + header, &in, slot->raw, slot->raw, &out, TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF) != TINFL_STATUS_DONE ||
        in != end - header || out != slot->rawBytes || raw != slot->rawBytes || crc != EmmcCrc(0, slot->raw, slot->rawBytes)) return Fail(w, EMMC_DAMAGED, 0, slot->at);
    if (w->crc) w->crc[slot->at / CHUNK] = crc;
    return TRUE;
}

/* Unpacks all of it and compares the hash. */
static BOOL CheckFile(WORK *w, const INFO_RAW *raw, const WCHAR *file, EMMC_PHASE phase)
{
    BYTE digest[32];
    if (!Pass(w, phase, ReadMember, Unpack, NULL, digest)) return FALSE;
    if (w->fileAt != raw->file) return Fail(w, EMMC_DAMAGED, 0, 0);
    if (memcmp(digest, raw->sha256, 32) || !ListAgrees(file, digest)) return Fail(w, EMMC_WRONG_HASH, 0, 0);
    return TRUE;
}

/* ---- the backup of what gets erased ---- */

static BOOL FindDisk(const EMMC_JOB *job, EMMC_DISK *disk);

/* job->saved: whether the newest backup is of what is on the eMMC now. */
static BOOL Saved(WORK *w, HANDLE disk, const EMMC_DISK *target)
{
    EMMC_JOB *job = w->job;
    INFO_RAW raw;
    EMMC_INFO info;
    BYTE state[32];
    BOOL checked;

    job->saved = EMMC_SAVED_NONE;
    if (!EmmcRemembered(job, target, FALSE, job->savedFile, job->savedDate, &checked)) return TRUE;
    HANDLE h = OpenBackup(job->savedFile, FALSE);
    const BOOL read = h != INVALID_HANDLE_VALUE && ReadInfo(h, &raw, &info) == EMMC_OK;
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (!read) return TRUE;
    if (!StateNow(w, disk, target->size, state)) return FALSE;
    checked = checked || (job->kind != EMMC_LOOK && job->kind != EMMC_INSTALL && !_wcsicmp(job->savedFile, job->file));    /* just now */
    job->saved = memcmp(state, raw.state, 32) ? EMMC_SAVED_OLD : checked ? EMMC_SAVED_CURRENT : EMMC_SAVED_UNCHECKED;
    return TRUE;
}

/* Anything but a half-written or empty eMMC can hold what is in no backup. */
static BOOL Holds(WORK *w, HANDLE disk, const EMMC_DISK *target)
{
    if (w->job->kind == EMMC_LOOK || w->job->kind == EMMC_INSTALL || target->ours || target->sector != 512) return TRUE;
    return !ReadAt(disk, 0, w->bounce, EDGE) || GptEntries(w->bounce, NULL) != 0;
}

/* Before the user is asked. */
static BOOL LookAtSaved(WORK *w)
{
    if (!FindDisk(w->job, &w->target)) return Fail(w, EMMC_NO_DISK, 0, 0);
    HANDLE disk = CreateFileW(w->target.path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, w->target.number == MAXDWORD ? 0 : FILE_FLAG_NO_BUFFERING, NULL);
    if (disk == INVALID_HANDLE_VALUE) return Fail(w, EMMC_NO_ACCESS, GetLastError(), 0);
    if (w->job->kind == EMMC_LOOK) w->job->rest = w->target.size - w->job->info.size;
    w->job->savedAsked = Holds(w, disk, &w->target);
    const BOOL ok = !w->job->savedAsked || Saved(w, disk, &w->target);
    CloseHandle(disk);
    return ok;
}

/* Right before the first write, unless the user wants no backup: there is a current one, and its file is read once more in full. */
static BOOL Gate(WORK *w)
{
    EMMC_JOB *job = w->job;
    const HANDLE file = w->file;
    const UINT64 size = w->size;
    INFO_RAW raw;
    EMMC_INFO info;

    if (job->noBackup || !Holds(w, w->disk, &w->target)) return TRUE;
    if (!Saved(w, w->disk, &w->target)) return FALSE;
    if (job->saved != EMMC_SAVED_CURRENT) return Fail(w, EMMC_NO_BACKUP, 0, 0);
    if (job->kind == EMMC_RESTORE && !_wcsicmp(job->savedFile, job->file)) return TRUE;    /* checked, and held open since */
    HANDLE h = OpenBackup(job->savedFile, FALSE);
    BOOL ok = h != INVALID_HANDLE_VALUE && ReadInfo(h, &raw, &info) == EMMC_OK;
    w->file = ok ? OpenBackup(job->savedFile, TRUE) : INVALID_HANDLE_VALUE;
    if (w->file != INVALID_HANDLE_VALUE) {
        w->size = raw.size;
        w->windowBytes = 0;
        ok = CheckFile(w, &raw, job->savedFile, EMMC_CHECKING_SAVED);
        CloseHandle(w->file);
    } else ok = FALSE;
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    w->file = file;
    w->size = size;
    w->windowBytes = 0;
    if (ok) return TRUE;
    Fail(w, EMMC_NO_BACKUP, 0, 0);
    if (job->result != EMMC_CANCELLED && job->result != EMMC_FAILED) {
        if (job->result != EMMC_READ_FILE) RememberBad(job, job->savedFile);
        job->result = EMMC_NO_BACKUP;
        job->saved = EMMC_SAVED_UNCHECKED;
    }
    return FALSE;
}

/* ---- restore ---- */

/* The part of [at, at + bytes) in the first (which 0) or last (1) EDGE bytes. */
static DWORD Edge(const WORK *w, int which, UINT64 at, DWORD bytes, DWORD *skip, BYTE **edge)
{
    const UINT64 from = which ? w->size - EDGE : 0, begin = max(at, from), end = min(at + bytes, from + EDGE);
    if (begin >= end) return 0;
    *skip = (DWORD)(begin - at);
    *edge = w->edge + which * EDGE + (begin - from);
    return (DWORD)(end - begin);
}

static BOOL WriteChunk(WORK *w, SLOT *slot)
{
    const BYTE *data = slot->raw;
    DWORD skip, bytes;
    BYTE *edge;
#ifdef EMMC_TEST
    if (w->job->testStopAt && w->written >= w->job->testStopAt) return Fail(w, EMMC_WRITE_DISK, ERROR_IO_DEVICE, slot->at);
#endif
    for (int i = 0; i < 2; i++)
        if ((bytes = Edge(w, i, slot->at, slot->rawBytes, &skip, &edge)) != 0) {
            if (data != w->bounce) memcpy(w->bounce, slot->raw, slot->rawBytes);    /* the hash still reads the slot */
            data = w->bounce;
            memcpy(edge, slot->raw + skip, bytes);
            memcpy(w->bounce + skip, w->blank + (edge - w->edge), bytes);
        }
    if (w->keptCount && data != w->bounce) {    /* pieces of it need a buffer that lies right */
        memcpy(w->bounce, data, slot->rawBytes);
        data = w->bounce;
    }
    for (DWORD at = 0; at < slot->rawBytes;) {
        DWORD to = slot->rawBytes;
        BOOL kept = FALSE;
        for (int i = 0; i < w->keptCount; i++) {
            const UINT64 from = w->kept[i].at, end = from + w->kept[i].bytes, here = slot->at + at;
            if (here >= from && here < end) kept = TRUE, to = (DWORD)min((UINT64)to, end - slot->at);
            else if (from > here && from < slot->at + to) to = (DWORD)(from - slot->at);
        }
        if (!kept && !WriteAt(w->disk, slot->at + at, data + at, to - at)) return Fail(w, EMMC_WRITE_DISK, GetLastError(), slot->at + at);
        at = to;
    }
    w->written += slot->rawBytes;
    return TRUE;
}

/* Back from the eMMC, with the edges as they will be. */
static BOOL ReadBack(WORK *w, SLOT *slot)
{
    DWORD skip, bytes;
    BYTE *edge;
    if (!ReadAt(w->disk, slot->at, slot->raw, slot->rawBytes)) return Fail(w, EMMC_READ_DISK, GetLastError(), slot->at);
    BYTE *before = w->keptData;
    for (int i = 0; i < w->keptCount; before += w->kept[i++].bytes) {
        const UINT64 from = max(slot->at, w->kept[i].at), to = min(slot->at + slot->rawBytes, w->kept[i].at + w->kept[i].bytes);
        if (from >= to) continue;
        if (memcmp(slot->raw + (from - slot->at), before + (from - w->kept[i].at), (size_t)(to - from))) return Fail(w, EMMC_DIFFERENT, 0, from);
        ZeroMemory(slot->raw + (from - slot->at), (size_t)(to - from));    /* as in the file */
    }
    for (int i = 0; i < 2; i++)
        if ((bytes = Edge(w, i, slot->at, slot->rawBytes, &skip, &edge)) != 0) {
            if (memcmp(slot->raw + skip, w->blank + (edge - w->edge), bytes)) return Fail(w, EMMC_DIFFERENT, 0, slot->at);
            memcpy(slot->raw + skip, edge, bytes);
        }
    return TRUE;
}

static BOOL Compare(WORK *w, SLOT *slot, void *scratch)
{
    (void)scratch;
    return EmmcCrc(0, slot->raw, slot->rawBytes) == w->crc[slot->at / CHUNK] || Fail(w, EMMC_DIFFERENT, 0, slot->at);
}

static BOOL PutHalf(WORK *w, int which, const BYTE *from, DWORD skip, DWORD bytes)
{
    const UINT64 at = (which ? w->size - EDGE : 0) + skip;
    BYTE *check = w->bounce + EDGE;
#ifdef EMMC_TEST
    if (w->job->testStopEdge && w->edges++ >= w->job->testStopEdge) return Fail(w, EMMC_WRITE_DISK, ERROR_IO_DEVICE, at);
#endif
    memcpy(w->bounce, from + skip, bytes);
    if (!WriteAt(w->disk, at, w->bounce, bytes) || (!FlushFileBuffers(w->disk) && w->target.number != MAXDWORD)) return Fail(w, EMMC_WRITE_DISK, GetLastError(), at);
    if (!ReadAt(w->disk, at, check, bytes)) return Fail(w, EMMC_READ_DISK, GetLastError(), at);
    return !memcmp(check, w->bounce, bytes) || Fail(w, EMMC_DIFFERENT, 0, at);
}

/* The first MB in two halves: at any moment either the partition table or the mark says what to keep. */
static BOOL PutEdge(WORK *w, int which, BOOL content)
{
    const BYTE *from = (content ? w->edge : w->blank) + which * EDGE;
    if (which || !w->keptCount) return PutHalf(w, which, from, 0, EDGE);
    return content ? PutHalf(w, 0, from, 0, MARK_AT) && PutHalf(w, 0, from, MARK_AT, EDGE - MARK_AT)
                   : PutHalf(w, 0, from, MARK_AT, EDGE - MARK_AT) && PutHalf(w, 0, from, 0, MARK_AT);
}

/* Before the partition table is cleared: where the partitions start. */
static BOOL OldPartitions(WORK *w)
{
    const UINT64 image = w->size;
    if (!ReadAt(w->disk, 0, w->bounce, EDGE)) return Fail(w, EMMC_READ_DISK, GetLastError(), 0);
    w->size = w->target.size;
    Ranges(w, w->bounce);
    w->size = image;
    return TRUE;
}

/* Behind a smaller image: the start of each partition that was there, so that nothing takes it for a file system. */
static BOOL WipeRest(WORK *w)
{
    const UINT64 image = w->size;
    BYTE *zero = w->bounce;
    if (w->target.size <= image) return TRUE;
    ZeroMemory(zero, CHUNK);
    for (int i = 0; i < w->ranges; i++)
        for (UINT64 at = max(w->range[i].from, image); at < w->range[i].to; at += CHUNK) {
            if (Cancelled(w)) return FALSE;
            if (!WriteAt(w->disk, at, zero, (DWORD)min((UINT64)CHUNK, w->range[i].to - at))) return Fail(w, EMMC_WRITE_DISK, GetLastError(), at);
        }
    const UINT64 from = max(image, w->target.size - EDGE);    /* and the copy of the old partition table */
    return WriteAt(w->disk, from, zero, (DWORD)(w->target.size - from)) || Fail(w, EMMC_WRITE_DISK, GetLastError(), from);
}

/* What stays must be at the same places on this eMMC; it is read now and compared at the end. */
static BOOL TakeKept(WORK *w, const INFO_RAW *raw)
{
    BYTE *first = w->bounce;
    ANDROID_LAYOUT *layout = (ANDROID_LAYOUT *)(w->bounce + EDGE);
    MARK *mark = (MARK *)(first + MARK_AT), *made = (MARK *)(w->blank + MARK_AT);
    UINT64 bytes = 0;
    UINT32 same = 0, keeps = 0;

    if (!raw->keptCount) return TRUE;
    if (!ReadAt(w->disk, 0, first, EDGE)) return Fail(w, EMMC_READ_DISK, GetLastError(), 0);
    memcpy(made->magic, kMark, sizeof kMark);
    made->count = raw->keptCount;
    memcpy(made->kept, raw->kept, sizeof made->kept);
    made->crc = EmmcCrc(0, made, offsetof(MARK, crc));
    if (memcmp(mark, made, sizeof *made)) {
        if (!AndroidLayout(first, w->size, w->target.sector, layout)) return Fail(w, EMMC_ELSEWHERE, 0, 0);
        for (int p = 0; p < layout->count; p++) {
            if (layout->part[p].what != ANDROID_KEEP) continue;
            keeps++;
            for (UINT32 i = 0; i < raw->keptCount; i++) same += layout->part[p].at == raw->kept[i].at && layout->part[p].bytes == raw->kept[i].bytes;
        }
        if (same != keeps || same != raw->keptCount) return Fail(w, EMMC_ELSEWHERE, 0, 0);
    }
    for (UINT32 i = 0; i < raw->keptCount; i++) bytes += raw->kept[i].bytes;
    w->keptData = VirtualAlloc(NULL, (SIZE_T)bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!w->keptData) return Fail(w, EMMC_FAILED, ERROR_NOT_ENOUGH_MEMORY, 0);
    BYTE *to = w->keptData;
    for (UINT32 i = 0; i < raw->keptCount; i++)
        for (UINT64 at = 0; at < raw->kept[i].bytes; at += EDGE) {
            const DWORD part = (DWORD)min((UINT64)EDGE, raw->kept[i].bytes - at);
            if (!ReadAt(w->disk, raw->kept[i].at + at, w->bounce, part)) return Fail(w, EMMC_READ_DISK, GetLastError(), raw->kept[i].at + at);
            memcpy(to, w->bounce, part);
            to += part;
        }
    w->keptCount = (int)raw->keptCount;
    memcpy(w->kept, raw->kept, sizeof w->kept);
    return TRUE;
}

/* Writes a backup (raw) or an image, w->size bytes, and compares. */
static void Restore(WORK *w, const INFO_RAW *raw, BOOL (*source)(WORK *, SLOT *), BOOL (*pack)(WORK *, SLOT *, void *))
{
    EMMC_JOB *job = w->job;
    BYTE digest[32];
    DWORD got;

    w->edge = VirtualAlloc(NULL, 2 * EDGE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    w->blank = VirtualAlloc(NULL, 2 * EDGE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!w->edge || !w->blank) { Fail(w, EMMC_FAILED, ERROR_NOT_ENOUGH_MEMORY, 0); return; }
    if (Cancelled(w) || !LockVolumes(w, TRUE) || !Gate(w) || !Dismount(w) || (raw && !TakeKept(w, raw))) return;
    if (!raw && !OldPartitions(w)) return;
    w->crc = VirtualAlloc(NULL, (SIZE_T)(w->size / CHUNK + 1) * sizeof(UINT32), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!w->crc) { Fail(w, EMMC_FAILED, ERROR_NOT_ENOUGH_MEMORY, 0); return; }

    job->incomplete = TRUE;
    if (!PutEdge(w, 0, FALSE) || !PutEdge(w, 1, FALSE)) return;    /* a restore that breaks off must not look like a good one */
    if (!raw && !WipeRest(w)) return;
    if (w->target.number != MAXDWORD) DeviceIoControl(w->disk, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0, NULL, 0, &got, NULL);
    if (!Pass(w, EMMC_WRITING, source, pack, WriteChunk, digest)) return;
    if (memcmp(digest, job->info.sha256, 32)) { Fail(w, EMMC_WRONG_HASH, 0, 0); return; }
    if (!FlushFileBuffers(w->disk) && w->target.number != MAXDWORD) { Fail(w, EMMC_WRITE_DISK, GetLastError(), 0); return; }
    if (!Pass(w, EMMC_COMPARING, ReadBack, Compare, NULL, digest)) return;
    if (memcmp(digest, job->info.sha256, 32)) { Fail(w, EMMC_DIFFERENT, 0, 0); return; }
    if (Cancelled(w)) return;
    Phase(job, EMMC_FINISHING, 0);
    if (!PutEdge(w, 1, TRUE) || !PutEdge(w, 0, TRUE)) return;
    job->incomplete = FALSE;
    /* A new Windows is left alone until it starts: Windows here would write to its volumes. */
    if (raw && w->target.number != MAXDWORD) DeviceIoControl(w->disk, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0, NULL, 0, &got, NULL);
}

/* ---- a Windows image ---- */

static BOOL ReadImage(WORK *w, SLOT *slot)
{
    if (!w->stream) return ReadAt(w->file, slot->at, slot->raw, slot->rawBytes) || Fail(w, EMMC_READ_FILE, GetLastError(), slot->at);
    if (!slot->at) StreamRewind(w->stream);
    const DWORD want = slot->rawBytes;
    const EMMC_RESULT result = StreamRead(w->stream, slot->raw, want, &slot->rawBytes);
    if (result != EMMC_OK) return Fail(w, result, result == EMMC_READ_FILE ? GetLastError() : 0, slot->at);
    if (w->size == MAXUINT64) {    /* the first time: how much it will be is a guess */
        LARGE_INTEGER file;
        if (GetFileSizeEx(w->file, &file))
            InterlockedExchange64(&w->job->total, (LONG64)((double)(slot->at + slot->rawBytes) * (double)file.QuadPart / (double)max(StreamPlace(w->stream), 1)));
        if (slot->rawBytes < want) w->size = slot->at + slot->rawBytes;
    } else if (slot->rawBytes < want) return Fail(w, EMMC_CUT_OFF, 0, slot->at);
    return slot->rawBytes != 0;
}

/* The first time through: is it one of ours, for this board, and is the eMMC large enough? */
static BOOL LookAtImage(WORK *w, SLOT *slot, void *scratch)
{
    WCHAR own[64];
    (void)scratch;
    if (!slot->at && (slot->rawBytes < EDGE || memcmp(slot->raw + 64 * 512, "RKNS", 4) || !GptIsWindows(slot->raw) || !GptEntries(slot->raw, &w->imageLast)))
        return Fail(w, EMMC_NOT_IMAGE, 0, 0);
    if (!slot->at && w->limit && (w->imageLast + 1) * 512 > w->limit) {
        w->job->info.size = (w->imageLast + 1) * 512;
        return Fail(w, EMMC_NO_ROOM, 0, 0);
    }
    if (!w->board) {
        const WCHAR *board = ImageBoard(slot->raw, slot->rawBytes);
        EmmcJobBoard(w->job, own);
        if (board && w->limit && wcscmp(board, own)) {
            wcscpy_s(w->job->info.board, ARRAYSIZE(w->job->info.board), board);
            return Fail(w, EMMC_WRONG_BOARD, 0, 0);
        }
        if (board) w->board = board;
    }
    return TRUE;
}

static BOOL SumChunk(WORK *w, SLOT *slot, void *scratch)
{
    (void)scratch;
    w->crc[slot->at / CHUNK] = EmmcCrc(0, slot->raw, slot->rawBytes);
    return TRUE;
}

/* x.img.sha256 beside x.img or x.img.gz: 1 = right, 0 = none, -1 = wrong */
static int ImageListed(const WCHAR *file, const BYTE digest[32])
{
    WCHAR list[MAX_PATH];
    char text[65], hex[65];
    DWORD got = 0;
    wcscpy_s(list, ARRAYSIZE(list), file);
    const size_t n = wcslen(list);
    if (n > 3 && !_wcsicmp(list + n - 3, L".gz")) list[n - 3] = 0;
    wcsncat_s(list, ARRAYSIZE(list), L".sha256", _TRUNCATE);
    HANDLE h = CreateFileW(list, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    if (!ReadFile(h, text, 64, &got, NULL)) got = 0;
    CloseHandle(h);
    text[got] = 0;
    Hex(digest, hex);
    return _stricmp(text, hex) ? -1 : 1;
}

static BOOL LookThrough(WORK *w)
{
    EMMC_JOB *job = w->job;
    BYTE digest[32];
    ZeroMemory(&job->info, sizeof job->info);
    if (!Pass(w, EMMC_CHECKING, ReadImage, LookAtImage, NULL, digest)) return FALSE;
    if (!w->board || w->size % 512 || w->imageLast != w->size / 512 - 1) return Fail(w, EMMC_NOT_IMAGE, 0, 0);
    const int listed = ImageListed(job->file, digest);
    if (listed < 0) return Fail(w, EMMC_WRONG_HASH, 0, 0);
    job->info.image = TRUE;
    job->info.unlisted = !listed;
    job->info.size = w->size;
    memcpy(job->info.sha256, digest, 32);
    wcscpy_s(job->info.board, ARRAYSIZE(job->info.board), w->board);
    return TRUE;
}

/* ---- all together ---- */

static BOOL FindDisk(const EMMC_JOB *job, EMMC_DISK *disk)
{
#ifdef EMMC_TEST
    if (job->testDisk) {
        const BOOL found = EmmcFindTest(job->testDisk, disk);
        if (job->testUnknown) disk->unknown = TRUE;
        return found;
    }
#endif
    (void)job;
    return EmmcFind(disk);
}

void EmmcJobBoard(const EMMC_JOB *job, WCHAR board[64])
{
#ifdef EMMC_TEST
    if (job->testBoard) { wcscpy_s(board, 64, job->testBoard); return; }
#endif
    (void)job;
    EmmcBoard(board, 64);
}

/* Whether the backup (raw) or the image in job->info may go onto this disk. */
static EMMC_RESULT Fits(const EMMC_JOB *job, const INFO_RAW *raw, const EMMC_DISK *disk)
{
    WCHAR board[64];
    BOOL known;
    EmmcJobBoard(job, board);
    if (raw && (disk->size != raw->size || disk->sector != raw->sector)) return EMMC_WRONG_SIZE;
    if (!raw && (disk->size < job->info.size || disk->sector != 512)) return EMMC_NO_ROOM;
    if (wcscmp(job->info.board, board)) return EMMC_WRONG_BOARD;
    if (disk->windows) return EMMC_WINDOWS_DISK;
    if (EmmcPathOnDisk(job->file, disk->number, &known)) return EMMC_ON_ITSELF;
    if (!known || disk->unknown) return EMMC_UNKNOWN_DRIVE;
    return EMMC_OK;
}

BOOL EmmcCanRestore(EMMC_JOB *job)
{
    INFO_RAW raw;
    EMMC_DISK disk;
    HANDLE h = OpenBackup(job->file, FALSE);
    job->kind = EMMC_RESTORE;
    job->error = 0;
    job->incomplete = FALSE;
    if (h == INVALID_HANDLE_VALUE) {
        job->error = GetLastError();
        job->result = EMMC_READ_FILE;
        return FALSE;
    }
    job->result = ReadInfo(h, &raw, &job->info);
    CloseHandle(h);
    if (job->result == EMMC_NOT_BACKUP || job->result == EMMC_CUT_OFF || job->result == EMMC_DAMAGED) RememberBad(job, job->file);
    if (job->result == EMMC_OK) job->result = FindDisk(job, &disk) ? Fits(job, &raw, &disk) : EMMC_NO_DISK;
    return job->result == EMMC_OK;
}

static BOOL OpenTarget(WORK *w, BOOL write)
{
    const DWORD direct = w->target.number == MAXDWORD ? 0 : FILE_FLAG_NO_BUFFERING | (write ? FILE_FLAG_WRITE_THROUGH : 0);
    if (w->target.unknown) return Fail(w, EMMC_UNKNOWN_DRIVE, 0, 0);
    if (w->target.windows) return Fail(w, EMMC_WINDOWS_DISK, 0, 0);
    w->disk = CreateFileW(w->target.path, write ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, direct, NULL);
    if (w->disk == INVALID_HANDLE_VALUE) return Fail(w, GetLastError() == ERROR_ACCESS_DENIED ? EMMC_NO_ACCESS : write ? EMMC_WRITE_DISK : EMMC_READ_DISK, GetLastError(), 0);
    return EmmcSameDisk(w->disk, &w->target) || Fail(w, EMMC_NO_DISK, 0, 0);
}

static BOOL Memory(WORK *w)
{
    SYSTEM_INFO system;
    GetSystemInfo(&system);
    w->threads = w->job->threads ? w->job->threads : (int)system.dwNumberOfProcessors;
    w->threads = min(max(w->threads, 1), THREADS_MOST);
    w->slots = w->threads + 3;
    w->memory = VirtualAlloc(NULL, (SIZE_T)w->slots * (CHUNK + PACKED_MOST) + 3 * CHUNK, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!w->memory) return Fail(w, EMMC_FAILED, ERROR_NOT_ENOUGH_MEMORY, 0);
    for (int i = 0; i < w->slots; i++) {
        w->slot[i].raw = w->memory + (SIZE_T)i * CHUNK;
        w->slot[i].packed = w->memory + (SIZE_T)w->slots * CHUNK + 3 * CHUNK + (SIZE_T)i * PACKED_MOST;
    }
    w->bounce = w->memory + (SIZE_T)w->slots * CHUNK;
    w->zeroMember = w->bounce + CHUNK;
    w->window = w->zeroMember + CHUNK;
    if (BCryptOpenAlgorithmProvider(&w->algorithm, BCRYPT_SHA256_ALGORITHM, NULL, 0)) return Fail(w, EMMC_FAILED, ERROR_NOT_SUPPORTED, 0);
    tdefl_compressor *c = VirtualAlloc(NULL, sizeof *c, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!c) return Fail(w, EMMC_FAILED, ERROR_NOT_ENOUGH_MEMORY, 0);
    w->zeroBytes = PackMember(c, sizeof(MEMBER), w->slot[0].raw, CHUNK, w->slot[0].packed);
    VirtualFree(c, 0, MEM_RELEASE);
    memcpy(w->zeroMember, w->slot[0].packed, w->zeroBytes);
    return w->zeroBytes || Fail(w, EMMC_FAILED, ERROR_INTERNAL_ERROR, 0);
}

static void Image(WORK *w)
{
    EMMC_JOB *job = w->job;
    const BOOL checked = job->kind == EMMC_INSTALL && job->held;
    LARGE_INTEGER size;
    BYTE magic[2];
    EMMC_RESULT result;

    if (checked) w->file = job->held, job->held = NULL;
    else w->file = OpenBackup(job->file, FALSE);
    if (w->file == INVALID_HANDLE_VALUE || !GetFileSizeEx(w->file, &size)) { Fail(w, EMMC_READ_FILE, GetLastError(), 0); return; }
    if (size.QuadPart < 1024) { Fail(w, EMMC_NOT_IMAGE, 0, 0); return; }
    if (!ReadAt(w->file, 0, magic, 2)) { Fail(w, EMMC_READ_FILE, GetLastError(), 0); return; }
    w->size = (UINT64)size.QuadPart;
    if (magic[0] == 0x1f && magic[1] == 0x8b) {
        w->size = MAXUINT64;
        w->stream = StreamNew(w->file);
        if (!w->stream) { Fail(w, EMMC_FAILED, ERROR_NOT_ENOUGH_MEMORY, 0); return; }
    }
    if (job->kind == EMMC_INSTALL || job->keepOpen) {
        if (!FindDisk(job, &w->target)) { Fail(w, EMMC_NO_DISK, 0, 0); return; }
        w->limit = w->target.size;
    }
    if (!Memory(w) || (!checked && !LookThrough(w))) return;
    if (job->kind == EMMC_LOOK) {
        if (!job->keepOpen) return;
        if (!LookAtSaved(w)) return;
        job->held = w->file, w->file = INVALID_HANDLE_VALUE;
        return;
    }
    w->size = job->info.size;
    result = FindDisk(job, &w->target) ? Fits(job, NULL, &w->target) : EMMC_NO_DISK;
    if (result != EMMC_OK) { Fail(w, result, 0, 0); return; }
    if (OpenTarget(w, TRUE)) Restore(w, NULL, ReadImage, SumChunk);
}

static void Run(WORK *w)
{
    EMMC_JOB *job = w->job;
    INFO_RAW raw;
    EMMC_RESULT result;

    if (job->kind == EMMC_ESTIMATE || job->kind == EMMC_BACKUP) {
        if (!FindDisk(job, &w->target)) { Fail(w, EMMC_NO_DISK, 0, 0); return; }
        if (!OpenTarget(w, FALSE) || !Memory(w)) return;
        w->size = w->target.size;
        ZeroMemory(&job->info, sizeof job->info);
        EmmcJobBoard(job, job->info.board);
        wcscpy_s(job->info.disk, ARRAYSIZE(job->info.disk), w->target.name);
        if (job->kind == EMMC_BACKUP) {
            BOOL known;    /* a drive that is locked would not say */
            if (EmmcPathOnDisk(job->file, w->target.number, &known)) { Fail(w, EMMC_ON_ITSELF, 0, 0); return; }
            if (!LockVolumes(w, FALSE)) return;
        }
        if (job->factory && !Android(w)) return;
        if (job->kind == EMMC_BACKUP) Backup(w);
        else Estimate(w);
        return;
    }

    if (job->kind == EMMC_LOOK || job->kind == EMMC_INSTALL) { Image(w); return; }

    const BOOL checked = job->kind == EMMC_RESTORE && job->held;
    if (checked) w->file = job->held, job->held = NULL;
    else w->file = OpenBackup(job->file, TRUE);
    HANDLE plain = w->file != INVALID_HANDLE_VALUE ? OpenBackup(job->file, FALSE) : INVALID_HANDLE_VALUE;    /* the other takes whole sectors only */
    if (plain == INVALID_HANDLE_VALUE) { Fail(w, EMMC_READ_FILE, GetLastError(), 0); return; }
    result = ReadInfo(plain, &raw, &job->info);
    CloseHandle(plain);
    if (result != EMMC_OK) { Fail(w, result, result == EMMC_READ_FILE ? GetLastError() : 0, 0); return; }
    w->size = raw.size;
    if (!Memory(w) || (!checked && !CheckFile(w, &raw, job->file, EMMC_CHECKING))) return;
    if (job->kind == EMMC_CHECK) {
        if (!job->keepOpen) return;
        if (!LookAtSaved(w)) return;
        job->held = w->file, w->file = INVALID_HANDLE_VALUE;
        return;
    }
    result = FindDisk(job, &w->target) ? Fits(job, &raw, &w->target) : EMMC_NO_DISK;
    if (result != EMMC_OK) { Fail(w, result, 0, 0); return; }
    if (OpenTarget(w, TRUE)) Restore(w, &raw, ReadMember, Unpack);
}

EMMC_RESULT EmmcRun(EMMC_JOB *job)
{
    WORK *w = VirtualAlloc(NULL, sizeof *w, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    job->result = EMMC_OK;
    job->error = 0;
    job->at = 0;
    job->incomplete = job->noList = job->inUse = job->savedAsked = FALSE;
    job->saved = EMMC_SAVED_NONE;
    job->rest = 0;
    job->packed = job->zeros = 0;
    Phase(job, EMMC_LOOKING, 0);
    if (!w) {
        job->result = EMMC_FAILED;
        job->error = ERROR_NOT_ENOUGH_MEMORY;
    } else {
        w->job = job;
        w->disk = w->file = INVALID_HANDLE_VALUE;
        InitializeSRWLock(&w->lock);
        InitializeConditionVariable(&w->moved);
        SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
        Run(w);
        SetThreadExecutionState(ES_CONTINUOUS);
        if (job->kind == EMMC_BACKUP || job->kind == EMMC_CHECK || job->kind == EMMC_RESTORE) {
            WCHAR board[64];
            EmmcJobBoard(job, board);
            Remember(job, job->file, board, &w->target);
        }
        if (w->stateHash) BCryptDestroyHash(w->stateHash);
        for (int i = 0; i < w->volumeCount; i++) CloseHandle(w->volumes[i]);
        if (w->disk != INVALID_HANDLE_VALUE) CloseHandle(w->disk);
        if (w->file != INVALID_HANDLE_VALUE) CloseHandle(w->file);
        if (w->algorithm) BCryptCloseAlgorithmProvider(w->algorithm, 0);
        if (w->memory) VirtualFree(w->memory, 0, MEM_RELEASE);
        if (w->crc) VirtualFree(w->crc, 0, MEM_RELEASE);
        if (w->edge) VirtualFree(w->edge, 0, MEM_RELEASE);
        if (w->blank) VirtualFree(w->blank, 0, MEM_RELEASE);
        if (w->keptData) VirtualFree(w->keptData, 0, MEM_RELEASE);
        if (w->stream) VirtualFree(w->stream, 0, MEM_RELEASE);
        if (w->android) VirtualFree(w->android, 0, MEM_RELEASE);
        VirtualFree(w, 0, MEM_RELEASE);
    }
    InterlockedExchange(&job->phase, EMMC_IDLE);
    return job->result;
}

static DWORD WINAPI JobThread(void *context)
{
    EMMC_JOB *job = context;
    const HWND window = job->window;
    const UINT message = job->message;
    EmmcRun(job);
    InterlockedExchange(&job->running, 0);
    if (window) PostMessageW(window, message, 0, 0);
    return 0;
}

BOOL EmmcStart(EMMC_JOB *job)
{
    if (job->running) return FALSE;
    if (job->thread) {
        WaitForSingleObject(job->thread, INFINITE);
        CloseHandle(job->thread);
    }
    if (job->held && job->kind != EMMC_RESTORE && job->kind != EMMC_INSTALL) CloseHandle(job->held), job->held = NULL;
    job->cancel = 0;
    job->running = 1;
    job->phase = EMMC_LOOKING;
    job->total = 0;
    job->thread = CreateThread(NULL, 0, JobThread, job, 0, NULL);
    if (!job->thread) job->running = 0, job->phase = EMMC_IDLE;
    return job->thread != NULL;
}

void EmmcClose(EMMC_JOB *job)
{
    if (job->thread) {
        WaitForSingleObject(job->thread, INFINITE);
        CloseHandle(job->thread);
        job->thread = NULL;
    }
    if (job->held) CloseHandle(job->held), job->held = NULL;
}
