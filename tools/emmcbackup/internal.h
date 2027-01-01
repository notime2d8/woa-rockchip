/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Copyright (c) 2026, Notime2d8 */
#pragma once
#include "emmcbackup.h"
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "miniz.h"

#define MB (1024u * 1024u)
#define EMMC_LEAST (16 * MB)     /* smaller is no eMMC */
#define EMMC_VOLUMES 64

UINT32 EmmcCrc(UINT32 crc, const void *data, size_t bytes);

/* image.c */
#define GPT_BYTES (1024 + 128 * 128)
typedef struct STREAM STREAM;
const WCHAR *ImageBoard(const BYTE *data, DWORD bytes);
UINT32 GptEntries(const BYTE *first, UINT64 *last);
BOOL GptIsWindows(const BYTE *first);
void Remember(const EMMC_JOB *job, const WCHAR *file, const WCHAR *board, const EMMC_DISK *disk);
void RememberBad(const EMMC_JOB *job, const WCHAR *file);
STREAM *StreamNew(HANDLE file);
void StreamRewind(STREAM *s);
UINT64 StreamPlace(const STREAM *s);
EMMC_RESULT StreamRead(STREAM *s, BYTE *out, DWORD want, DWORD *got);

/* android.c: a Rockchip Android without its user data */
#define ANDROID_PARTS 96
typedef enum ANDROID_DO { ANDROID_SAVE, ANDROID_EMPTY, ANDROID_WIPE, ANDROID_COMMAND, ANDROID_KEEP, ANDROID_TABLE } ANDROID_DO;    /* what is not saved: zeros in the file; KEEP: never written */
typedef struct ANDROID_PART { UINT64 at, bytes; ANDROID_DO what; char name[37]; } ANDROID_PART;
typedef struct ANDROID_LAYOUT { int count; ANDROID_PART part[ANDROID_PARTS]; char problem[40]; BYTE table[34 * 512], tail[33 * 512]; } ANDROID_LAYOUT;
typedef BOOL (*ANDROID_READ)(HANDLE disk, UINT64 at, void *data, DWORD bytes);
BOOL AndroidLayout(const BYTE *first, UINT64 size, DWORD sector, ANDROID_LAYOUT *layout);
const ANDROID_PART *AndroidFind(const ANDROID_LAYOUT *layout, const char *name);
BOOL AndroidNewTable(const BYTE *first, UINT64 size, ANDROID_LAYOUT *layout);
BOOL AndroidStrip(const ANDROID_LAYOUT *layout, UINT64 at, BYTE *data, DWORD bytes);
BOOL AndroidChanged(HANDLE disk, ANDROID_READ read, const ANDROID_LAYOUT *layout, const volatile LONG *cancel);
BOOL AndroidSuperPlain(HANDLE disk, ANDROID_READ read, const ANDROID_LAYOUT *layout);

/* emmcbackup.c */
void EmmcJobBoard(const EMMC_JOB *job, WCHAR board[64]);

/* disk.c */
int EmmcVolumes(DWORD number, WCHAR (*volumes)[64], int most, BOOL *unknown);    /* how many there are, at most that many written; unknown: Windows did not say it of all */
BOOL EmmcPathOnDisk(const WCHAR *path, DWORD number, BOOL *known);
BOOL EmmcSameDisk(HANDLE h, const EMMC_DISK *disk);
