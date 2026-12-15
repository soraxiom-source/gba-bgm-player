/*
 * GBA BGM Player for Nintendo DS
 *  - Cartridge mode : plays the music of the GBA cartridge in Slot-2
 *  - ROM file mode  : plays the music of a .gba file on the microSD card
 * Songs are found automatically (MP2K / "Sappy" sound driver) and played by
 * our own MP2K implementation (core/mp2k_*.c).
 */
#include <nds.h>
#include <fat.h>
#ifdef TEST_NITRO
#include <filesystem.h>
#endif
#include <maxmod9.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>
#include "mp2k.h"
#include "romsrc.h"
#include "gfx.h"

#define VERSION "0.3.1"
#define CACHE_DIR  "/gbabgm"
#define CACHE_FILE "/gbabgm/cache.txt"
#define LAST_FILE  "/gbabgm/lastdir.txt"

enum { ST_MENU, ST_FILES, ST_SONGS };
static int state = ST_MENU;
static int fatOK;

static mp2k_info info;
static mp2k_player player;
static char srcName[256];
static char srcKey[320];

/* ------------------------------------------------------------------ */
/* audio stream                                                        */
/* ------------------------------------------------------------------ */
static int streamOpen;
static s16 fbuf[1024 * 2];
static u32 fpos, flen;
static int songRunning;   /* a song was started and has not been stopped by the user */

static mm_word on_stream(mm_word length, mm_addr dest, mm_stream_formats format)
{
    (void)format;
    s16 *d = (s16 *)dest;
    u32 n = length;
    while (n) {
        if (fpos >= flen) {
            mp2k_frame(&player, fbuf);
            flen = player.spf;
            fpos = 0;
        }
        u32 k = flen - fpos;
        if (k > n) k = n;
        memcpy(d, fbuf + fpos * 2, k * 4);
        d += k * 2;
        fpos += k;
        n -= k;
    }
    return length;
}

static void audio_open(u32 rate)
{
    if (streamOpen) { mmStreamClose(); streamOpen = 0; }
    mm_stream s;
    memset(&s, 0, sizeof(s));
    s.sampling_rate = rate;
    s.buffer_length = 4096;
    s.callback = on_stream;
    s.format = MM_STREAM_16BIT_STEREO;
    s.timer = MM_TIMER0;
    s.manual = true;
    fpos = flen = 0;
    mmStreamOpen(&s);
    streamOpen = 1;
}

static void audio_close(void)
{
    if (streamOpen) { mmStreamClose(); streamOpen = 0; }
}

static void pump(void)
{
    if (streamOpen) mmStreamUpdate();
}

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */
static u32 keysD, keysH;
static void read_keys(void)
{
    scanKeys();
    keysD = keysDown();
    keysH = keysHeld();
    u32 rep = keysDownRepeat();
    keysD |= rep & (KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT | KEY_L | KEY_R);
}

static void header_bar(u16 *s, const char *t)
{
    gfx_fill(s, 0, 0, 256, 15, C_SEL);
    gfx_text(s, 4, 2, t, C_TEXT, 256);
}

static void wait_frames(int n)
{
    while (n--) { swiWaitForVBlank(); pump(); }
}

/* ------------------------------------------------------------------ */
/* scan-result cache on the SD card                                    */
/* ------------------------------------------------------------------ */
/* value: "0828E6B8" (m4aSongNumStart) or "T08AA06C8,08001234" (table, mode literal) */
static const char *cache_lookup(const char *key)
{
    if (!fatOK) return 0;
    FILE *f = fopen(CACHE_FILE, "r");
    if (!f) return 0;
    static char line[512];
    const char *r = 0;
    while (fgets(line, sizeof(line), f)) {
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = 0;
        if (strcmp(line, key) == 0) { r = tab + 1; }
    }
    fclose(f);
    return r;
}

static void cache_store(const char *key, const char *val)
{
    if (!fatOK) return;
    mkdir(CACHE_DIR, 0777);
    FILE *f = fopen(CACHE_FILE, "a");
    if (!f) return;
    fprintf(f, "%s\t%s\n", key, val);
    fclose(f);
}

