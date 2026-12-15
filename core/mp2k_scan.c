/* mp2k_scan.c - find the MP2K (m4a) song table inside a GBA ROM */
#include "mp2k.h"
#include <string.h>

const u16 mp2k_rate_table[13] = {13379, 5734, 7884, 10512, 13379, 15768, 18157, 21024, 26758, 31536, 36314, 40137, 42048};
const u16 mp2k_spf_table[13]  = {224, 96, 132, 176, 224, 264, 304, 352, 448, 528, 608, 672, 704};

/* m4aSongNumStart():
 *   push {lr}; lsl r0,#16; ldr r2,=gMPlayTable; ldr r1,=gSongTable; lsr r0,#13;
 *   add r0,r1; ldrh r3,[r0,#4]; lsl r1,r3,#1; add r1,r3; lsl r1,#2; add r1,r2;
 *   ldr r2,[r1]; ldr r1,[r0]; add r0,r2,#0; bl MPlayStart                       */
static const u8 kSelectSong[30] = {
    0x00, 0xB5, 0x00, 0x04, 0x07, 0x4A, 0x08, 0x49, 0x40, 0x0B, 0x40, 0x18, 0x83, 0x88, 0x59,
    0x00, 0xC9, 0x18, 0x89, 0x00, 0x89, 0x18, 0x0A, 0x68, 0x01, 0x68, 0x10, 0x1C, 0x00, 0xF0};

static u8  carry[32];
static u32 carryLen, carryAddr;
static u32 found;

/* fallback: runs of 8-byte entries {ROM pointer, u16 player, u16 player} */
#define MAX_CAND 48
static u32 candAddr[MAX_CAND], candLen[MAX_CAND];
static u32 nCand;
static u32 runStart[2], runLen[2];
static u32 prevWord, prevAddr;

void mp2k_scan_begin(void)
{
    carryLen = 0;
    carryAddr = 0;
    found = 0;
    nCand = 0;
    runStart[0] = runStart[1] = 0;
    runLen[0] = runLen[1] = 0;
    prevAddr = 0;
}

static void cand_add(u32 a, u32 n)
{
    if (n < 4) return;
    if (nCand < MAX_CAND) { candAddr[nCand] = a; candLen[nCand] = n; nCand++; return; }
    /* replace the shortest */
    u32 k = 0;
    for (u32 i = 1; i < MAX_CAND; i++) if (candLen[i] < candLen[k]) k = i;
    if (candLen[k] < n) { candAddr[k] = a; candLen[k] = n; }
}

static void run_word(u32 addr, u32 w)
{
    /* entry = (prev word at addr-4 = pointer, this word = players) */
    if (prevAddr + 4 == addr) {
        u32 ph = ((addr - 4) >> 2) & 1;
        u32 p = prevWord;
        int ok = (p >= ROM_BASE && p < ROM_BASE + 0x2000000 && !(p & 3) && (w & 0xFFFF) < 16 && (w >> 16) < 16);
        if (ok) {
            if (runLen[ph] && runStart[ph] + runLen[ph] * 8 == addr - 4) runLen[ph]++;
            else { cand_add(runStart[ph], runLen[ph]); runStart[ph] = addr - 4; runLen[ph] = 1; }
        } else if (runLen[ph] && runStart[ph] + runLen[ph] * 8 <= addr - 4) {
            cand_add(runStart[ph], runLen[ph]);
            runLen[ph] = 0;
        }
    }
    prevWord = w;
    prevAddr = addr;
}

/* also accepts compiler variants: push {lr}; lsl r0,#16; ldr rX,=mplay; ldr r1,=songs
 * (either order); lsr r0,#13; add r0,r1  -- the song table is the r1 literal */
static int match_variant(const u8 *q)
{
    if (q[0] != 0x00 || q[1] != 0xB5 || q[2] != 0x00 || q[3] != 0x04) return 0;
    if ((q[5] & 0xF8) != 0x48 || (q[7] & 0xF8) != 0x48) return 0;
    if (q[5] != 0x49 && q[7] != 0x49) return 0;
    if (q[8] != 0x40 || q[9] != 0x0B) return 0;
    if (!((q[10] == 0x40 && q[11] == 0x18) || (q[10] == 0x08 && q[11] == 0x18))) return 0;
    return 1;
}

static u32 lit(u32 insnAddr, u32 imm8);
static u32 count_songs(u32 table, int strict);

static int table_ok(u32 ss)
{
    u32 a1 = rom_u8(ss + 7) == 0x49 ? ss + 6 : ss + 4;
    u32 t = rom_u32(lit(a1, rom_u8(a1)));
    return rom_ok(t, 8) && count_songs(t, 0) > 0;
}

