// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Critical sections of all programs sleep on event objects (Parameters\EventLocks,
// default 1).
//
// Windows' helper functions for Interlocked* are full barriers only on
// processors with LSE atomics. Without them, EnterCriticalSection can look at
// the lock before its own wait entry is visible to others: nobody wakes it.
// Two threads that share a lock on two A72 cores stood still for good within
// seconds. With the compatibility flag AllocDebugInfoForCritSections, bit 22 of
// PEB->AppCompatFlags, ntdll waits on events instead, which cannot miss.
//
// ntdll reads the flag when a program starts. The first image notification of
// a process comes in its first thread, after its creator has set up the PEB and
// before ntdll runs.
#include <ntddk.h>
#include <intrin.h>
#include "locks.h"

#define PEB_LDR 0x18
#define PEB_APPCOMPAT_FLAGS 0x2C8
#define KACF_ALLOC_DEBUG_INFO 0x400000ull
#define ID_AA64ISAR0_EL1 0x4030   // op0 3, op1 0, CRn 0, CRm 6, op2 0, as _ReadStatusReg takes it

NTKERNELAPI PVOID NTAPI PsGetProcessPeb(PEPROCESS Process);

static BOOLEAN g_Set;

static VOID OnImage(PUNICODE_STRING Name, HANDLE ProcessId, PIMAGE_INFO Info)
{
    UNREFERENCED_PARAMETER(Name);
    UCHAR *peb = ProcessId ? PsGetProcessPeb(PsGetCurrentProcess()) : NULL;
    if (!peb || Info->SystemModeImage) {
        return;
    }
    __try {
        ProbeForWrite(peb, PEB_APPCOMPAT_FLAGS + sizeof(ULONG64), sizeof(ULONG64));
        if (!*(PVOID volatile *)(peb + PEB_LDR)) {
            *(volatile ULONG64 *)(peb + PEB_APPCOMPAT_FLAGS) |= KACF_ALLOC_DEBUG_INFO;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

VOID LocksStart(VOID)
{
    if (((ULONG64)_ReadStatusReg(ID_AA64ISAR0_EL1) >> 20 & 15) == 0) {
        g_Set = NT_SUCCESS(PsSetLoadImageNotifyRoutine(OnImage));
    }
}

VOID LocksStop(VOID)
{
    if (g_Set) {
        PsRemoveLoadImageNotifyRoutine(OnImage);
        g_Set = FALSE;
    }
}
