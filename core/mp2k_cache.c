/* mp2k_cache.c - decoded sample cache (bump allocator, cleared between songs) */
#include "mp2k.h"
#include <string.h>

#define MAX_ENTRIES 1024

static u8 *arena;
static u32 arenaSize, arenaUsed;
static mp2k_sample entries[MAX_ENTRIES];
static u32 nEntries;
/* tiny hash: addr -> index+1 */
#define HBITS 11
static u16 hash[1 << HBITS];

static const s8 deltaTable[16] = {0, 1, 4, 9, 16, 25, 36, 49, -64, -49, -36, -25, -16, -9, -4, -1};

void cache_init(void *a, u32 bytes)
{
    arena = (u8 *)a;
    arenaSize = bytes;
    cache_clear();
}

void cache_clear(void)
{
    arenaUsed = 0;
    nEntries = 0;
    memset(hash, 0, sizeof(hash));
}

u32 cache_used(void) { return arenaUsed; }
u32 cache_total(void) { return arenaSize; }

static u32 hidx(u32 a) { return ((a >> 2) * 2654435761u) >> (32 - HBITS); }

static mp2k_sample *find(u32 addr)
{
    u32 h = hidx(addr);
    for (u32 i = 0; i < (1u << HBITS); i++) {
        u16 v = hash[(h + i) & ((1 << HBITS) - 1)];
        if (!v) return 0;
        if (entries[v - 1].addr == addr) return &entries[v - 1];
    }
    return 0;
}

static void insert(u32 idx)
{
    u32 h = hidx(entries[idx].addr);
    for (u32 i = 0; i < (1u << HBITS); i++) {
        u16 *v = &hash[(h + i) & ((1 << HBITS) - 1)];
        if (!*v) { *v = idx + 1; return; }
    }
}

const mp2k_sample *cache_get(u32 wavaddr)
{
    mp2k_sample *e = find(wavaddr);
    if (e) return e->ok ? e : 0;
    if (nEntries >= MAX_ENTRIES) return 0;
    if (nEntries * 2 >= (1u << HBITS)) return 0;

    e = &entries[nEntries];
    memset(e, 0, sizeof(*e));
    e->addr = wavaddr;
    insert(nEntries);
    nEntries++;

    if (!rom_ok(wavaddr, 16)) return 0;
    u8 hdr[16];
    rom_read(wavaddr, hdr, 16);
    u16 type = hdr[0] | (hdr[1] << 8);
    u8 flags = hdr[3];
    u32 freq = hdr[4] | (hdr[5] << 8) | (hdr[6] << 16) | ((u32)hdr[7] << 24);
    u32 loopStart = hdr[8] | (hdr[9] << 8) | (hdr[10] << 16) | ((u32)hdr[11] << 24);
    u32 size = hdr[12] | (hdr[13] << 8) | (hdr[14] << 16) | ((u32)hdr[15] << 24);
    if (size == 0 || size > 0x400000) return 0;
    u32 need = (size + 1 + 3) & ~3u;
    if (arenaUsed + need > arenaSize) return 0;
    s8 *dst = (s8 *)(arena + arenaUsed);

    if (type == 0) {
        if (!rom_ok(wavaddr + 16, size)) return 0;
        rom_read(wavaddr + 16, dst, size);
    } else {
        /* DPCM: blocks of 33 bytes -> 64 samples */
        u32 blocks = (size + 63) / 64;
        if (!rom_ok(wavaddr + 16, blocks * 33)) return 0;
        u8 blk[33];
        u32 o = 0;
        for (u32 b = 0; b < blocks; b++) {
            rom_read(wavaddr + 16 + b * 33, blk, 33);
            s8 s = (s8)blk[0];
            s8 tmp[64];
            tmp[0] = s;
            s = (s8)(s + deltaTable[blk[1] & 15]);
            tmp[1] = s;
            for (int k = 2; k < 64; k += 2) {
                u8 by = blk[k / 2 + 1];
                s = (s8)(s + deltaTable[by >> 4]); tmp[k] = s;
                s = (s8)(s + deltaTable[by & 15]); tmp[k + 1] = s;
            }
            for (int k = 0; k < 64 && o < size; k++) dst[o++] = tmp[k];
        }
    }
    e->loop = (flags & 0xC0) ? 1 : 0;
    if (loopStart >= size) e->loop = 0;
    /* guard sample for interpolation */
    dst[size] = e->loop ? dst[loopStart] : dst[size - 1];
    arenaUsed += need;
    e->data = dst;
    e->size = size;
    e->loopStart = loopStart;
    e->freq = freq;
    e->ok = 1;
    return e;
}
