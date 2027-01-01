/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Copyright (c) 2026, Notime2d8
 * A Rockchip Android without its user data: what each partition's part of
 * the file is, and whether its boot files still are as the maker signed them. */
#include "internal.h"
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A partition that is not listed is not guessed at: such a backup is refused. */
static const struct { const char *name; ANDROID_DO what; BOOL needed; } kPartitions[] = {
    { "uboot", ANDROID_SAVE },       { "trust", ANDROID_SAVE },       { "resource", ANDROID_SAVE },
    { "dtbo", ANDROID_SAVE },        { "vbmeta", ANDROID_SAVE, TRUE }, { "boot", ANDROID_SAVE, TRUE },
    { "init_boot", ANDROID_SAVE },   { "vendor_boot", ANDROID_SAVE }, { "recovery", ANDROID_SAVE, TRUE },
    { "pvmfw", ANDROID_SAVE },       { "logo", ANDROID_SAVE },        { "baseparameter", ANDROID_SAVE },
    { "super", ANDROID_SAVE },       { "system", ANDROID_SAVE },      { "vendor", ANDROID_SAVE },
    { "product", ANDROID_SAVE },     { "odm", ANDROID_SAVE },         { "system_ext", ANDROID_SAVE },
    /* The recovery's own store.  Nothing says what a maker put there, so it has to be empty. */
    { "backup", ANDROID_EMPTY },
    /* Android formats these again. */
    { "userdata", ANDROID_WIPE, TRUE }, { "cache", ANDROID_WIPE },    { "metadata", ANDROID_WIPE },
    { "misc", ANDROID_COMMAND, TRUE },
    /* The device's own: the secure world's store, the last account, identity. */
    { "security", ANDROID_KEEP },    { "frp", ANDROID_KEEP },         { "persist", ANDROID_KEEP },
};

/* Serial number, network addresses and content keys, between the loader and the first partition. */
#define VENDOR_STORE (7168 * 512ull)
#define VENDOR_STORE_BYTES (512 * 512ull)
#define TABLE_BYTES (34 * 512ull)    /* protective MBR, partition table */
#define TAIL_BYTES (33 * 512ull)     /* its copy at the very end */

static UINT64 Get64(const BYTE *p) { UINT64 v; memcpy(&v, p, 8); return v; }
static UINT32 Get32(const BYTE *p) { UINT32 v; memcpy(&v, p, 4); return v; }
static UINT64 Big64(const BYTE *p) { return _byteswap_uint64(Get64(p)); }
static UINT32 Big32(const BYTE *p) { return _byteswap_ulong(Get32(p)); }

static BOOL Put(ANDROID_LAYOUT *layout, UINT64 at, UINT64 bytes, ANDROID_DO what, const char *name)
{
    if (layout->count == ANDROID_PARTS) return FALSE;
    ANDROID_PART *part = &layout->part[layout->count++];
    part->at = at;
    part->bytes = bytes;
    part->what = what;
    strcpy_s(part->name, sizeof part->name, name);
    return TRUE;
}

static int ByPlace(const void *a, const void *b)
{
    const UINT64 x = ((const ANDROID_PART *)a)->at, y = ((const ANDROID_PART *)b)->at;
    return x < y ? -1 : x > y;
}

const ANDROID_PART *AndroidFind(const ANDROID_LAYOUT *layout, const char *name)
{
    for (int i = 0; i < layout->count; i++)
        if (!strcmp(layout->part[i].name, name)) return &layout->part[i];
    return NULL;
}