/* ------------------------------------------------------------------ */
/* song list                                                           */
/* ------------------------------------------------------------------ */
#define MAX_SONGS 4096
static u32 songHdr[MAX_SONGS];
static u8  songPlayer[MAX_SONGS];
static u8  songTracks[MAX_SONGS];
static u8  songDup[MAX_SONGS];
static u16 visible[MAX_SONGS];
static int nVisible;
static int bgmOnly = 1;
static int bgmPlayer;
static int cursor, top;
static int playingSong = -1;
static int autoNext = 1;
static u32 playFrames;

static void build_list(void)
{
    u32 n = info.numSongs > MAX_SONGS ? MAX_SONGS : info.numSongs;
    int cnt[33];
    memset(cnt, 0, sizeof(cnt));
    for (u32 i = 0; i < n; i++) {
        songHdr[i] = mp2k_song_header(&info, i);
        songPlayer[i] = mp2k_song_player(&info, i);
        songTracks[i] = rom_ok(songHdr[i], 1) ? rom_u8(songHdr[i]) : 0;
        songDup[i] = 0;
        for (u32 j = 0; j < i; j++) if (songHdr[j] == songHdr[i]) { songDup[i] = 1; break; }
        if (songTracks[i] >= 3 && songPlayer[i] < 33) cnt[songPlayer[i]]++;
        if ((i & 63) == 0) pump();
    }
    bgmPlayer = 0;
    for (int k = 1; k < 33; k++) if (cnt[k] > cnt[bgmPlayer]) bgmPlayer = k;
    nVisible = 0;
    for (u32 i = 0; i < n; i++) {
        if (bgmOnly && (songTracks[i] == 0 || songDup[i] || songPlayer[i] != bgmPlayer)) continue;
        visible[nVisible++] = i;
    }
    if (bgmOnly && nVisible < 3) { bgmOnly = 0; build_list(); return; }
    if (cursor >= nVisible) cursor = nVisible ? nVisible - 1 : 0;
}

/* ------------------------------------------------------------------ */
/* screens                                                             */
/* ------------------------------------------------------------------ */
static const char *rate_str(void)
{
    static char b[64];
    sprintf(b, "%luHz  %dch  残響%d", (unsigned long)player.rate, player.maxChans, player.reverb);
    return b;
}

static void draw_songs_top(void)
{
    u16 *s = scrTop;
    char b[320];
    gfx_clear(s, C_BG);
    header_bar(s, "GBA BGMプレイヤー  v" VERSION);
    sprintf(b, "ゲーム: %s (%s)", info.title[0] ? info.title : "?", info.code);
    gfx_text(s, 4, 18, b, C_TEXT, 252);
    sprintf(b, "%s %s", romsrc_kind() == SRC_CART ? "カートリッジ" : "ファイル:", romsrc_kind() == SRC_CART ? "" : srcName);
    gfx_text(s, 4, 31, b, C_DIM, 252);
    sprintf(b, "曲表 %08lX  全%lu曲", (unsigned long)info.songTable, (unsigned long)info.numSongs);
    gfx_text(s, 4, 44, b, C_DIM, 252);
    gfx_text(s, 4, 57, rate_str(), C_DIM, 252);
    gfx_fill(s, 0, 72, 256, 1, C_SEL);

    if (playingSong >= 0) {
        sprintf(b, "♪ 再生中  No.%03d", playingSong);
        gfx_text(s, 4, 78, b, C_HI, 252);
        u32 sec = playFrames / 60;
        sprintf(b, "時間 %02lu:%02lu   ループ %lu回", (unsigned long)(sec / 60), (unsigned long)(sec % 60), (unsigned long)player.loops);
        gfx_text(s, 4, 93, b, C_TEXT, 252);
        int v = mp2k_active_voices(&player);
        gfx_text(s, 4, 108, "発音数", C_TEXT, 252);
        for (int i = 0; i < 16; i++) gfx_fill(s, 44 + i * 9, 109, 7, 10, i < v ? C_BAR : C_SEL);
    } else {
        gfx_text(s, 4, 78, "停止中", C_DIM, 252);
    }
    sprintf(b, "自動で次の曲へ: %s", autoNext ? "ON" : "OFF");
    gfx_text(s, 4, 124, b, autoNext ? C_OK : C_DIM, 252);
    gfx_fill(s, 0, 140, 256, 1, C_SEL);
    gfx_text(s, 4, 144, "A:再生  B:停止  ↑↓:選曲  ←→ L R:ページ", C_DIM, 256);
    gfx_text(s, 4, 158, "X:自動送り  Y:BGMだけ/全部", C_DIM, 256);
    gfx_text(s, 4, 172, romsrc_kind() == SRC_CART ? "START:カート入れ替え  SELECT:もどる" : "SELECT:もどる", C_DIM, 256);
}

