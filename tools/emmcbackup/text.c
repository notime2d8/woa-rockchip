/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Copyright (c) 2026, Notime2d8
 * What both windows say about a job. */
#include "internal.h"
#include <stdarg.h>
#include <stdio.h>
#include <wchar.h>

static void Say(WCHAR *text, int count, const WCHAR *format, ...)
{
    va_list args;
    va_start(args, format);
    _vsnwprintf_s(text, (size_t)count, _TRUNCATE, format, args);
    va_end(args);
}

void EmmcSizeText(UINT64 bytes, WCHAR *text, int count)
{
    const double gb = (double)bytes / (1024.0 * MB);
    if (gb >= 0.95) Say(text, count, gb < 99.95 ? L"%.1f GB" : L"%.0f GB", gb);
    else Say(text, count, L"%.0f MB", (double)bytes / MB);
}

int EmmcPercent(const EMMC_JOB *job)
{
    const LONG64 total = job->total, done = job->done;
    return total > 0 ? (int)min(100, done * 100 / total) : 0;
}

void EmmcProgressText(const EMMC_JOB *job, WCHAR *text, int count)
{
    static const WCHAR *const what[] = { L"", L"Looking at the eMMC", L"Saving", L"Checking the file", L"Checking the backup from before", L"Writing", L"Comparing", L"Finishing" };
    const LONG phase = job->phase;
    const LONG64 done = job->done, total = job->total;
    const double seconds = (double)((LONG64)GetTickCount64() - job->phaseStart) / 1000;
    WCHAR a[32], b[32], step[16] = L"";

    if (phase <= EMMC_LOOKING || phase == EMMC_FINISHING || total <= 0) {
        Say(text, count, L"%ls\x2026", what[phase < 0 || phase > EMMC_FINISHING ? 0 : phase]);
        return;
    }
    if (phase == EMMC_WRITING || phase == EMMC_COMPARING) Say(step, ARRAYSIZE(step), L"Step %d of 2: ", phase == EMMC_WRITING ? 1 : 2);
    EmmcSizeText((UINT64)done, a, ARRAYSIZE(a));
    EmmcSizeText((UINT64)total, b, ARRAYSIZE(b));
    if (seconds < 3 || done <= 0) {
        Say(text, count, L"%ls%ls, %ls of %ls", step, what[phase], a, b);
        return;
    }
    const double speed = (double)done / seconds, left = (double)(total - done) / speed;
    WCHAR time[48];
    if (left < 60) Say(time, ARRAYSIZE(time), L"less than a minute left");
    else Say(time, ARRAYSIZE(time), left < 90 ? L"about a minute left" : L"about %.0f minutes left", left / 60);
    Say(text, count, L"%ls%ls, %ls of %ls, %.0f MB/s, %ls", step, what[phase], a, b, speed / MB, time);
}

const WCHAR *EmmcStartsText(const WCHAR *board)
{
    return wcscmp(board, L"Indiedroid Nova") ? L"" :
        L"Later, without the card Windows starts from the eMMC; with this project's card in, the board asks which Windows to start.";
}

void EmmcInfoText(const EMMC_INFO *info, WCHAR *text, int count)
{
    WCHAR size[32];
    EmmcSizeText(info->size, size, ARRAYSIZE(size));
    if (info->image) {
        Say(text, count, L"Windows for %ls, %ls", info->board, size);
        return;
    }
    Say(text, count, info->factory ? L"%ls, Android without user data, eMMC of %ls (%ls), saved %ls" : info->broken ? L"%ls, eMMC of %ls (%ls) that was written only in part, saved %ls" : L"%ls, eMMC of %ls (%ls), saved %ls", info->board, size, info->disk, info->date);
}

void EmmcSavedText(const EMMC_JOB *job, WCHAR *text, int count)
{
    const WCHAR *name = wcsrchr(job->savedFile, L'\\');
    name = name ? name + 1 : job->savedFile;
    switch (job->saved) {
    case EMMC_SAVED_CURRENT:
        if (!_wcsicmp(job->savedFile, job->file)) { Say(text, count, L"The eMMC was not used since this backup was saved, %ls.", job->savedDate); break; }
        Say(text, count, L"Your backup of it: %ls, saved %ls. It is checked once more before anything is erased, which takes some minutes.", name, job->savedDate); break;
    case EMMC_SAVED_OLD: Say(text, count, L"No current backup: the eMMC was used since %ls was saved (%ls). What is newer is lost.", name, job->savedDate); break;
    case EMMC_SAVED_UNCHECKED: Say(text, count, L"There is no checked backup: %ls, saved %ls, was not checked yet or is damaged.", name, job->savedDate); break;
    default: Say(text, count, L"There is no backup of what is on the eMMC now. It is lost for good."); break;
    }
}