/* first: the first GPT_BYTES of the eMMC.  FALSE: layout->problem says why. */
BOOL AndroidLayout(const BYTE *first, UINT64 size, DWORD sector, ANDROID_LAYOUT *layout)
{
    const UINT32 count = GptEntries(first, NULL);
    ZeroMemory(layout, sizeof *layout);
    strcpy_s(layout->problem, sizeof layout->problem, "no partition table");
    if (sector != 512 || !count) return FALSE;
    if (!Put(layout, 0, TABLE_BYTES, ANDROID_TABLE, "(table)") || !Put(layout, TABLE_BYTES, VENDOR_STORE - TABLE_BYTES, ANDROID_SAVE, "(loader)") ||
        !Put(layout, VENDOR_STORE, VENDOR_STORE_BYTES, ANDROID_KEEP, "vendor storage") || !Put(layout, size - TAIL_BYTES, TAIL_BYTES, ANDROID_TABLE, "(tail)")) return FALSE;
    for (UINT32 i = 0; i < count; i++) {
        static const BYTE none[16];
        const BYTE *e = first + 1024 + (size_t)i * 128;
        char name[37] = "";
        if (!memcmp(e, none, 16)) continue;
        for (int c = 0; c < 36; c++) name[c] = e[56 + 2 * c] < 127 && !e[57 + 2 * c] ? (char)e[56 + 2 * c] : '?';
        const UINT64 from = Get64(e + 32), to = Get64(e + 40);
        int k = 0;
        while (k < (int)ARRAYSIZE(kPartitions) && strcmp(kPartitions[k].name, name)) k++;
        sprintf_s(layout->problem, sizeof layout->problem, "%.36s", name[0] ? name : "a partition without a name");
        if (k == ARRAYSIZE(kPartitions) || from > to || to >= size / 512 || from * 512 < VENDOR_STORE + VENDOR_STORE_BYTES || AndroidFind(layout, name)) return FALSE;
        for (int p = 0; p < layout->count; p++)
            if (from * 512 < layout->part[p].at + layout->part[p].bytes && layout->part[p].at < (to + 1) * 512) return FALSE;
        if (!Put(layout, from * 512, (to - from + 1) * 512, kPartitions[k].what, name)) return FALSE;
    }
    for (int k = 0; k < (int)ARRAYSIZE(kPartitions); k++)
        if (kPartitions[k].needed && !AndroidFind(layout, kPartitions[k].name)) {
            sprintf_s(layout->problem, sizeof layout->problem, "no %s", kPartitions[k].name);
            return FALSE;
        }
    /* What is in none of them can be anything, as U-Boot's settings with the serial number: zeros. */
    qsort(layout->part, (size_t)layout->count, sizeof layout->part[0], ByPlace);
    strcpy_s(layout->problem, sizeof layout->problem, "too many partitions");
    for (int i = 1, count = layout->count; i < count; i++) {
        const UINT64 end = layout->part[i - 1].at + layout->part[i - 1].bytes;
        if (end < layout->part[i].at && !Put(layout, end, layout->part[i].at - end, ANDROID_WIPE, "(between)")) return FALSE;
    }
    qsort(layout->part, (size_t)layout->count, sizeof layout->part[0], ByPlace);
    layout->problem[0] = 0;
    return TRUE;
}

/* The table with new random IDs for the disk and the partitions, and its copy.  Android finds its partitions by name. */
BOOL AndroidNewTable(const BYTE *first, UINT64 size, ANDROID_LAYOUT *layout)
{
    static const BYTE none[16];
    BYTE *header = layout->table + 512, *entries = layout->table + 1024, *copy = layout->tail + TAIL_BYTES - 512;
    const UINT64 last = size / 512 - 1, one = 1, table = last - 32;
    const UINT32 count = GptEntries(first, NULL);
    BYTE id[(ANDROID_PARTS + 1) * 16];
    UINT32 used = 1;
    if (!count || BCryptGenRandom(NULL, id, sizeof id, BCRYPT_USE_SYSTEM_PREFERRED_RNG)) return FALSE;
    memcpy(layout->table, first, TABLE_BYTES);
    ZeroMemory(layout->table, 446);    /* boot code and a disk signature that nothing here uses */
    ZeroMemory(entries + (size_t)count * 128, (size_t)(128 - count) * 128);
    for (int i = 0; i <= ANDROID_PARTS; i++) id[16 * i + 7] = (BYTE)((id[16 * i + 7] & 15) | 0x40), id[16 * i + 8] = (BYTE)((id[16 * i + 8] & 63) | 0x80);
    for (UINT32 i = 0; i < count; i++) {
        BYTE *e = entries + (size_t)i * 128;
        if (!memcmp(e, none, 16)) ZeroMemory(e, 128);
        else if (used > ANDROID_PARTS) return FALSE;
        else memcpy(e + 16, id + 16 * used++, 16);
    }
    const UINT32 bytes = Get32(header + 12), sum = EmmcCrc(0, entries, (size_t)count * 128);
    ZeroMemory(header + 92, 512 - 92);
    if (bytes != 92 || Get64(header + 48) >= table) return FALSE;
    memcpy(header + 56, id, 16);
    memcpy(header + 88, &sum, 4);
    memcpy(header + 32, &last, 8);
    memcpy(layout->tail, entries, 128 * 128);
    memcpy(copy, header, 512);
    memcpy(copy + 24, &last, 8);
    memcpy(copy + 32, &one, 8);
    memcpy(copy + 72, &table, 8);
    for (int i = 0; i < 2; i++) {
        BYTE *h = i ? copy : header;
        ZeroMemory(h + 16, 4);
        const UINT32 own = EmmcCrc(0, h, 92);
        memcpy(h + 16, &own, 4);
    }
    return TRUE;
}