/* only the changing part of the top screen */
static void draw_songs_status(void)
{
    u16 *s = scrTop;
    char b[100];
    if (playingSong < 0) return;
    gfx_fill(s, 0, 92, 256, 30, C_BG);
    u32 sec = playFrames / 60;
    sprintf(b, "時間 %02lu:%02lu   ループ %lu回", (unsigned long)(sec / 60), (unsigned long)(sec % 60), (unsigned long)player.loops);
    gfx_text(s, 4, 93, b, C_TEXT, 252);
    int v = mp2k_active_voices(&player);
    gfx_text(s, 4, 108, "発音数", C_TEXT, 252);
    for (int i = 0; i < 16; i++) gfx_fill(s, 44 + i * 9, 109, 7, 10, i < v ? C_BAR : C_SEL);
}

#define ROWS 14
static void draw_songs_bottom(void)
{
    u16 *s = scrBot;
    char b[120];
    gfx_clear(s, C_BG);
    sprintf(b, "曲一覧  %s %d曲", bgmOnly ? "BGMだけ" : "全部", nVisible);
    header_bar(s, b);
    if (cursor < top) top = cursor;
    if (cursor >= top + ROWS) top = cursor - ROWS + 1;
    for (int r = 0; r < ROWS; r++) {
        int i = top + r;
        if (i >= nVisible) break;
        int song = visible[i];
        int y = 17 + r * 12;
        if (i == cursor) gfx_fill(s, 0, y - 1, 256, 12, C_SEL);
        u16 col = song == playingSong ? C_HI : C_TEXT;
        sprintf(b, "%s No.%03d", song == playingSong ? "♪" : "  ", song);
        gfx_text(s, 4, y, b, col, 256);
        sprintf(b, "%2dトラック  P%d%s", songTracks[song], songPlayer[song], songDup[song] ? " (重複)" : "");
        gfx_text(s, 96, y, b, songTracks[song] ? C_DIM : C_NG, 256);
    }
    if (nVisible > ROWS) {
        int h = 168 * ROWS / nVisible;
        if (h < 6) h = 6;
        int y = 16 + (168 - h) * top / (nVisible - ROWS);
        gfx_fill(s, 252, 16, 3, 168, C_SEL);
        gfx_fill(s, 252, y, 3, h, C_DIM);
    }
}

static void message(u16 *s, const char *l1, const char *l2, u16 c)
{
    gfx_fill(s, 0, 80, 256, 40, C_SEL);
    gfx_text(s, 8, 84, l1, c, 250);
    if (l2) gfx_text(s, 8, 100, l2, C_TEXT, 250);
}

/* ------------------------------------------------------------------ */
/* play control                                                        */
/* ------------------------------------------------------------------ */
static void play_song(int song)
{
    mp2k_stop(&player);
    playingSong = song;
    playFrames = 0;
    u32 h = songHdr[song];
    /* load samples first (this may take a moment for files on SD) */
    if (cache_used() > cache_total() * 3 / 4) cache_clear();
    gfx_fill(scrTop, 0, 76, 256, 46, C_BG);
    gfx_text(scrTop, 4, 78, "音色を読み込み中…", C_HI, 252);
    audio_close();               /* avoid a stutter while loading */
    mp2k_preload(&player, h);
    mp2k_start(&player, h);
    audio_open(player.rate);
    songRunning = 1;
    draw_songs_top();
    draw_songs_bottom();
}

