/*
 * vdpu383_cores.h - which core a decode runs on, and the gates that keep
 * everybody else off it. Only kernel events, so that tools/drvtest runs it
 * on the host (corestest.c).
 *
 * A decode that may run anywhere takes the first free core, core 0 when
 * both are: one video alone never wakes the second core. Whoever makes a
 * picture's call waits for its end before the next one of that stream, so
 * the pictures of a stream stay in order whichever cores they go to.
 *
 * The gates are synchronization events, not mutexes: the registry
 * breadcrumbs of a run need PASSIVE_LEVEL. They are held in a critical
 * region: frees and imports hold them in the caller's own thread, and a
 * thread suspended with one (Windows suspends the processes of Store apps,
 * Media Player's too) would stop every decode of every process. Only
 * v383_cores_take_all() waits for a gate while it holds another, and it
 * takes them in order.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */
#ifndef VDPU383_CORES_H
#define VDPU383_CORES_H

#define V383_MAX_CORES  2

typedef struct _V383_CORES {
    KEVENT          Gate[V383_MAX_CORES];
    volatile LONG   Count;          /* 2: decodes may also go to core 1 */
} V383_CORES;

static __inline VOID v383_cores_init(V383_CORES *C)
{
    KeInitializeEvent(&C->Gate[0], SynchronizationEvent, TRUE);
    KeInitializeEvent(&C->Gate[1], SynchronizationEvent, TRUE);
    C->Count = 1;
}

/* How many cores decodes may go to. */
static __inline VOID v383_cores_use(V383_CORES *C, LONG Count)
{
    (VOID)InterlockedExchange(&C->Count, Count);
}

/* A core's gate, held: the first free core's with Any, else core 0's. */
static __inline ULONG v383_core_take(V383_CORES *C, BOOLEAN Any)
{
    KeEnterCriticalRegion();
    if (Any && ReadAcquire(&C->Count) > 1) {
        PVOID g[V383_MAX_CORES] = { &C->Gate[0], &C->Gate[1] };

        return KeWaitForMultipleObjects(V383_MAX_CORES, g, WaitAny, Executive, KernelMode, FALSE, NULL,
                                        NULL) == STATUS_WAIT_0 + 1 ? 1 : 0;
    }
    (VOID)KeWaitForSingleObject(&C->Gate[0], Executive, KernelMode, FALSE, NULL);
    return 0;
}

static __inline VOID v383_core_give(V383_CORES *C, ULONG Core)
{
    KeSetEvent(&C->Gate[Core], IO_NO_INCREMENT, FALSE);
    KeLeaveCriticalRegion();
}

/* A core's gate if it is free now. */
static __inline BOOLEAN v383_core_try(V383_CORES *C, ULONG Core)
{
    LARGE_INTEGER now;

    now.QuadPart = 0;
    KeEnterCriticalRegion();
    if (KeWaitForSingleObject(&C->Gate[Core], Executive, KernelMode, FALSE, &now) == STATUS_SUCCESS)
        return TRUE;
    KeLeaveCriticalRegion();
    return FALSE;
}

/* No decode on any core until v383_cores_give_all(). */
static __inline VOID v383_cores_take_all(V383_CORES *C)
{
    ULONG i;

    KeEnterCriticalRegion();
    for (i = 0; i < V383_MAX_CORES; i++)
        (VOID)KeWaitForSingleObject(&C->Gate[i], Executive, KernelMode, FALSE, NULL);
}

static __inline VOID v383_cores_give_all(V383_CORES *C)
{
    ULONG i;

    for (i = 0; i < V383_MAX_CORES; i++)
        KeSetEvent(&C->Gate[i], IO_NO_INCREMENT, FALSE);
    KeLeaveCriticalRegion();
}

#endif /* VDPU383_CORES_H */
