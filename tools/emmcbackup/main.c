/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Copyright (c) 2026, Notime2d8
 * emmcbackup.exe: the same without a window, and for the tests.
 *   emmcbackup find | estimate | backup <folder> | check <file> | restore <file> --erase
 *              look <image> | install <image> --erase
 * install and restore want a current and checked backup of what is on the
 * eMMC, or --no-backup.  backup --in-use: although a program
 * uses a drive on the eMMC.
 * The test build works on a virtual disk or a file only, never on an eMMC:
 *   --disk <\\.\PhysicalDriveN or file>   and   --board <name> --threads <n>
 *   --limit <MB> --factory (without user data) --stop <MB> --cancel <MB>
 *   --stop-edge <n> --unknown;  emmcbackuptest forget */
#include "emmcbackup.h"
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static EMMC_JOB g_job;

static BOOL WINAPI OnBreak(DWORD event)
{
    g_job.cancel = 1;
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT && g_job.thread) WaitForSingleObject(g_job.thread, 4500);    /* Windows ends the program after this */
    return TRUE;
}

int wmain(int argc, WCHAR **argv)
{
    static const struct { const WCHAR *name; EMMC_KIND kind; } kinds[] = {
        { L"estimate", EMMC_ESTIMATE }, { L"backup", EMMC_BACKUP }, { L"check", EMMC_CHECK }, { L"restore", EMMC_RESTORE },
        { L"look", EMMC_LOOK }, { L"install", EMMC_INSTALL },
    };
    WCHAR text[1024], last[1024] = L"";
    BOOL erase = FALSE;
    LONG64 cancelAt = 0;
    LONG phase = 0;
    int kind = -1;

    setlocale(LC_ALL, ".UTF8");

    for (int i = 0; argc > 1 && i < (int)ARRAYSIZE(kinds); i++)
        if (!wcscmp(argv[1], kinds[i].name)) kind = i;
    for (int i = 2; i < argc; i++) {
        const WCHAR *value = i + 1 < argc ? argv[i + 1] : L"";
        if (!wcscmp(argv[i], L"--erase")) { erase = TRUE; continue; }
        if (!wcscmp(argv[i], L"--no-backup")) { g_job.noBackup = TRUE; continue; }
        if (!wcscmp(argv[i], L"--in-use")) { g_job.evenInUse = TRUE; continue; }
#ifdef EMMC_TEST
        if (!wcscmp(argv[i], L"--unknown")) { g_job.testUnknown = TRUE; continue; }
        if (!wcscmp(argv[i], L"--ask")) { g_job.keepOpen = TRUE; continue; }
#endif
        if (!wcscmp(argv[i], L"--factory")) { g_job.factory = TRUE; continue; }
        if (argv[i][0] != L'-') {
            if (!GetFullPathNameW(argv[i], ARRAYSIZE(g_job.file), g_job.file, NULL)) return 2;
            continue;
        }
        if (!wcscmp(argv[i], L"--threads")) g_job.threads = _wtoi(value);
        else if (!wcscmp(argv[i], L"--limit")) g_job.limit = _wcstoui64(value, NULL, 10) << 20;
        else if (!wcscmp(argv[i], L"--cancel")) cancelAt = _wtoi64(value) << 20;
#ifdef EMMC_TEST
        else if (!wcscmp(argv[i], L"--disk")) g_job.testDisk = value;
        else if (!wcscmp(argv[i], L"--board")) g_job.testBoard = value;
        else if (!wcscmp(argv[i], L"--stop-edge")) g_job.testStopEdge = _wtoi(value);
        else if (!wcscmp(argv[i], L"--stop")) g_job.testStopAt = _wcstoui64(value, NULL, 10) << 20;
#endif
        else kind = -1;
        i++;
    }
#ifdef EMMC_TEST
    if (argc > 1 && !wcscmp(argv[1], L"forget")) { EmmcForget(); return 0; }
#endif
    if (argc > 1 && !wcscmp(argv[1], L"find")) {
        EMMC_DISK disk;
        if (!EmmcFind(&disk)) { printf("no eMMC\n"); return 1; }
        printf("eMMC '%ls', %llu bytes, sector %lu, disk %lu\n%ls\nWindows on it: %s, drives: %ls%s\n", disk.name, disk.size, disk.sector, disk.number, disk.path,
               disk.windows ? "yes" : "no", disk.letters[0] ? disk.letters : L"none", disk.unknown ? ", not known of all drives" : "");
        return 0;
    }
    if (kind < 0 || (kind && !g_job.file[0])) {
        printf("emmcbackup find | estimate | backup <folder> | check <file> | restore <file> --erase | look <image> | install <image> --erase\n"
               "install, restore: also a current, checked backup of what is on the eMMC, or --no-backup\n");
        return 2;
    }
    g_job.kind = kinds[kind].kind;
#ifdef EMMC_TEST
    if (g_job.kind != EMMC_LOOK && g_job.kind >= EMMC_RESTORE && !g_job.testDisk) { printf("the test build writes to --disk only\n"); return 2; }
#endif
    if ((g_job.kind == EMMC_RESTORE || g_job.kind == EMMC_INSTALL) && !erase) { printf("this erases the whole eMMC: add --erase\n"); return 2; }
    SetConsoleCtrlHandler(OnBreak, TRUE);
    const HMENU menu = g_job.kind == EMMC_RESTORE || g_job.kind == EMMC_INSTALL ? GetSystemMenu(GetConsoleWindow(), FALSE) : NULL;
    if (menu) EnableMenuItem(menu, SC_CLOSE, MF_BYCOMMAND | MF_GRAYED);    /* no closing by accident */
    const ULONGLONG start = GetTickCount64();
    if (!EmmcStart(&g_job)) return 1;
    for (int i = 0; WaitForSingleObject(g_job.thread, cancelAt ? 5 : 100) == WAIT_TIMEOUT; i++) {
        if (cancelAt && g_job.done >= cancelAt && ((g_job.kind != EMMC_RESTORE && g_job.kind != EMMC_INSTALL) || g_job.phase >= EMMC_WRITING)) g_job.cancel = 1;
        if (i % 50 && g_job.phase == phase) continue;
        phase = g_job.phase;
        EmmcProgressText(&g_job, text, ARRAYSIZE(text));
        if (wcscmp(text, last)) printf("%3d%% %ls\n", EmmcPercent(&g_job), text);
        wcscpy_s(last, ARRAYSIZE(last), text);
        fflush(stdout);
    }
    EmmcResultText(&g_job, text, ARRAYSIZE(text));
    const double seconds = (double)(GetTickCount64() - start) / 1000;
    printf("%ls\nresult %d error %lu at %llu incomplete %d packed %lld zeros %lld estimate %llu, %.1f s\n", text, g_job.result, g_job.error, g_job.at, g_job.incomplete,
           g_job.packed, g_job.zeros, g_job.estimate, seconds);
    if (g_job.info.factory) printf("without user data, %s, kept: %ls\n", g_job.info.changed ? "boot files CHANGED" : "boot files unchanged", g_job.info.kept);
    if (g_job.kind == EMMC_BACKUP && g_job.result == EMMC_OK) printf("file %ls\n", g_job.file);
    if (g_job.savedAsked) { EmmcSavedText(&g_job, text, ARRAYSIZE(text)); printf("saved %d: %ls rest %llu\n", g_job.saved, text, g_job.rest); }
    if (menu) EnableMenuItem(menu, SC_CLOSE, MF_BYCOMMAND | MF_ENABLED);
    const int result = g_job.result;
    EmmcClose(&g_job);
    return result ? 10 + result : 0;
}