static void stop_song(void)
{
    mp2k_stop(&player);
    playingSong = -1;
    songRunning = 0;
    draw_songs_top();
    draw_songs_bottom();
}

/* ------------------------------------------------------------------ */
/* opening a ROM (cart or file)                                        */
/* ------------------------------------------------------------------ */
static void progress(u32 done, u32 total)
{
    int w = total ? (int)((u64)done * 240 / total) : 0;
    gfx_fill(scrTop, 8, 130, 240, 10, C_SEL);
    gfx_fill(scrTop, 8, 130, w, 10, C_BAR);
}

static int open_current_rom(void)
{
    char b[200];
    memset(&info, 0, sizeof(info));
    mp2k_read_header(&info);
    gfx_clear(scrTop, C_BG);
    header_bar(scrTop, "GBA BGMプレイヤー");
    sprintf(b, "ゲーム: %s (%s)", info.title, info.code);
    gfx_text(scrTop, 4, 30, b, C_TEXT, 252);

    if (romsrc_kind() == SRC_CART)
        sprintf(srcKey, "CART|%s|%s", info.code, info.title);
    else
        sprintf(srcKey, "FILE|%s|%lu", srcName, (unsigned long)rom_size());

    const char *cv = cache_lookup(srcKey);
    u32 sel = 0;
    int ok = 0;
    if (cv && cv[0] == 'T') {
        char *e;
        u32 tbl = strtoul(cv + 1, &e, 16);
        u32 ma = *e == ',' ? strtoul(e + 1, 0, 16) : 0;
        ok = mp2k_scan_finish_table(&info, tbl);
        if (ok && ma) { info.modeAddr = ma; info.mode = rom_u32(ma); }
    } else if (cv) {
        sel = strtoul(cv, 0, 16);
        if (sel) ok = mp2k_scan_finish(&info, sel);
    }
    if (!ok) {
        gfx_text(scrTop, 4, 110, "曲の一覧表をさがしています…", C_HI, 252);
        static u8 buf[0x10000];
        u32 sz = rom_size();
        mp2k_scan_begin();
        sel = 0;
        for (u32 off = 0; off < sz; off += sizeof(buf)) {
            u32 n = romsrc_read_chunk(off, buf, sizeof(buf));
            if (!n) break;
            sel = mp2k_scan_feed(buf, n, ROM_BASE + off);
            if (sel) break;
            if ((off & 0x7FFFF) == 0) { progress(off, sz); swiWaitForVBlank(); }
        }
        progress(sz, sz);
        ok = mp2k_scan_finish(&info, sel);
        if (ok && !info.selectSong) {
            /* found by the table heuristic: look for the code that uses it */
            gfx_fill(scrTop, 0, 108, 256, 14, C_BG);
            gfx_text(scrTop, 4, 110, "音源の設定をさがしています…", C_HI, 252);
            u32 litA = 0;
            for (u32 off = 0; off < sz && !litA; off += sizeof(buf)) {
                u32 n = romsrc_read_chunk(off, buf, sizeof(buf));
                if (!n) break;
                litA = mp2k_literal_feed(buf, n, ROM_BASE + off, info.songTable);
                if ((off & 0x7FFFF) == 0) { progress(off, sz); swiWaitForVBlank(); }
            }
            if (litA) mp2k_find_mode_near(&info, litA);
        }
        if (ok) {
            char v[40];
            if (info.selectSong) sprintf(v, "%08lX", (unsigned long)info.selectSong);
            else sprintf(v, "T%08lX,%08lX", (unsigned long)info.songTable, (unsigned long)info.modeAddr);
            cache_store(srcKey, v);
        }
    }
    if (!ok) {
        message(scrTop, "このソフトの曲は見つかりませんでした", "（まだ対応していない音源の仕組みです）", C_NG);
        gfx_text(scrTop, 8, 170, "Bでもどる", C_DIM, 250);
        while (1) {
            swiWaitForVBlank();
            read_keys();
            if (keysD & (KEY_B | KEY_A | KEY_SELECT)) break;
        }
        return 0;
    }
    mp2k_init(&player, info.mode);
    cache_clear();
    audio_open(player.rate);
    bgmOnly = 1;
    cursor = top = 0;
    playingSong = -1;
    build_list();
    return 1;
}

