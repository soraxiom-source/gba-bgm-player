/* host test: render songs of a .gba to WAV */
#include "../core/mp2k.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static u8 *rom; static u32 romsz;
u32 rom_size(void) { return romsz; }
void rom_read(u32 a, void *d, u32 n) { memcpy(d, rom + (a - ROM_BASE), n); }
u8 rom_u8(u32 a) { return rom_ok(a, 1) ? rom[a - ROM_BASE] : 0; }
u32 rom_u32(u32 a) { if (!rom_ok(a, 4)) return 0; u8 *p = rom + (a - ROM_BASE); return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }

static void wr32(FILE *f, u32 v) { fwrite(&v, 4, 1, f); }
static void wr16(FILE *f, u16 v) { fwrite(&v, 2, 1, f); }

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "render rom.gba [song] [seconds] [out.wav]\n"); return 1; }
    FILE *f = fopen(argv[1], "rb");
    fseek(f, 0, SEEK_END); romsz = ftell(f); fseek(f, 0, SEEK_SET);
    rom = malloc(romsz); fread(rom, 1, romsz, f); fclose(f);
    static u8 arena[8 << 20];
    cache_init(arena, sizeof(arena));
    mp2k_info info;
    if (!mp2k_scan_all(&info, 0)) { printf("no song table (selectSong=%08x)\n", info.selectSong); return 2; }
    printf("title=%s code=%s selectSong=%08x songTable=%08x songs=%u mode=%08x@%08x\n",
           info.title, info.code, info.selectSong, info.songTable, info.numSongs, info.mode, info.modeAddr);
    if (argc < 3) {
        for (u32 i = 0; i < info.numSongs; i++)
            printf("%3u: hdr=%08x player=%u tracks=%d\n", i, mp2k_song_header(&info, i), mp2k_song_player(&info, i), mp2k_song_tracks(&info, i));
        return 0;
    }
    int song = atoi(argv[2]);
    double secs = argc > 3 ? atof(argv[3]) : 30;
    const char *out = argc > 4 ? argv[4] : "out.wav";
    static mp2k_player pl;
    mp2k_init(&pl, info.mode);
    int pre = mp2k_preload(&pl, mp2k_song_header(&info, song));
    printf("rate=%u spf=%u maxch=%u vol=%u preload=%d cache=%u\n", pl.rate, pl.spf, pl.maxChans, pl.masterVolume, pre, cache_used());
    mp2k_start(&pl, mp2k_song_header(&info, song));
    FILE *o = fopen(out, "wb");
    u32 frames = (u32)(secs * 59.7275), ns = frames * pl.spf;
    fwrite("RIFF", 1, 4, o); wr32(o, 36 + ns * 4); fwrite("WAVEfmt ", 1, 8, o);
    wr32(o, 16); wr16(o, 1); wr16(o, 2); wr32(o, pl.rate); wr32(o, pl.rate * 4); wr16(o, 4); wr16(o, 16);
    fwrite("data", 1, 4, o); wr32(o, ns * 4);
    static s16 buf[2048];
    int maxv = 0; double sum = 0; u32 cnt = 0;
    for (u32 fr = 0; fr < frames; fr++) {
        mp2k_frame(&pl, buf);
        for (u32 i = 0; i < pl.spf * 2; i++) { int v = abs(buf[i]); if (v > maxv) maxv = v; sum += (double)buf[i] * buf[i]; cnt++; }
        fwrite(buf, 4, pl.spf, o);
        if (pl.loops >= 2 && !pl.fading) mp2k_fadeout(&pl, 300);
    }
    fclose(o);
    printf("wrote %s: peak=%d rms=%.1f loops=%u playing=%d clock=%u\n", out, maxv, cnt ? __builtin_sqrt(sum / cnt) : 0, pl.loops, pl.playing, pl.clock);
    return 0;
}
