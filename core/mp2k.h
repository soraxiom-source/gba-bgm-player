/*
 * mp2k.h - GBA "MusicPlayer2000" (Sappy / m4a) song player, written from scratch.
 *
 * Platform independent: the same code runs on the host (WAV render for tests),
 * on Nintendo DS (Slot-2 cart or .gba file on microSD) and later on GBA.
 *
 * The platform supplies ROM access through the functions declared in
 * "ROM access hooks" below.  Addresses are always GBA addresses (0x08000000-).
 */
#ifndef MP2K_H
#define MP2K_H

#include <stdint.h>

typedef uint8_t  u8;
typedef int8_t   s8;
typedef uint16_t u16;
typedef int16_t  s16;
typedef uint32_t u32;
typedef int32_t  s32;

#define ROM_BASE 0x08000000u

/* ------------------------------------------------------------------ */
/* ROM access hooks (implemented by the platform)                      */
/* ------------------------------------------------------------------ */
u32  rom_size(void);                          /* bytes */
void rom_read(u32 addr, void *dst, u32 len);  /* copy bytes from ROM */
u8   rom_u8(u32 addr);
u32  rom_u32(u32 addr);                        /* little endian, any alignment */

static inline int rom_ok(u32 addr, u32 len)
{
    u32 sz = rom_size();
    if (addr < ROM_BASE) return 0;
    addr -= ROM_BASE;
    return addr < sz && len <= sz - addr;
}

/* ------------------------------------------------------------------ */
/* Sample cache (mp2k_cache.c): decoded 8-bit PCM in RAM                */
/* ------------------------------------------------------------------ */
typedef struct {
    u32 addr;        /* WaveData address in ROM (key) */
    const s8 *data;  /* decoded samples (size + 1, last sample repeated) */
    u32 size;
    u32 loopStart;
    u32 freq;        /* Hz * 1024 at MIDI key 60 */
    u8  loop;
    u8  ok;
} mp2k_sample;

void cache_init(void *arena, u32 bytes);
void cache_clear(void);
const mp2k_sample *cache_get(u32 wavaddr);   /* loads on demand; NULL if impossible */
u32  cache_used(void);
u32  cache_total(void);

/* ------------------------------------------------------------------ */
/* Scanner (mp2k_scan.c)                                               */
/* ------------------------------------------------------------------ */
typedef struct {
    char title[13];
    char code[5];
    u32  selectSong;   /* address of m4aSongNumStart (0 if not found) */
    u32  songTable;    /* address of the song table */
    u32  mplayTable;
    u32  numSongs;
    u32  mode;         /* m4aSoundMode value (0 = not found) */
    u32  modeAddr;
} mp2k_info;

/* Incremental search of the m4aSongNumStart pattern.  Feed the ROM in
 * chunks (any size, in order); chunks must overlap by at least 32 bytes is
 * NOT required - the scanner keeps its own carry-over.
 * Returns the function address once found (also stored in info), else 0. */
void mp2k_scan_begin(void);
u32  mp2k_scan_feed(const u8 *chunk, u32 len, u32 addr);

/* After selectSong is known: read the tables and count songs. 1 = ok */
int  mp2k_scan_finish(mp2k_info *info, u32 selectSong);
/* Helper that does everything using rom_read() (fine for in-memory ROMs) */
/* fallback helpers (song table found without m4aSongNumStart) */
u32  mp2k_literal_feed(const u8 *chunk, u32 len, u32 addr, u32 value);
void mp2k_find_mode_near(mp2k_info *info, u32 literalAddr);
int  mp2k_scan_finish_table(mp2k_info *info, u32 table);
int  mp2k_scan_all(mp2k_info *info, void (*progress)(u32 done, u32 total));
void mp2k_read_header(mp2k_info *info);

/* song table entry */
u32  mp2k_song_header(const mp2k_info *info, u32 n);
u16  mp2k_song_player(const mp2k_info *info, u32 n);
int  mp2k_song_tracks(const mp2k_info *info, u32 n);

/* sample rates of the m4a modes 1..12 */
extern const u16 mp2k_rate_table[13];
extern const u16 mp2k_spf_table[13];   /* samples per vblank */

/* ------------------------------------------------------------------ */
/* Player (mp2k_player.c)                                              */
/* ------------------------------------------------------------------ */
#define MP2K_MAX_TRACKS 16
#define MP2K_MAX_DS     16

typedef struct {
    u8  type, key, length, pan_sweep;
    u32 wav;
    u8  attack, decay, sustain, release;
} mp2k_tone;