/* cartridge hot swap: stop everything, wait, then read the new cart */
static int swap_cart(void)
{
    mp2k_stop(&player);
    playingSong = -1;
    songRunning = 0;
    audio_close();
    cache_clear();
    u16 *t = scrTop, *b = scrBot;
    gfx_clear(t, C_BG);
    header_bar(t, "カートの入れ替え");
    gfx_text(t, 8, 30, romsrc_cart_present() ? "音を止めました。" : "カートが抜かれました。音を止めました。", C_TEXT, 250);
    gfx_text(t, 8, 50, "1. いまのカートを抜く", C_TEXT, 250);
    gfx_text(t, 8, 66, "2. 次のカートをしっかり奥まで刺す", C_TEXT, 250);
    gfx_text(t, 8, 82, "3. Aボタンを押す", C_TEXT, 250);
    gfx_text(t, 8, 110, "※抜き差しの瞬間はセーブが壊れる", C_NG, 250);
    gfx_text(t, 8, 124, "  ことがあります。大事なセーブの", C_NG, 250);
    gfx_text(t, 8, 138, "  カートは電源を切って交換してね", C_NG, 250);
    gfx_clear(b, C_BG);
    header_bar(b, "カートの入れ替え");
    gfx_text(b, 8, 40, "A: 新しいカートを読む", C_HI, 250);
    gfx_text(b, 8, 60, "SELECT: モード選択にもどる", C_DIM, 250);
    while (1) {
        swiWaitForVBlank();
        read_keys();
        if (keysD & KEY_SELECT) return 0;
        if (keysD & KEY_A) {
            wait_frames(20); /* let the contacts settle */
            if (!romsrc_open_cart()) {
                gfx_fill(b, 0, 90, 256, 30, C_BG);
                gfx_text(b, 8, 94, "カートが読めません。刺し直してA", C_NG, 250);
                continue;
            }
            strcpy(srcName, "Slot-2");
            if (open_current_rom()) return 1;
            return 0;
        }
    }
}

/* ------------------------------------------------------------------ */
/* file browser                                                        */
/* ------------------------------------------------------------------ */
#define MAX_FILES 1024
static char curDir[512] = "/";
static char *fileName[MAX_FILES];
static u8   fileIsDir[MAX_FILES];
static int  nFiles, fcur, ftop;
static char namePool[96 * 1024];
static u32  poolUsed;

static int is_rom(const char *n)
{
    const char *e = strrchr(n, '.');
    return e && (!strcasecmp(e, ".gba") || !strcasecmp(e, ".agb") || !strcasecmp(e, ".bin"));
}

static int cmp_files(const void *a, const void *b)
{
    int ia = *(const int *)a, ib = *(const int *)b;
    if (fileIsDir[ia] != fileIsDir[ib]) return fileIsDir[ib] - fileIsDir[ia];
    return strcasecmp(fileName[ia], fileName[ib]);
}

static void load_dir(void)
{
    nFiles = 0;
    poolUsed = 0;
    fcur = ftop = 0;
    DIR *d = opendir(curDir);
    if (!d) return;
    static char *tmpName[MAX_FILES];
    static u8 tmpDir[MAX_FILES];
    int n = 0;
    if (strcmp(curDir, "/")) {
        tmpName[n] = ".."; tmpDir[n] = 1; n++;
    }
    struct dirent *e;
    while ((e = readdir(d)) && n < MAX_FILES) {
        if (e->d_name[0] == '.') continue;
        int dir = e->d_type == DT_DIR;
        if (!dir && !is_rom(e->d_name)) continue;
        u32 len = strlen(e->d_name) + 1;
        if (poolUsed + len > sizeof(namePool)) break;
        char *p = namePool + poolUsed;
        memcpy(p, e->d_name, len);
        poolUsed += len;
        tmpName[n] = p; tmpDir[n] = dir; n++;
    }
    closedir(d);
    static int order[MAX_FILES];
    int start = strcmp(curDir, "/") ? 1 : 0;
    for (int i = 0; i < n; i++) { fileName[i] = tmpName[i]; fileIsDir[i] = tmpDir[i]; order[i] = i; }
    qsort(order + start, n - start, sizeof(int), cmp_files);
    static char *sn[MAX_FILES];
    static u8 sd[MAX_FILES];
    for (int i = 0; i < n; i++) { sn[i] = fileName[order[i]]; sd[i] = fileIsDir[order[i]]; }
    for (int i = 0; i < n; i++) { fileName[i] = sn[i]; fileIsDir[i] = sd[i]; }
    nFiles = n;
    if (start && n > 1) fcur = 1;
}

