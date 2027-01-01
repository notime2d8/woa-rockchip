/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Copyright (c) 2026, Notime2d8
 * Backs up a board's whole eMMC into one .img.gz file and restores it, or a
 * Rockchip Android on it without the user data and the device's own keys;
 * and writes a Windows image to it.
 * Used by RK3588 Control, VitaControl and emmcbackup.exe.
 *
 * The file is ordinary gzip: one member per 4 MB of the eMMC.  The header's
 * extra field holds each member's size, so that members unpack in parallel,
 * and in the first one what the backup is of and the SHA-256 of all of it. */
#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct EMMC_DISK {
    BOOL present;
    WCHAR path[260];        /* the disk's interface, never a disk number */
    DWORD number;           /* to compare with the volumes only */
    UINT64 size;
    DWORD sector;
    WCHAR name[64];
    BOOL windows;           /* Windows runs from it, or keeps its paging file there */
    BOOL ours;              /* a Windows of this project is on it (known to administrators only) */
    BOOL unknown;           /* Windows did not say of every drive which disk it is on */
    WCHAR letters[64];      /* its volumes with a letter, "D: E:" */
} EMMC_DISK;

typedef enum EMMC_KIND { EMMC_ESTIMATE, EMMC_BACKUP, EMMC_CHECK, EMMC_RESTORE, EMMC_LOOK, EMMC_INSTALL } EMMC_KIND;    /* LOOK: check a Windows image (.img, .img.gz) */

typedef enum EMMC_PHASE { EMMC_IDLE, EMMC_LOOKING, EMMC_SAVING, EMMC_CHECKING, EMMC_CHECKING_SAVED, EMMC_WRITING, EMMC_COMPARING, EMMC_FINISHING } EMMC_PHASE;    /* CHECKING_SAVED: the backup from before, ahead of an install */

typedef enum EMMC_RESULT {
    EMMC_OK, EMMC_CANCELLED, EMMC_NO_DISK, EMMC_WINDOWS_DISK, EMMC_VOLUME_BUSY, EMMC_NO_ACCESS,
    EMMC_FOLDER, EMMC_ON_ITSELF, EMMC_FAT, EMMC_SPACE, EMMC_READ_DISK, EMMC_WRITE_DISK, EMMC_READ_FILE, EMMC_WRITE_FILE,
    EMMC_NOT_BACKUP, EMMC_CUT_OFF, EMMC_DAMAGED, EMMC_WRONG_HASH, EMMC_WRONG_SIZE, EMMC_WRONG_BOARD, EMMC_DIFFERENT,
    EMMC_LAYOUT, EMMC_ELSEWHERE,    /* without user data: unknown partitions; the target keeps its keys at other places */
    EMMC_NOT_IMAGE, EMMC_NO_ROOM,
    EMMC_NO_BACKUP,                 /* no current, checked backup, and noBackup is not set */
    EMMC_IN_USE,                    /* backup: a program uses a drive on the eMMC, and evenInUse is not set */
    EMMC_UNKNOWN_DRIVE,
    EMMC_FAILED
} EMMC_RESULT;

/* The newest full backup of the eMMC, against what is on it now. */
typedef enum EMMC_SAVED { EMMC_SAVED_NONE, EMMC_SAVED_UNCHECKED, EMMC_SAVED_OLD, EMMC_SAVED_CURRENT } EMMC_SAVED;

/* What a backup file says about itself. */
typedef struct EMMC_INFO {
    UINT64 size;            /* of the eMMC */
    BYTE sha256[32];        /* of everything unpacked */
    WCHAR board[64], disk[64], date[32];
    BOOL factory;           /* Android without user data */
    BOOL changed;           /* and its boot files are not as the maker signed them */
    BOOL broken;            /* no partition table: of an eMMC that was written only in part */
    BOOL image;             /* a Windows image: only size, sha256 and board */
    BOOL unlisted;          /* one without a .sha256 file beside it */
    WCHAR kept[128];        /* what a restore of it leaves as it is */
} EMMC_INFO;