static u32 search(const u8 *p, u32 len, u32 addr)
{
    if (len < sizeof(kSelectSong)) return 0;
    u32 last = len - sizeof(kSelectSong);
    for (u32 i = addr & 1; i <= last; i += 2) {
        if (p[i] != 0x00 || p[i + 1] != 0xB5 || p[i + 2] != 0x00 || p[i + 3] != 0x04) continue;
        if (memcmp(p + i, kSelectSong, sizeof(kSelectSong)) == 0 || match_variant(p + i))
            if (table_ok(addr + i)) return addr + i;
    }
    return 0;
}

u32 mp2k_scan_feed(const u8 *chunk, u32 len, u32 addr)
{
    if (found) return found;
    if (!(addr & 3) && !(len & 3))
        for (u32 i = 0; i < len; i += 4)
            run_word(addr + i, chunk[i] | (chunk[i + 1] << 8) | (chunk[i + 2] << 16) | ((u32)chunk[i + 3] << 24));
    /* check the boundary: carry + head of chunk */
    if (carryLen && carryAddr + carryLen == addr) {
        u8 tmp[64];
        u32 n = len < 32 ? len : 32;
        memcpy(tmp, carry, carryLen);
        memcpy(tmp + carryLen, chunk, n);
        u32 r = search(tmp, carryLen + n, carryAddr);
        if (r) return found = r;
    }
    u32 r = search(chunk, len, addr);
    if (r) return found = r;
    /* keep the tail */
    u32 keep = len < 31 ? len : 31;
    keep &= ~1u;
    memcpy(carry, chunk + len - keep, keep);
    carryLen = keep;
    carryAddr = addr + len - keep;
    return 0;
}

static u32 lit(u32 insnAddr, u32 imm8)
{
    return ((insnAddr + 4) & ~3u) + imm8 * 4;
}

static int valid_header(u32 h)
{
    if (!rom_ok(h, 8)) return 0;
    u8 nt = rom_u8(h);
    if (nt > 16) return 0;
    if (nt == 0) return 1;
    u32 tone = rom_u32(h + 4);
    if (!rom_ok(tone, 12)) return 0;
    if (!rom_ok(h + 8, nt * 4)) return 0;
    for (int i = 0; i < nt; i++) {
        u32 t = rom_u32(h + 8 + i * 4);
        if (!rom_ok(t, 1)) return 0;
    }
    return 1;
}

void mp2k_read_header(mp2k_info *info)
{
    u8 h[0x10];
    memset(info->title, 0, sizeof(info->title));
    memset(info->code, 0, sizeof(info->code));
    if (!rom_ok(ROM_BASE + 0xA0, 16)) return;
    rom_read(ROM_BASE + 0xA0, h, 16);
    for (int i = 0; i < 12; i++) info->title[i] = (h[i] >= 0x20 && h[i] < 0x7F) ? h[i] : 0;
    for (int i = 0; i < 4; i++) info->code[i] = (h[12 + i] >= 0x20 && h[12 + i] < 0x7F) ? h[12 + i] : '?';
}

static u32 find_mode(u32 near)
{
    /* m4aSoundInit() passes a constant to m4aSoundMode(); look for a
     * literal that looks like a mode word close to m4aSongNumStart. */
    u32 best = 0, bestDist = 0xFFFFFFFF;
    u32 from = near > ROM_BASE + 0x2000 ? near - 0x2000 : ROM_BASE;
    from &= ~3u;
    for (u32 a = from; a < near + 0x2000; a += 4) {
        if (!rom_ok(a, 4)) break;
        /* skip the code of m4aSongNumStart itself: its instruction bytes
         * (c9 18 89 00 at +0x10) also look like a mode word */
        if (a >= near && a < near + 0x20) continue;
        u32 w = rom_u32(a);
        if (w & 0xFF000000) continue;
        u32 da = (w >> 20) & 0xF, fr = (w >> 16) & 0xF, vol = (w >> 12) & 0xF, ch = (w >> 8) & 0xF;
        u32 rv = w & 0xFF;
        if (da < 8 || da > 11) continue;
        if (fr < 1 || fr > 12) continue;
        if (vol < 1 || ch < 1 || ch > 12) continue;
        if (rv != 0 && !(rv & 0x80)) continue;
        u32 d = a > near ? a - near : near - a;
        if (a < near) d /= 2; /* m4aSoundInit usually precedes */
        if (d < bestDist) { bestDist = d; best = a; }
    }
    return best;
}

static int plausible_track(u32 t)
{
    /* the first command of a track is almost always >= 0x80 */
    u8 c = rom_u8(t);
    return c >= 0x80;
}