/* go to the parent folder and put the cursor on the folder we came from */
static void go_up(void)
{
    char prev[256];
    char *p = strrchr(curDir, '/');
    snprintf(prev, sizeof(prev), "%s", p + 1);
    if (p == curDir) curDir[1] = 0;
    else *p = 0;
    load_dir();
    for (int i = 0; i < nFiles; i++) if (fileIsDir[i] && !strcmp(fileName[i], prev)) { fcur = i; break; }
}

static void save_lastdir(void)
{
    if (!fatOK) return;
    mkdir(CACHE_DIR, 0777);
    FILE *f = fopen(LAST_FILE, "w");
    if (f) { fputs(curDir, f); fclose(f); }
}

static void load_lastdir(void)
{
    FILE *f = fopen(LAST_FILE, "r");
    if (!f) return;
    char b[512];
    if (fgets(b, sizeof(b), f)) {
        DIR *d = opendir(b);
        if (d) { closedir(d); strcpy(curDir, b); }
    }
    fclose(f);
}

static void draw_files(void)
{
    u16 *s = scrBot;
    char b[600];
    gfx_clear(s, C_BG);
    header_bar(s, "ROMファイルをえらぶ");
    if (ftop > fcur) ftop = fcur;
    if (fcur >= ftop + ROWS) ftop = fcur - ROWS + 1;
    if (!nFiles) gfx_text(s, 8, 40, ".gba ファイルがありません", C_DIM, 250);
    for (int r = 0; r < ROWS; r++) {
        int i = ftop + r;
        if (i >= nFiles) break;
        int y = 17 + r * 12;
        if (i == fcur) gfx_fill(s, 0, y - 1, 256, 12, C_SEL);
        sprintf(b, "%s%s", fileIsDir[i] ? "[" : "", fileName[i]);
        int x = gfx_text(s, 4, y, b, fileIsDir[i] ? C_HI : C_TEXT, 248);
        if (fileIsDir[i]) gfx_text(s, x, y, "]", C_HI, 256);
    }
    u16 *t = scrTop;
    gfx_clear(t, C_BG);
    header_bar(t, "GBA BGMプレイヤー  ROM選択モード");
    gfx_text(t, 4, 20, "フォルダ:", C_DIM, 252);
    gfx_text(t, 4, 34, curDir, C_TEXT, 252);
    if (nFiles) {
        gfx_text(t, 4, 56, "えらんでいるもの:", C_DIM, 252);
        /* wrap the long name over up to 4 lines */
        const char *nm = fileName[fcur];
        char line[256];
        int y = 70;
        while (*nm && y < 130) {
            int k = 0, w = 0;
            const char *q = nm;
            while (*q) {
                int cl = ((u8)*q >= 0xF0) ? 4 : ((u8)*q >= 0xE0) ? 3 : ((u8)*q >= 0xC0) ? 2 : 1;
                int cw = cl == 1 ? 6 : 12;
                if (w + cw > 246) break;
                memcpy(line + k, q, cl);
                k += cl; q += cl; w += cw;
            }
            line[k] = 0;
            gfx_text(t, 4, y, line, C_TEXT, 252);
            nm = q;
            y += 13;
        }
    }
    gfx_text(t, 4, 158, "A:ひらく  B:上のフォルダ  ↑↓←→:えらぶ", C_DIM, 256);
    gfx_text(t, 4, 172, "SELECT:モード選択にもどる", C_DIM, 256);
}