/* The order to the recovery that Rockchip's own factory image has in misc: erase the user data. */
static void Command(BYTE *misc, UINT64 bytes, UINT64 from, DWORD count)
{
    static const char what[] = "boot-recovery", how[] = "recovery\n--wipe_data\n";
    for (int copy = 0; copy < 2; copy++)
        for (int part = 0; part < 2; part++) {
            const char *text = part ? how : what;
            const UINT64 at = (UINT64)copy * 0x4000 + (UINT64)part * 0x40;
            for (UINT64 i = 0; text[i]; i++)
                if (at + i < bytes && at + i >= from && at + i < from + count) misc[at + i - from] = (BYTE)text[i];
        }
}

/* Turns what was read from the eMMC into what the file holds.  FALSE: a partition that has to be empty is not. */
BOOL AndroidStrip(const ANDROID_LAYOUT *layout, UINT64 at, BYTE *data, DWORD bytes)
{
    for (int i = 0; i < layout->count; i++) {
        const ANDROID_PART *p = &layout->part[i];
        const UINT64 from = max(at, p->at), to = min(at + bytes, p->at + p->bytes);
        if (from >= to || p->what == ANDROID_SAVE) continue;
        BYTE *here = data + (from - at);
        const DWORD count = (DWORD)(to - from);
        if (p->what == ANDROID_EMPTY) {
            for (DWORD n = 0; n < count; n++)
                if (here[n] != here[0] || (here[0] && here[0] != 0xff)) return FALSE;
            continue;
        }
        if (p->what == ANDROID_TABLE) {
            memcpy(here, (p->at ? layout->tail : layout->table) + (from - p->at), count);
            continue;
        }
        ZeroMemory(here, count);
        if (p->what == ANDROID_COMMAND) Command(here, p->bytes, from - p->at, count);
    }
    return TRUE;
}

/* ---- boot files as the maker signed them? ---- */

typedef struct READER { HANDLE disk; ANDROID_READ read; const ANDROID_LAYOUT *layout; BYTE *buffer; const volatile LONG *cancel; } READER;

#define BUFFER (1024 * 1024)
#define META (64 * 1024)

static BOOL Load(const READER *r, const ANDROID_PART *part, UINT64 at, BYTE *to, DWORD bytes)    /* both in sectors */
{
    return at + bytes <= part->bytes && r->read(r->disk, part->at + at, to, bytes);
}

/* Whether the partition holds what Android's signed list says about it. */
static BOOL Matches(const READER *r, const BYTE *d, UINT64 room)
{
    BCRYPT_ALG_HANDLE algorithm = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    BYTE digest[32];
    char name[37] = "";
    const UINT64 image = Big64(d + 16);
    const UINT32 names = Big32(d + 56), salt = Big32(d + 60), digests = Big32(d + 64);
    if (names > 36 || salt > 1024 || digests != 32 || 132ull + names + salt + digests > room || strncmp((const char *)d + 24, "sha256", 32)) return FALSE;
    memcpy(name, d + 132, names);
    const ANDROID_PART *part = AndroidFind(r->layout, name);
    if (!part || image > part->bytes) return FALSE;
    BOOL ok = !BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, NULL, 0) && !BCryptCreateHash(algorithm, &hash, NULL, 0, NULL, 0, 0) &&
              !BCryptHashData(hash, (BYTE *)d + 132 + names, salt, 0);
    for (UINT64 at = 0; ok && at < image && !*r->cancel; at += BUFFER) {
        const DWORD bytes = (DWORD)min((UINT64)BUFFER, image - at);
        ok = Load(r, part, at, r->buffer, (bytes + 511) & ~511u) && !BCryptHashData(hash, r->buffer, bytes, 0);
    }
    ok = ok && !BCryptFinishHash(hash, digest, 32, 0) && !memcmp(digest, d + 132 + names + salt, 32);
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    return ok;
}