typedef struct {
    u8  flags;
    u8  wait;
    u8  patternLevel;
    u8  repN;
    u8  gateTime, key, velocity, runningStatus;
    s8  keyM;
    u8  pitM;
    s8  keyShift, keyShiftX, tune;
    u8  pitX;
    s8  bend;
    u8  bendRange;
    u8  volMR, volML, vol, volX;
    s8  pan, panX;
    s8  modM;
    u8  mod, modT, lfoSpeed, lfoSpeedC, lfoDelay, lfoDelayC;
    u8  priority, echoVol, echoLen;
    u16 timer;
    u32 count0;     /* xcmd 0x0D: sample start offset */
    mp2k_tone tone;
    u32 cmdPtr;
    u32 patternStack[3];
    u32 gotoCount;  /* loop detection */
} mp2k_track;

typedef struct {
    u8  status;     /* SF_* */
    u8  type;
    u8  rightVolume, leftVolume;
    u8  attack, decay, sustain, release;
    u8  key, envVol, envR, envL;
    u8  echoVol, echoLen;
    u8  gateTime, midiKey, velocity, priority;
    s8  rhythmPan;
    s8  track;       /* owning track index, -1 none */
    u8  reverse;
    const mp2k_sample *smp;
    u32 pos;         /* integer sample position */
    u32 frac;        /* 16-bit fraction */
    u32 step;        /* 16.16 */
    u32 freq;        /* m4a "frequency" (Hz) as computed, kept for pitch changes */
    u32 count0;
    u32 order;       /* allocation order, for stealing */
} mp2k_dschan;

typedef struct {
    u8  status, type, rightVolume, leftVolume;
    u8  attack, decay, sustain, release;
    u8  key, envVol, envGoal, envCounter;
    u8  echoVol, echoLen;
    u8  gateTime, midiKey, velocity, priority;
    s8  rhythmPan;
    s8  track;
    u8  sustainGoal, n4, pan, panMask, modify, length, sweep;
    u16 frequency;   /* 11-bit register value (noise: NR43 value) */
    u32 wave;        /* duty / wave address / noise width */
    u32 curWave;
    /* soft PSG oscillator state */
    u8  on;          /* hardware channel running */
    u8  hwVol;       /* 0..15 */
    u8  hwPan;       /* bit0 right, bit1 left */
    u8  duty;
    u16 regFreq;
    u8  noiseReg;
    u32 phase;       /* 16.16 in units of steps */
    u16 lfsr;
    s32 lenCounter;  /* in 1/256 s units * rate, -1 = infinite */
    u8  waveRam[32];
    u8  wavVolShift; /* 0=mute,1=100%,2=50%,3=25%; 4 = 75% */
} mp2k_cgbchan;

typedef struct {
    /* configuration */
    u32 rate;          /* output sample rate (Hz) */
    u32 spf;           /* samples per frame */
    u8  maxChans;
    u8  masterVolume;  /* 0..15 */
    u8  reverb;        /* 0..127 (current, from mode or song) */
    u8  modeReverb;
    u32 fixStep;       /* 16.16 step for FIX samples */
    u32 invRate;       /* 2^32 / rate */

    /* music player */
    u32 songHeader;
    u32 tone;          /* voice group */
    u8  trackCount;
    u8  priority;
    u8  playing;
    u8  fading;
    u16 tempoD, tempoU, tempoI, tempoC;
    u32 clock;
    u16 fadeOV;        /* volume * 256, fade out */
    u16 fadeStep;
    u8  memacc[16];
    mp2k_track tracks[MP2K_MAX_TRACKS];

    mp2k_dschan ds[MP2K_MAX_DS];
    mp2k_cgbchan cgb[4];
    u8  c15;
    u32 order;

    /* reverb ring (s8 L/R) */
    s8  ringL[2048], ringR[2048];
    u32 ringFrames, ringPos;

    s32 mixL[1024], mixR[1024];
    u32 loops;         /* how many times the song looped */
    u32 frames;
} mp2k_player;

/* Initialise for the given m4a mode word (0 = default 13379 Hz). */
void mp2k_init(mp2k_player *p, u32 mode);
/* Start / stop a song (header address). */
void mp2k_start(mp2k_player *p, u32 songHeader);
void mp2k_stop(mp2k_player *p);
void mp2k_fadeout(mp2k_player *p, u16 frames);
/* Render one frame (p->spf stereo samples, interleaved L,R) */
void mp2k_frame(mp2k_player *p, s16 *out);
/* Load every sample a song may use into the cache. returns count */
int  mp2k_preload(mp2k_player *p, u32 songHeader);
/* active voices (for a level meter) */
int  mp2k_active_voices(const mp2k_player *p);

#endif