/* ------------------------------------------------------------------ */
/* menu                                                                */
/* ------------------------------------------------------------------ */
static int menuCur;

static void draw_menu(const char *note)
{
    u16 *t = scrTop;
    gfx_clear(t, C_BG);
    header_bar(t, "GBA BGMプレイヤー  v" VERSION);
    gfx_text(t, 8, 30, "GBAソフトの曲を自動でさがして", C_TEXT, 250);
    gfx_text(t, 8, 44, "一覧から選んで聞けます。", C_TEXT, 250);
    gfx_text(t, 8, 66, "対応: 任天堂標準の音源ドライバー", C_DIM, 250);
    gfx_text(t, 8, 80, "      (ポケモンなど多くのソフト)", C_DIM, 250);
    gfx_text(t, 8, 102, "再生画面でSTARTを押すと", C_DIM, 250);
    gfx_text(t, 8, 116, "カートを入れ替えられます。", C_DIM, 250);
    if (note) gfx_text(t, 8, 140, note, C_NG, 250);
    gfx_text(t, 8, 172, "A:決定  START:終了", C_DIM, 250);

    u16 *s = scrBot;
    gfx_clear(s, C_BG);
    header_bar(s, "モードをえらんでください");
    const char *items[2] = {"カートリッジ直接モード (Slot-2)", "ROM選択モード (microSD)"};
    for (int i = 0; i < 2; i++) {
        int y = 50 + i * 40;
        if (i == menuCur) gfx_fill(s, 10, y - 8, 236, 28, C_SEL);
        gfx_text(s, 20, y, items[i], i == menuCur ? C_HI : C_TEXT, 246);
    }
    if (isDSiMode()) gfx_text(s, 20, 150, "※DSi/3DSにはSlot-2がありません", C_DIM, 250);
    if (!fatOK) gfx_text(s, 20, 164, "※microSDが読めません", C_DIM, 250);
}