/* vbmeta: META bytes.  Unsigned, switched off, or not what is on the eMMC: FALSE. */
static BOOL Signed(const READER *r, const BYTE *vbmeta, int depth)
{
    const UINT64 authentication = Big64(vbmeta + 12), auxiliary = Big64(vbmeta + 20), at = Big64(vbmeta + 96), bytes = Big64(vbmeta + 104);
    if (memcmp(vbmeta, "AVB0", 4) || !Big32(vbmeta + 28) || Big32(vbmeta + 120) || authentication > META || auxiliary > META ||
        256 + authentication + auxiliary > META || at > auxiliary || bytes > auxiliary - at) return FALSE;
    const BYTE *d = vbmeta + 256 + authentication + at, *end = d + bytes;
    while (end - d >= 16) {
        const UINT64 length = 16 + Big64(d + 8);
        if (length < 16 || length > (UINT64)(end - d)) return FALSE;
        if (Big64(d) == 2 && (length < 132 || !Matches(r, d, length))) return FALSE;
        if (Big64(d) == 4) {    /* the partition has a list of its own, behind its content */
            char name[37] = "";
            BYTE *foot = r->buffer;
            const UINT32 names = length >= 92 ? Big32(d + 20) : 37;
            if (names > 36 || 92ull + names > length || depth) return FALSE;
            memcpy(name, d + 92, names);
            const ANDROID_PART *part = AndroidFind(r->layout, name);
            if (part && part->what == ANDROID_SAVE) {
                BYTE *own;
                if (part->bytes < META || !Load(r, part, part->bytes - 512, foot, 512) || memcmp(foot + 448, "AVBf", 4)) return FALSE;
                const UINT64 where = Big64(foot + 448 + 20);
                if (where % 512 || where >= part->bytes || (own = VirtualAlloc(NULL, META, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE)) == NULL) return FALSE;
                const BOOL ok = Load(r, part, where, own, (DWORD)min((UINT64)META, part->bytes - where)) && Signed(r, own, depth + 1);
                VirtualFree(own, 0, MEM_RELEASE);
                if (!ok) return FALSE;
            }
        }
        d += length;
    }
    return TRUE;
}

/* The boot files only: system and vendor (in super) have no short sum, and are not looked at. */
BOOL AndroidChanged(HANDLE disk, ANDROID_READ read, const ANDROID_LAYOUT *layout, const volatile LONG *cancel)
{
    READER r = { disk, read, layout, VirtualAlloc(NULL, BUFFER + META, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE), cancel };
    if (!r.buffer) return TRUE;
    const ANDROID_PART *part = AndroidFind(layout, "vbmeta");
    BYTE *vbmeta = r.buffer + BUFFER;
    const BOOL ok = Load(&r, part, 0, vbmeta, (DWORD)min((UINT64)META, part->bytes)) && Signed(&r, vbmeta, 0);
    VirtualFree(r.buffer, 0, MEM_RELEASE);
    return !ok;
}

/* super's list of partitions has no "scratch": adb remount puts a changed system there. */
BOOL AndroidSuperPlain(HANDLE disk, ANDROID_READ read, const ANDROID_LAYOUT *layout)
{
    const ANDROID_PART *part = AndroidFind(layout, "super");
    READER r = { disk, read, layout, NULL, NULL };
    BOOL ok = FALSE;
    if (!part) return TRUE;
    r.buffer = VirtualAlloc(NULL, BUFFER, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!r.buffer) return FALSE;
    BYTE *b = r.buffer;
    if (Load(&r, part, 4096, b, 512) && Get32(b) == 0x616c4467) {    /* the geometry */
        const UINT32 most = Get32(b + 40), slots = Get32(b + 44);
        ok = most >= 512 && most <= BUFFER && most % 512 == 0 && slots && slots <= 8;
        for (UINT32 copy = 0; ok && copy < 2 * slots; copy++) {
            ok = Load(&r, part, 12288 + (UINT64)copy * most, b, most);
            if (!ok || (Get32(b) != 0x414c5030 && copy)) continue;    /* a slot that was never used */
            const UINT64 from = (UINT64)Get32(b + 8) + Get32(b + 80), count = Get32(b + 84), each = Get32(b + 88);
            ok = Get32(b) == 0x414c5030 && each >= 36 && each <= 4096 && count <= 1024 && from + count * each <= most;
            for (UINT64 i = 0; ok && i < count; i++) ok = strncmp((const char *)b + from + i * each, "scratch", 7) != 0;
        }
    }
    VirtualFree(r.buffer, 0, MEM_RELEASE);
    return ok;
}
