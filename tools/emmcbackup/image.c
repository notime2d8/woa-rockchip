/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Copyright (c) 2026, Notime2d8
 * Windows images: which board one is for, the partition table, and reading
 * an ordinary .gz as one stream; and the backup made before an install. */
#include "internal.h"
#include <stdio.h>
#include <wchar.h>

/* A small file on each image's first volumes; it starts at a sector. */
static const struct { const WCHAR *board; const char *mark; } kImages[] = {
    { L"Indiedroid Nova", "Indiedroid Nova Windows TEST image\r\n" },
    { L"ODROID-M2", "ODROID-M2 Windows TEST image\r\n" },
    { L"RG Vita Pro", "RG Vita Pro EFI system partition\r\n" },
};

/* The board an image is for, if its mark is in these bytes. */
const WCHAR *ImageBoard(const BYTE *data, DWORD bytes)
{
    for (DWORD at = 0; at + 64 <= bytes; at += 512)
        for (int i = 0; i < (int)ARRAYSIZE(kImages); i++)
            if (data[at] == (BYTE)kImages[i].mark[0] && !memcmp(data + at, kImages[i].mark, strlen(kImages[i].mark))) return kImages[i].board;
    return NULL;
}

static UINT64 Get64(const BYTE *p) { UINT64 v; memcpy(&v, p, 8); return v; }
static UINT32 Get32(const BYTE *p) { UINT32 v; memcpy(&v, p, 4); return v; }

/* The number of entries of a sound partition table with 512-byte sectors in the first GPT_BYTES of a disk; 0 = none.  last: its last sector. */
UINT32 GptEntries(const BYTE *first, UINT64 *last)
{
    const BYTE *h = first + 512;
    BYTE header[512];
    if (memcmp(h, "EFI PART", 8) || Get32(h + 12) < 92 || Get32(h + 12) > 512) return 0;
    memcpy(header, h, 512);
    ZeroMemory(header + 16, 4);
    const UINT32 count = Get32(h + 80);
    if (EmmcCrc(0, header, Get32(h + 12)) != Get32(h + 16) || Get64(h + 72) != 2 || Get32(h + 84) != 128 || !count || count > 128 ||
        EmmcCrc(0, first + 1024, (size_t)count * 128) != Get32(h + 88)) return 0;
    if (last) *last = Get64(h + 32);
    return count;
}

/* Whether this is the table of one of our Windows images. */
BOOL GptIsWindows(const BYTE *first)
{
    static const BYTE esp[16] = { 0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11, 0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b };
    static const WCHAR *const names[] = { L"NOVA", L"WINPE", L"Windows" };
    const UINT32 count = GptEntries(first, NULL);
    int found = 0;
    for (UINT32 i = 0; i < count; i++) {
        const BYTE *e = first + 1024 + (size_t)i * 128;
        WCHAR name[37] = L"";
        memcpy(name, e + 56, 72);
        if (!memcmp(e, esp, 16)) found |= 1;
        for (int n = 0; n < 3; n++)
            if (!wcscmp(name, names[n])) found |= n == 2 ? 4 : 2;
    }
    return found == 7;
}

/* ---- gzip as a stream ---- */

#define IN_BYTES (1024 * 1024)
#define BEFORE 8    /* what the decompressor may have taken too much */

struct STREAM {
    tinfl_decompressor d;
    BYTE dict[TINFL_LZ_DICT_SIZE], in[BEFORE + IN_BYTES];
    HANDLE file;
    UINT64 place;       /* read of the file so far */
    size_t at, end;     /* in in */
    size_t dictAt, ready, readyAt;
    UINT32 crc, bytes;
    enum { HEAD, BODY, TAIL } state;
    BOOL started;
    DWORD error;
};