static u32 count_songs(u32 table, int strict)
{
    u32 n = 0, real = 0, lastGood = 0;
    while (n < 4096) {
        u32 e = table + n * 8;
        if (!rom_ok(e, 8)) break;
        u32 h = rom_u32(e);
        u32 ms = rom_u32(e + 4) & 0xFFFF;
        if (h == 0 && rom_u32(e + 4) == 0) { n++; continue; }  /* empty slot */
        if (ms > 32) break;
        if (!valid_header(h)) break;
        if (strict && rom_u8(h)) {
            if (!plausible_track(rom_u32(h + 8))) break;
            real++;
        }
        n++;
        lastGood = n;
    }
    n = lastGood;
    return strict ? (real >= 3 ? n : 0) : n;
}

/* fallback when the m4aSongNumStart pattern was not found */
static int finish_fallback(mp2k_info *info)
{
    u32 best = 0, bestN = 0;
    for (int ph = 0; ph < 2; ph++) { cand_add(runStart[ph], runLen[ph]); runLen[ph] = 0; }
    for (u32 i = 0; i < nCand; i++) {
        u32 n = count_songs(candAddr[i], 1);
        if (n > bestN) { bestN = n; best = candAddr[i]; }
    }
    if (bestN < 4) return 0;
    info->songTable = best;
    info->numSongs = bestN;
    info->selectSong = 0;
    return 1;
}

/* mode for fallback tables: look for the table address used as a literal,
 * then for a mode word near it (only possible with random access) */
void mp2k_find_mode_near(mp2k_info *info, u32 literalAddr)
{
    info->modeAddr = find_mode(literalAddr);
    info->mode = info->modeAddr ? rom_u32(info->modeAddr) : 0;
}

u32 mp2k_literal_feed(const u8 *chunk, u32 len, u32 addr, u32 value)
{
    for (u32 i = (4 - (addr & 3)) & 3; i + 4 <= len; i += 4) {
        u32 w = chunk[i] | (chunk[i + 1] << 8) | (chunk[i + 2] << 16) | ((u32)chunk[i + 3] << 24);
        if (w == value) return addr + i;
    }
    return 0;
}

int mp2k_scan_finish_table(mp2k_info *info, u32 table)
{
    info->selectSong = 0;
    info->songTable = table;
    info->numSongs = count_songs(table, 0);
    return info->numSongs > 0;
}

int mp2k_scan_finish(mp2k_info *info, u32 ss)
{
    info->selectSong = ss;
    info->songTable = info->mplayTable = info->numSongs = 0;
    info->mode = info->modeAddr = 0;
    if (!ss) return finish_fallback(info);
    if (!rom_ok(ss, 48)) return 0;
    /* the two ldr rX,[pc,#imm] at +4 and +6: r1 = song table */
    u32 a1 = rom_u8(ss + 7) == 0x49 ? ss + 6 : ss + 4;
    u32 a2 = a1 == ss + 6 ? ss + 4 : ss + 6;
    info->mplayTable = rom_u32(lit(a2, rom_u8(a2)));
    info->songTable = rom_u32(lit(a1, rom_u8(a1)));
    if (!rom_ok(info->songTable, 8)) return finish_fallback(info);
    u32 n = count_songs(info->songTable, 0);
    info->numSongs = n;
    info->modeAddr = find_mode(ss);
    if (info->modeAddr) info->mode = rom_u32(info->modeAddr);
    return n > 0;
}

int mp2k_scan_all(mp2k_info *info, void (*progress)(u32 done, u32 total))
{
    static u8 buf[0x4000];
    u32 sz = rom_size();
    mp2k_read_header(info);
    mp2k_scan_begin();
    u32 ss = 0;
    for (u32 off = 0; off < sz; off += sizeof(buf)) {
        u32 n = sz - off < sizeof(buf) ? sz - off : sizeof(buf);
        rom_read(ROM_BASE + off, buf, n);
        ss = mp2k_scan_feed(buf, n, ROM_BASE + off);
        if (ss) break;
        if (progress && (off & 0xFFFFF) == 0) progress(off, sz);
    }
    int ok = mp2k_scan_finish(info, ss);
    if (ok && !info->selectSong) {
        u32 lit = 0;
        for (u32 off = 0; off < sz && !lit; off += sizeof(buf)) {
            u32 n = sz - off < sizeof(buf) ? sz - off : sizeof(buf);
            rom_read(ROM_BASE + off, buf, n);
            lit = mp2k_literal_feed(buf, n, ROM_BASE + off, info->songTable);
        }
        if (lit) mp2k_find_mode_near(info, lit);
    }
    return ok;
}

u32 mp2k_song_header(const mp2k_info *info, u32 n)
{
    u32 h = rom_u32(info->songTable + n * 8);
    return h;
}
u16 mp2k_song_player(const mp2k_info *info, u32 n)
{
    return rom_u32(info->songTable + n * 8 + 4) & 0xFFFF;
}
int mp2k_song_tracks(const mp2k_info *info, u32 n)
{
    return rom_u8(mp2k_song_header(info, n));
}