/* ------------------------------------------------------------------ */
int main(void)
{
    gfx_init();
    keysSetRepeat(20, 4);
    draw_menu(0);
#ifdef TEST_NITRO
    fatOK = nitroFSInit(NULL);
    if (fatOK) chdir("nitro:/");
#else
    fatOK = fatInitDefault();
#endif

    mm_ds_system sys;
    memset(&sys, 0, sizeof(sys));
    sys.fifo_channel = FIFO_MAXMOD;
    mmInit(&sys);

    /* sample cache: as large as possible */
    void *arena = 0;
    u32 sz;
    for (sz = 2560 * 1024; sz >= 256 * 1024; sz -= 128 * 1024)
        if ((arena = malloc(sz))) break;
    cache_init(arena, arena ? sz : 0);
    mp2k_init(&player, 0);
    if (fatOK) load_lastdir();
    draw_menu(0);

    u32 lastSec = 0;
    while (1) {
        swiWaitForVBlank();
        pump();
        read_keys();

        if (state == ST_MENU) {
            if (keysD & (KEY_UP | KEY_DOWN)) { menuCur ^= 1; draw_menu(0); }
            if (keysD & KEY_START) break;
            if (keysD & KEY_A) {
                if (menuCur == 0) {
                    if (!romsrc_open_cart()) { draw_menu("Slot-2にGBAカートが見つかりません"); continue; }
                    strcpy(srcName, "Slot-2");
                    if (open_current_rom()) { state = ST_SONGS; draw_songs_top(); draw_songs_bottom(); }
                    else { romsrc_close(); draw_menu(0); }
                } else {
                    if (!fatOK) { draw_menu("microSDが読めません"); continue; }
                    load_dir();
                    state = ST_FILES;
                    draw_files();
                }
            }
        } else if (state == ST_FILES) {
            int old = fcur;
            if (keysD & KEY_UP) fcur--;
            if (keysD & KEY_DOWN) fcur++;
            if (keysD & (KEY_LEFT | KEY_L)) fcur -= ROWS;
            if (keysD & (KEY_RIGHT | KEY_R)) fcur += ROWS;
            if (fcur < 0) fcur = 0;
            if (fcur >= nFiles) fcur = nFiles - 1;
            if (fcur < 0) fcur = 0;
            if (fcur != old) draw_files();
            if (keysD & KEY_SELECT) { state = ST_MENU; draw_menu(0); continue; }
            if (keysD & KEY_B) {
                if (strcmp(curDir, "/")) { go_up(); draw_files(); }
            }
            if ((keysD & KEY_A) && nFiles) {
                if (fileIsDir[fcur]) {
                    if (!strcmp(fileName[fcur], "..")) {
                        go_up();
                    } else {
                        if (strlen(curDir) + strlen(fileName[fcur]) + 2 < sizeof(curDir)) {
                            if (strcmp(curDir, "/")) strcat(curDir, "/");
                            strcat(curDir, fileName[fcur]);
                        }
                        load_dir();
                    }
                    draw_files();
                } else {
                    static char path[800];
                    sprintf(path, "%s%s%s", curDir, strcmp(curDir, "/") ? "/" : "", fileName[fcur]);
                    snprintf(srcName, sizeof(srcName), "%s", fileName[fcur]);
                    save_lastdir();
                    if (romsrc_open_file(path) && open_current_rom()) {
                        state = ST_SONGS;
                        draw_songs_top();
                        draw_songs_bottom();
                    } else {
                        romsrc_close();
                        draw_files();
                    }
                }
            }
        } else if (state == ST_SONGS) {
            int old = cursor;
            if (keysD & KEY_UP) cursor--;
            if (keysD & KEY_DOWN) cursor++;
            if (keysD & (KEY_LEFT | KEY_L)) cursor -= ROWS;
            if (keysD & (KEY_RIGHT | KEY_R)) cursor += ROWS;
            if (cursor < 0) cursor = 0;
            if (cursor >= nVisible) cursor = nVisible - 1;
            if (cursor < 0) cursor = 0;
            if (cursor != old) draw_songs_bottom();
            if ((keysD & KEY_A) && nVisible) play_song(visible[cursor]);
            if (keysD & KEY_B) stop_song();
            if (keysD & KEY_X) { autoNext ^= 1; draw_songs_top(); }
            if (keysD & KEY_Y) {
                int cur = nVisible ? visible[cursor] : 0;
                bgmOnly ^= 1;
                build_list();
                for (int i = 0; i < nVisible; i++) if (visible[i] >= cur) { cursor = i; break; }
                draw_songs_bottom();
            }
            static int chk;
            int pulled = romsrc_kind() == SRC_CART && ++chk >= 20 && (chk = 0, !romsrc_cart_present());
            if (((keysD & KEY_START) || pulled) && romsrc_kind() == SRC_CART) {
                if (swap_cart()) { draw_songs_top(); draw_songs_bottom(); }
                else { romsrc_close(); state = ST_MENU; draw_menu(0); }
                continue;
            }
            if (keysD & KEY_SELECT) {
                stop_song();
                audio_close();
                int wasFile = romsrc_kind() == SRC_FILE;
                romsrc_close();
                if (wasFile) { state = ST_FILES; draw_files(); }
                else { state = ST_MENU; draw_menu(0); }
                continue;
            }
            /* playback bookkeeping */
            if (songRunning) {
                playFrames++;
                int next = 0;
                if (!player.playing) {
                    next = autoNext;
                    if (!autoNext) { playingSong = -1; songRunning = 0; draw_songs_top(); draw_songs_bottom(); }
                } else if (autoNext && !player.fading &&
                           (player.loops >= 2 || playFrames > 60 * 60 * 5)) {
                    mp2k_fadeout(&player, 60 * 4);
                }
                if (next && nVisible) {
                    int i = 0;
                    while (i < nVisible && visible[i] != playingSong) i++;
                    i = (i + 1) % nVisible;
                    cursor = i;
                    wait_frames(30);
                    play_song(visible[i]);
                }
                u32 sec = playFrames / 30;
                if (sec != lastSec) { lastSec = sec; draw_songs_status(); }
            }
        }
    }
    audio_close();
    return 0;
}
