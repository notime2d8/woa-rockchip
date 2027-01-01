/*
 * corestest.c - vdpu383_cores.h with threads: every stream is a thread that
 * waits for each of its pictures, as the display driver's callers do.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

/* Synchronization events as Windows has them: a wait for any of several
 * takes the first one in the list that is set. */
typedef int BOOLEAN;
typedef unsigned ULONG;
typedef long LONG, NTSTATUS;
typedef void VOID, *PVOID;
typedef struct { long long QuadPart; } LARGE_INTEGER;
typedef struct { int Set; } KEVENT;
enum { FALSE, TRUE, SynchronizationEvent = 1, WaitAny = 1, Executive = 0, KernelMode = 0, IO_NO_INCREMENT = 0 };
#define STATUS_SUCCESS  0
#define STATUS_WAIT_0   0
#define STATUS_TIMEOUT  0x102

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static __thread int critical;

static LONG ReadAcquire(volatile LONG *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static LONG InterlockedExchange(volatile LONG *p, LONG v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }

static void KeInitializeEvent(KEVENT *e, int type, BOOLEAN set) { (void)type; e->Set = set; }
static void KeEnterCriticalRegion(void) { critical++; }
static void KeLeaveCriticalRegion(void) { critical--; }

static void KeSetEvent(KEVENT *e, int inc, BOOLEAN wait)
{
    (void)inc, (void)wait;
    pthread_mutex_lock(&lock);
    e->Set = 1;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
}

static NTSTATUS KeWaitForMultipleObjects(ULONG n, PVOID *o, int type, int why, int mode, BOOLEAN alert,
                                         LARGE_INTEGER *timeout, PVOID blocks)
{
    (void)type, (void)why, (void)mode, (void)alert, (void)blocks;
    pthread_mutex_lock(&lock);
    for (;;) {
        for (ULONG i = 0; i < n; i++)
            if (((KEVENT *)o[i])->Set) {
                ((KEVENT *)o[i])->Set = 0;
                pthread_mutex_unlock(&lock);
                return STATUS_WAIT_0 + (NTSTATUS)i;
            }
        if (timeout)            /* only a timeout of 0 is used */
            break;
        pthread_cond_wait(&cond, &lock);
    }
    pthread_mutex_unlock(&lock);
    return STATUS_TIMEOUT;
}

static NTSTATUS KeWaitForSingleObject(KEVENT *e, int why, int mode, BOOLEAN alert, LARGE_INTEGER *timeout)
{
    PVOID o = e;

    return KeWaitForMultipleObjects(1, &o, WaitAny, why, mode, alert, timeout, NULL);
}

#include "../../drivers/video/vdpu383/vdpu383_cores.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
                                  __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED); } } while (0)

#define PICTURES    60
#define PICTURE_US  4000

static V383_CORES cores;
static int busy[2], runs[2], tables;    /* plain: ThreadSanitizer shows a gate that lets two in */
static int decoding, both, one_fails;

struct stream { pthread_t t; int any, shown; };

static double now(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static void *stream(void *arg)
{
    struct stream *s = arg;

    for (int i = 0; i < PICTURES; i++) {
        ULONG c = v383_core_take(&cores, s->any);

        if (c == 1 && one_fails) {      /* driver.c V383CoreTake when core 1 does not come up */
            v383_cores_use(&cores, 1);
            v383_core_give(&cores, 1);
            c = v383_core_take(&cores, FALSE);
            CHECK(c == 0);
        }
        CHECK(critical == 1);
        CHECK(s->any || c == 0);
        CHECK(!busy[c]);
        busy[c] = 1;
        if (__atomic_add_fetch(&decoding, 1, __ATOMIC_RELAXED) == 2)
            __atomic_store_n(&both, 1, __ATOMIC_RELAXED);
        (void)*(volatile int *)&tables;
        usleep(PICTURE_US);
        CHECK(s->shown == i);           /* the one before is finished */
        s->shown++;
        busy[c] = 0;
        __atomic_sub_fetch(&decoding, 1, __ATOMIC_RELAXED);
        runs[c]++;
        v383_core_give(&cores, c);
        CHECK(critical == 0);
    }
    return NULL;
}

/* buffers freed, imported and taken back meanwhile */
static void *changer(void *arg)
{
    for (int i = 0; i < *(int *)arg; i++) {
        v383_cores_take_all(&cores);
        CHECK(!busy[0] && !busy[1]);
        tables++;
        v383_cores_give_all(&cores);
        usleep(700);
    }
    return NULL;
}

static double play(int streams, int count, int any, int changes)
{
    struct stream s[4] = { 0 };
    pthread_t c;
    double t = now();

    v383_cores_init(&cores);
    v383_cores_use(&cores, count);
    runs[0] = runs[1] = both = 0;
    for (int i = 0; i < streams; i++) {
        s[i].any = any;
        pthread_create(&s[i].t, NULL, stream, &s[i]);
    }
    if (changes)
        pthread_create(&c, NULL, changer, &changes);
    for (int i = 0; i < streams; i++) {
        pthread_join(s[i].t, NULL);
        CHECK(s[i].shown == PICTURES);
    }
    if (changes)
        pthread_join(c, NULL);
    CHECK(runs[0] + runs[1] == streams * PICTURES);
    CHECK(cores.Gate[0].Set && cores.Gate[1].Set);
    return now() - t;
}

int main(void)
{
    double one, two;

    play(1, 2, TRUE, 0);
    CHECK(runs[1] == 0);                /* one video never wakes core 1 */
    one = play(2, 1, TRUE, 0);
    CHECK(runs[1] == 0 && !both);       /* SecondCore 0 */
    two = play(2, 2, TRUE, 0);
    CHECK(both && runs[1] > PICTURES / 2 && two < one * 0.7);
    printf("2 streams: one core %.0f ms, two cores %.0f ms (%d + %d pictures)\n", one * 1e3, two * 1e3, runs[0],
           runs[1]);
    play(2, 2, FALSE, 0);
    CHECK(runs[1] == 0);                /* the test tool's handles */
    play(4, 2, TRUE, 50);
    CHECK(both);
    one_fails = 1;
    play(4, 2, TRUE, 50);
    CHECK(runs[1] == 0 && cores.Count == 1);

    /* the gate that is only tried */
    CHECK(v383_core_try(&cores, 1) && critical == 1);
    CHECK(!v383_core_try(&cores, 1) && critical == 1);
    v383_core_give(&cores, 1);
    CHECK(critical == 0 && cores.Gate[1].Set);

    printf(failures ? "corestest: %d FAILED\n" : "corestest: ok\n", failures);
    return failures != 0;
}