STREAM *StreamNew(HANDLE file)
{
    STREAM *s = VirtualAlloc(NULL, sizeof *s, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (s) s->file = file, s->at = s->end = BEFORE;
    return s;
}

void StreamRewind(STREAM *s)
{
    s->place = 0;
    s->at = s->end = BEFORE;
    s->dictAt = s->ready = 0;
    s->state = HEAD;
    s->started = FALSE;
}

UINT64 StreamPlace(const STREAM *s) { return s->place - (s->end - s->at); }

static BOOL Fill(STREAM *s)    /* only when all is used; FALSE at the end */
{
    OVERLAPPED where = { 0 };
    DWORD got = 0;
    memmove(s->in, s->in + s->end - BEFORE, BEFORE);
    where.Offset = (DWORD)s->place;
    where.OffsetHigh = (DWORD)(s->place >> 32);
    if (!ReadFile(s->file, s->in + BEFORE, IN_BYTES, &got, &where) && GetLastError() != ERROR_HANDLE_EOF) s->error = GetLastError();
    s->at = BEFORE;
    s->end = BEFORE + got;
    s->place += got;
    return got != 0;
}

static int Next(STREAM *s) { return s->at < s->end || Fill(s) ? s->in[s->at++] : -1; }

static EMMC_RESULT Head(STREAM *s)
{
    int h[10], c = 0;
    for (int i = 0; i < 10; i++)
        if ((h[i] = Next(s)) < 0) return EMMC_CUT_OFF;
    if (h[0] != 0x1f || h[1] != 0x8b || h[2] != 8 || h[3] & 0xe0) return EMMC_DAMAGED;
    if (h[3] & 4) {
        const int low = Next(s), high = Next(s);
        for (int n = low + 256 * high; n > 0 && c >= 0; n--) c = Next(s);
    }
    for (int text = 8; text <= 16; text *= 2)
        if (h[3] & text) while ((c = Next(s)) > 0) {}
    if (h[3] & 2) Next(s), c = Next(s);
    return c < 0 ? EMMC_CUT_OFF : EMMC_OK;
}

/* Unpacks up to want bytes; fewer only at the end. */
EMMC_RESULT StreamRead(STREAM *s, BYTE *out, DWORD want, DWORD *got)
{
    for (*got = 0; *got < want;) {
        if (s->ready) {
            const DWORD n = (DWORD)min((size_t)(want - *got), s->ready);
            memcpy(out + *got, s->dict + s->readyAt, n);
            s->crc = EmmcCrc(s->crc, s->dict + s->readyAt, n);
            s->bytes += n;
            s->readyAt += n, s->ready -= n;
            *got += n;
        } else if (s->state == HEAD) {
            if (s->at == s->end && !Fill(s)) return s->error ? EMMC_READ_FILE : s->started ? EMMC_OK : EMMC_CUT_OFF;
            const EMMC_RESULT result = Head(s);
            if (result != EMMC_OK) return s->error ? EMMC_READ_FILE : result;
            tinfl_init(&s->d);
            s->crc = s->bytes = 0;
            s->dictAt = 0;
            s->started = TRUE;
            s->state = BODY;
        } else if (s->state == BODY) {
            size_t in = s->end - s->at, made = sizeof s->dict - s->dictAt;
            const tinfl_status status = tinfl_decompress(&s->d, s->in + s->at, &in, s->dict, s->dict + s->dictAt, &made, TINFL_FLAG_HAS_MORE_INPUT);
            s->at += in;
            s->readyAt = s->dictAt, s->ready = made;
            s->dictAt = (s->dictAt + made) % sizeof s->dict;
            if (status == TINFL_STATUS_DONE) {
                s->at -= s->d.m_num_bits / 8;    /* still in its bit buffer */
                s->state = TAIL;
            } else if (status < 0) return EMMC_DAMAGED;
            else if (status == TINFL_STATUS_NEEDS_MORE_INPUT && s->at == s->end && !Fill(s)) return s->error ? EMMC_READ_FILE : EMMC_CUT_OFF;
        } else {
            UINT32 tail[2] = { 0 };
            for (int i = 0; i < 8; i++) {
                const int c = Next(s);
                if (c < 0) return s->error ? EMMC_READ_FILE : EMMC_CUT_OFF;
                tail[i / 4] |= (UINT32)c << 8 * (i % 4);
            }
            if (tail[0] != s->crc || tail[1] != s->bytes) return EMMC_DAMAGED;
            s->state = HEAD;
        }
    }
    return EMMC_OK;
}

/* ---- the backup from before an install ---- */

/* Two are remembered: the newest, and (Before) the newest that is not of a Windows of ours. */
static const WCHAR *Key(const EMMC_JOB *job, int i)
{
#ifdef EMMC_TEST
    if (job->testDisk) return i ? L"SOFTWARE\\EmmcBackupTest\\Before" : L"SOFTWARE\\EmmcBackupTest\\Newest";
#endif
    (void)job;
    return i ? L"SOFTWARE\\EmmcBackup\\Before" : L"SOFTWARE\\EmmcBackup\\Newest";
}

#ifdef EMMC_TEST
void EmmcForget(void) { RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\EmmcBackupTest"); }
#endif

static void Put(const WCHAR *key, const WCHAR *file, const WCHAR *hash, DWORD checked)
{
    if (hash) RegSetKeyValueW(HKEY_LOCAL_MACHINE, key, L"Sha256", REG_SZ, hash, (DWORD)(wcslen(hash) + 1) * sizeof(WCHAR));
    if (file) RegSetKeyValueW(HKEY_LOCAL_MACHINE, key, L"File", REG_SZ, file, (DWORD)(wcslen(file) + 1) * sizeof(WCHAR));
    RegSetKeyValueW(HKEY_LOCAL_MACHINE, key, L"Checked", REG_DWORD, &checked, sizeof checked);
}

static void HashText(const BYTE sha256[32], WCHAR hash[65])
{
    for (int i = 0; i < 32; i++) swprintf_s(hash + 2 * i, 3, L"%02x", sha256[i]);
}

/* A backup that was found damaged counts as not checked. */
void RememberBad(const EMMC_JOB *job, const WCHAR *file)
{
    for (int i = 0; i < 2; i++) {
        WCHAR known[MAX_PATH] = L"";
        DWORD bytes = sizeof known;
        if (!RegGetValueW(HKEY_LOCAL_MACHINE, Key(job, i), L"File", RRF_RT_REG_SZ, NULL, known, &bytes) && !_wcsicmp(known, file)) Put(Key(job, i), NULL, NULL, 0);
    }
}

/* At the end of a backup, check or restore that did not touch the eMMC. */
void Remember(const EMMC_JOB *job, const WCHAR *file, const WCHAR *board, const EMMC_DISK *disk)
{
    WCHAR hash[65];
    if (job->kind != EMMC_BACKUP && job->result != EMMC_OK) {
        const BOOL drive = job->result == EMMC_READ_FILE && (job->error == ERROR_CRC || job->error == ERROR_IO_DEVICE || job->error == ERROR_DISK_CORRUPT || job->error == ERROR_FILE_CORRUPT);
        if (drive || job->result == EMMC_NOT_BACKUP || job->result == EMMC_CUT_OFF || job->result == EMMC_DAMAGED || job->result == EMMC_WRONG_HASH) RememberBad(job, file);
        return;
    }
    if (job->result != EMMC_OK || job->info.factory || job->info.broken || wcscmp(job->info.board, board)) return;    /* a half-written eMMC is no way back */
    HashText(job->info.sha256, hash);
    for (int i = 0; i < 2; i++) {
        WCHAR known[65] = L"";
        DWORD bytes = sizeof known;
        if (job->kind == EMMC_BACKUP) {
            if (!i || !disk->ours) Put(Key(job, i), file, hash, 0);
        } else if (!RegGetValueW(HKEY_LOCAL_MACHINE, Key(job, i), L"Sha256", RRF_RT_REG_SZ, NULL, known, &bytes) && !_wcsicmp(known, hash)) Put(Key(job, i), file, NULL, 1);
    }
}

BOOL EmmcRemembered(const EMMC_JOB *job, const EMMC_DISK *disk, BOOL before, WCHAR file[MAX_PATH], WCHAR date[32], BOOL *checked)
{
    const WCHAR *key = Key(job, before != 0);
    WCHAR known[65] = L"", hash[65], board[64];
    DWORD bytes = MAX_PATH * sizeof(WCHAR), value = 0;
    EMMC_INFO info;
    *checked = FALSE;
    file[0] = 0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"File", RRF_RT_REG_SZ, NULL, file, &bytes)) return FALSE;
    bytes = sizeof known;
    RegGetValueW(HKEY_LOCAL_MACHINE, key, L"Sha256", RRF_RT_REG_SZ, NULL, known, &bytes);
    bytes = sizeof value;
    RegGetValueW(HKEY_LOCAL_MACHINE, key, L"Checked", RRF_RT_REG_DWORD, NULL, &value, &bytes);
    EmmcJobBoard(job, board);
    if (EmmcReadInfo(file, &info) != EMMC_OK || info.factory || info.size != disk->size || wcscmp(info.board, board)) { file[0] = 0; return FALSE; }
    HashText(info.sha256, hash);
    if (_wcsicmp(hash, known)) { file[0] = 0; return FALSE; }
    if (date) wcscpy_s(date, 32, info.date);
    *checked = value != 0;
    return TRUE;
}