static void Problem(const EMMC_JOB *job, WCHAR *text, int count)
{
    WCHAR size[32];
    const WCHAR *simple = NULL;
    switch (job->result) {
    case EMMC_CANCELLED: simple = L"Cancelled."; break;
    case EMMC_NO_DISK: simple = L"The eMMC was not found."; break;
    case EMMC_WINDOWS_DISK: simple = L"Windows runs from the eMMC. Start Windows from a memory card or a USB drive to do this."; break;
    case EMMC_VOLUME_BUSY:
        if (job->problem[0]) Say(text, count, L"A program has a file open on drive %hs, which is on the eMMC. Close it and all windows of %hs, then try again.", job->problem, job->problem);
        else Say(text, count, L"A program uses the eMMC. Close other programs and try again.");
        return;
    case EMMC_NO_ACCESS: simple = L"Windows did not allow access to the eMMC. This needs administrator rights."; break;
    case EMMC_FOLDER: simple = L"This folder cannot be used. Choose another one."; break;
    case EMMC_ON_ITSELF: simple = L"The backup cannot be on the eMMC itself. Use another drive."; break;
    case EMMC_FAT: simple = L"This drive is FAT32, which cannot hold files over 4 GB. Use a drive with NTFS or exFAT."; break;
    case EMMC_SPACE:
        EmmcSizeText(job->estimate, size, ARRAYSIZE(size));
        Say(text, count, L"There is not enough room on this drive. The backup needs about %ls.", size);
        return;
    case EMMC_READ_DISK: simple = L"The eMMC could not be read."; break;
    case EMMC_WRITE_DISK: simple = L"The eMMC could not be written."; break;
    case EMMC_READ_FILE: simple = L"The backup file could not be read."; break;
    case EMMC_WRITE_FILE: simple = L"The backup file could not be written."; break;
    case EMMC_NOT_BACKUP: simple = L"This file is not a backup made by this program."; break;
    case EMMC_CUT_OFF: simple = L"This file is not complete: its end is missing. Copy or make it again."; break;
    case EMMC_DAMAGED: simple = L"This file is damaged. Copy or make it again."; break;
    case EMMC_WRONG_HASH: simple = L"This file is damaged: its checksum is wrong. Copy or make it again."; break;
    case EMMC_WRONG_SIZE: simple = L"This backup is from an eMMC of another size."; break;
    case EMMC_WRONG_BOARD: Say(text, count, L"This file is from another computer: %ls.", job->info.board); return;
    case EMMC_DIFFERENT: simple = L"The eMMC does not hold what was written to it. It may be worn out."; break;
    case EMMC_LAYOUT: Say(text, count, L"The user data cannot be left out safely here: the partitions are not as expected (%hs). Make a full backup instead.", job->problem); return;
    case EMMC_ELSEWHERE: simple = L"This eMMC has other partitions than the backup, so its own serial number and keys could not be kept."; break;
    case EMMC_NOT_IMAGE: simple = L"This file is not a Windows image of this project."; break;
    case EMMC_NO_BACKUP: EmmcSavedText(job, text, count); return;
    case EMMC_IN_USE:
        Say(text, count, L"A program uses drive %hs on the eMMC. Files that change while the backup is made can be missing or damaged in it. Close other programs, or save anyway.", job->problem[0] ? job->problem : "without a letter");
        return;
    case EMMC_UNKNOWN_DRIVE: simple = L"Windows did not say of every drive which disk it is on. Take out other cards and USB drives, then try again."; break;
    case EMMC_NO_ROOM: EmmcSizeText(job->info.size, size, ARRAYSIZE(size)); Say(text, count, L"This image needs an eMMC of %ls or more. Build a smaller one with --size.", size); return;
    default: simple = L"Something went wrong."; break;
    }
    Say(text, count, L"%ls", simple);
}

void EmmcResultText(const EMMC_JOB *job, WCHAR *text, int count)
{
    WCHAR problem[512], size[32], error[48] = L"";
    if (job->result == EMMC_OK) {
        const WCHAR *name = wcsrchr(job->file, L'\\');
        EmmcSizeText(job->kind == EMMC_ESTIMATE ? job->estimate : (UINT64)job->packed, size, ARRAYSIZE(size));
        if (job->kind == EMMC_ESTIMATE) Say(text, count, L"A backup will need about %ls.", size);
        else if (job->kind == EMMC_BACKUP) Say(text, count, L"Backup saved: %ls, %ls.%ls%ls%ls", name ? name + 1 : job->file, size, job->noList ? L" The text file beside it could not be written." : L"",
            job->info.broken ? L" But the eMMC has no partition table: it was written only in part, so this backup is no way back to a working system." : L"",
            job->inUse ? L" A program used the eMMC meanwhile: its newest files can be missing or damaged." : L"");
        else if (job->kind == EMMC_CHECK) Say(text, count, L"The backup is complete and undamaged.");
        else if (job->kind == EMMC_LOOK) Say(text, count, L"The image is complete%ls.", job->info.unlisted ? L"; there is no .sha256 file to compare it with" : L" and undamaged");
        else if (job->kind == EMMC_INSTALL) Say(text, count, L"Written and compared. Now shut down, take the card out and switch on: Windows sets itself up on the eMMC. %ls",
            EmmcStartsText(job->info.board));
        else if (job->info.factory) Say(text, count, L"Restored and compared. At its first start Android sets up its user data, which takes a few minutes.");
        else Say(text, count, L"Restored and compared: the eMMC is as it was when the backup was made.");
        return;
    }
    Problem(job, problem, ARRAYSIZE(problem));
    if (job->error && (job->result == EMMC_READ_DISK || job->result == EMMC_WRITE_DISK || job->result == EMMC_READ_FILE || job->result == EMMC_WRITE_FILE || job->result == EMMC_FAILED))
        Say(error, ARRAYSIZE(error), L" (Windows error %lu)", job->error);
    if (job->kind == EMMC_INSTALL) Say(text, count, job->incomplete ? L"%ls%ls The eMMC is NOT complete and will not start. Install again, or restore a backup." : L"%ls%ls Nothing was changed.", problem, error);
    else if (job->kind == EMMC_RESTORE)
        Say(text, count, job->incomplete ? L"%ls%ls The eMMC is NOT complete and will not start. You can restore again." : L"%ls%ls Nothing was changed.", problem, error);
    else Say(text, count, L"%ls%ls", problem, error);
}