/* One job.  Zero it, fill in the first part, start it, read the rest at any time. */
typedef struct EMMC_JOB {
    EMMC_KIND kind;
    WCHAR file[MAX_PATH];   /* backup: the folder, afterwards the file made; check, restore: the file */
    BOOL keepOpen;          /* check, look: hold the file, so that a restore or install with the same job need not check it again */
    BOOL factory;           /* estimate, backup: Android without user data */
    BOOL noBackup;          /* install, restore: what is on the eMMC now may be lost */
    BOOL evenInUse;         /* backup: although a program uses a drive on the eMMC */
    HWND window;            /* gets message when the job ends; may be NULL */
    UINT message;
    UINT64 limit;           /* backup: stop when the file gets larger; 0 = no limit */
    int threads;            /* 0 = as many as processors */
#ifdef EMMC_TEST
    const WCHAR *testDisk;  /* a virtual disk or a file in place of the eMMC */
    const WCHAR *testBoard;
    UINT64 testStopAt;      /* restore: fail after so many bytes written */
    int testStopEdge;       /* and after so many writes to the first and last MB */
    BOOL testUnknown;
#endif

    volatile LONG cancel, running;
    volatile LONG phase;                /* EMMC_PHASE */
    volatile LONG64 done, total;        /* bytes of this phase */
    volatile LONG64 packed, zeros;      /* backup: size of the file; bytes in empty blocks */
    volatile LONG64 phaseStart;         /* GetTickCount64 */
    EMMC_RESULT result;
    DWORD error;                        /* Windows' error code, 0 = none */
    UINT64 at;                          /* where on the eMMC it failed */
    UINT64 estimate;                    /* estimate, backup: about the size of the file */
    BOOL incomplete;                    /* restore: the eMMC was changed and is not complete */
    BOOL noList;                        /* backup: the small text file could not be written */
    BOOL inUse;                         /* backup: a program used it meanwhile */
    EMMC_SAVED saved;                   /* look, and check for a restore: is there a current backup of what gets erased? */
    BOOL savedAsked;                    /* it matters for this one */
    WCHAR savedFile[MAX_PATH], savedDate[32];
    UINT64 rest;                        /* look: of the eMMC, behind the image */
    char problem[40];                   /* EMMC_LAYOUT: the partition; EMMC_VOLUME_BUSY, EMMC_IN_USE: the drive, "D:", or empty */
    EMMC_INFO info;
    HANDLE thread, held;
} EMMC_JOB;

BOOL EmmcFind(EMMC_DISK *disk);                 /* needs no administrator rights */
#ifdef EMMC_TEST
BOOL EmmcFindTest(const WCHAR *path, EMMC_DISK *disk);   /* a virtual disk or a file, never a real disk */
#endif
BOOL EmmcElevated(void);
void EmmcBoard(WCHAR *board, int count);        /* the name in the firmware */
EMMC_RESULT EmmcReadInfo(const WCHAR *file, EMMC_INFO *info);
BOOL EmmcCanRestore(EMMC_JOB *job);             /* at once, from the start of the file; else job->result says why */

/* The newest full backup, or (before) the newest from before Windows was put on the eMMC: it is still there, and of
 * this eMMC.  Backups and checks note it themselves.  date may be NULL.  Says nothing about what is on the eMMC now. */
BOOL EmmcRemembered(const EMMC_JOB *job, const EMMC_DISK *disk, BOOL before, WCHAR file[MAX_PATH], WCHAR date[32], BOOL *checked);
#ifdef EMMC_TEST
void EmmcForget(void);
#endif

BOOL EmmcStart(EMMC_JOB *job);                  /* on a thread of its own */
void EmmcClose(EMMC_JOB *job);                  /* waits for the end; frees the thread and the file */
EMMC_RESULT EmmcRun(EMMC_JOB *job);             /* on this thread */

/* Plain sentences for the window. */
void EmmcSizeText(UINT64 bytes, WCHAR *text, int count);
int EmmcPercent(const EMMC_JOB *job);
void EmmcProgressText(const EMMC_JOB *job, WCHAR *text, int count);
void EmmcSavedText(const EMMC_JOB *job, WCHAR *text, int count);         /* the backup beside the question whether to erase */
void EmmcResultText(const EMMC_JOB *job, WCHAR *text, int count);
const WCHAR *EmmcStartsText(const WCHAR *board);                         /* after an install: which Windows starts; may be empty */
void EmmcInfoText(const EMMC_INFO *info, WCHAR *text, int count);       /* what a file is a backup of */

#ifdef __cplusplus
}
#endif
