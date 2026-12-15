/* mp2k_player.c - MP2K sequence player + software mixer + software PSG.
 * Behaviour follows the GBA m4a sound driver as documented by the
 * community (sequence commands, envelopes, volume/pan math). */
#include "mp2k.h"
#include <string.h>

/* track flags */
#define F_VOLSET 0x01
#define F_VOLCHG 0x03
#define F_PITSET 0x04
#define F_PITCHG 0x0C
#define F_START  0x40
#define F_EXIST  0x80
/* channel status */
#define SF_START 0x80
#define SF_STOP  0x40
#define SF_LOOP  0x10
#define SF_IEC   0x04
#define SF_ENV   0x03
#define SF_ON    (SF_START | SF_STOP | SF_IEC | SF_ENV)
#define ENV_ATTACK  3
#define ENV_DECAY   2
#define ENV_SUSTAIN 1
#define ENV_RELEASE 0
/* tone types */
#define T_CGB 0x07
#define T_FIX 0x08
#define T_REV 0x10
#define T_SPL 0x40
#define T_RHY 0x80
#define MO_PIT 2
#define MO_VOL 1

static const u8 clockTable[49] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24,
    28, 30, 32, 36, 40, 42, 44, 48, 52, 54, 56, 60, 64, 66, 68, 72, 76, 78, 80, 84, 88, 90, 92, 96};

/* 2^(n/12) * 2^31, n = 0..11 */
static const u32 freqTable[12] = {
    2147483648u, 2275179671u, 2410468894u, 2553802834u, 2705659852u, 2866546760u,
    3037000500u, 3217589947u, 3408917802u, 3611622603u, 3826380858u, 4053909305u};

/* GB register value offsets for C..B of the lowest octave (2048 - 131072/f) */
static const s16 cgbFreqTable[12] = {-2004, -1891, -1785, -1685, -1591, -1501, -1417, -1337, -1262, -1192, -1125, -1062};

static const u8 noiseTable[60] = {
    0xD7, 0xD6, 0xD5, 0xD4, 0xC7, 0xC6, 0xC5, 0xC4, 0xB7, 0xB6, 0xB5, 0xB4, 0xA7, 0xA6, 0xA5,
    0xA4, 0x97, 0x96, 0x95, 0x94, 0x87, 0x86, 0x85, 0x84, 0x77, 0x76, 0x75, 0x74, 0x67, 0x66,
    0x65, 0x64, 0x57, 0x56, 0x55, 0x54, 0x47, 0x46, 0x45, 0x44, 0x37, 0x36, 0x35, 0x34, 0x27,
    0x26, 0x25, 0x24, 0x17, 0x16, 0x15, 0x14, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01, 0x00};

/* ------------------------------------------------------------------ */
static u32 umulhi(u32 a, u32 b) { return (u32)(((uint64_t)a * b) >> 32); }

static u32 key_val(u32 key)
{
    u32 oct = key / 12, n = key % 12;
    if (oct > 14) oct = 14;
    return freqTable[n] >> (14 - oct);
}

/* m4a MidiKeyToFreq(): returns "Hz * 2^16" as 64-bit-safe value */
static uint64_t key_to_hz16(u32 wavfreq, u32 key, u32 fine)
{
    u32 f = fine << 24;
    if (key > 178) { key = 178; f = 255u << 24; }
    u32 v1 = key_val(key), v2 = key_val(key + 1);
    u32 v = v1 + umulhi(v2 - v1, f);
    return ((uint64_t)wavfreq * v) >> 16;
}

static u16 cgb_freq(int ch, u32 key, u32 fine)
{
    if (ch == 4) {
        if (key <= 20) key = 0;
        else { key -= 21; if (key > 59) key = 59; }
        return noiseTable[key];
    }
    if (key <= 35) { fine = 0; key = 0; }
    else { key -= 36; if (key > 130) { key = 130; fine = 255; } }
    s32 v1 = cgbFreqTable[key % 12] >> (key / 12);
    s32 v2 = cgbFreqTable[(key + 1) % 12] >> ((key + 1) / 12);
    return (u16)(v1 + ((s32)(fine * (v2 - v1)) >> 8) + 2048);
}

static void ds_set_freq(mp2k_player *p, mp2k_dschan *c, u32 key, u32 fine)
{
    if (!c->smp) return;
    if (c->type & T_FIX) { c->step = p->fixStep; return; }
    uint64_t hz16 = key_to_hz16(c->smp->freq, key, fine);
    c->step = (u32)((hz16 * p->invRate) >> 32);
}

/* ------------------------------------------------------------------ */
static void trk_volpit(mp2k_player *p, mp2k_track *t)
{
    (void)p;
    if (t->flags & F_VOLSET) {
        s32 x = (u32)(t->vol * t->volX) >> 5;
        if (t->modT == 1) x = (u32)(x * (t->modM + 128)) >> 7;
        s32 y = 2 * t->pan + t->panX;
        if (t->modT == 2) y += t->modM;
        if (y < -128) y = -128;
        else if (y > 127) y = 127;
        t->volMR = (u32)((y + 128) * x) >> 8;
        t->volML = (u32)((127 - y) * x) >> 8;
    }
    if (t->flags & F_PITSET) {
        s32 bend = t->bend * t->bendRange;
        s32 x = (t->tune + bend) * 4 + (t->keyShift << 8) + (t->keyShiftX << 8) + t->pitX;
        if (t->modT == 0) x += 16 * t->modM;
        t->keyM = (s8)(x >> 8);
        t->pitM = (u8)x;
    }
    t->flags &= ~(F_PITSET | F_VOLSET);
}

static void chn_vol(u8 *rv, u8 *lv, u8 velocity, s8 rhythmPan, const mp2k_track *t)
{
    s32 r = ((0x80 + rhythmPan) * velocity * t->volMR) >> 14;
    s32 l = ((0x7F - rhythmPan) * velocity * t->volML) >> 14;
    *rv = r > 255 ? 255 : r;
    *lv = l > 255 ? 255 : l;
}

static void cgb_off(mp2k_cgbchan *c) { c->on = 0; }

static void track_stop(mp2k_player *p, int ti)
{
    if (!(p->tracks[ti].flags & F_EXIST)) return;
    for (int i = 0; i < p->maxChans; i++) {
        mp2k_dschan *c = &p->ds[i];
        if (c->track != ti) continue;
        c->status = 0;
        c->track = -1;
    }
    for (int i = 0; i < 4; i++) {
        mp2k_cgbchan *c = &p->cgb[i];
        if (c->track != ti) continue;
        if (c->status) cgb_off(c);
        c->status = 0;
        c->track = -1;
    }
}

static void clear_modM(mp2k_track *t)
{
    t->modM = 0;
    t->lfoSpeedC = 0;
    t->flags |= t->modT == 0 ? F_PITCHG : F_VOLCHG;
}

static u8 rd(mp2k_track *t) { return rom_u8(t->cmdPtr++); }

static void do_goto(mp2k_track *t)
{
    t->cmdPtr = rom_u32(t->cmdPtr);
}

static void ply_fine(mp2k_player *p, int ti)
{
    for (int i = 0; i < p->maxChans; i++) {
        mp2k_dschan *c = &p->ds[i];
        if (c->track != ti) continue;
        if (c->status & SF_ON) c->status |= SF_STOP;
        c->track = -1;
    }
    for (int i = 0; i < 4; i++) {
        mp2k_cgbchan *c = &p->cgb[i];
        if (c->track != ti) continue;
        if (c->status & SF_ON) c->status |= SF_STOP;
        c->track = -1;
    }
    p->tracks[ti].flags = 0;
}

static void ply_note(mp2k_player *p, int ti, u32 idx)
{
    mp2k_track *t = &p->tracks[ti];
    t->gateTime = clockTable[idx];
    u8 b = rom_u8(t->cmdPtr);
    if (b < 0x80) {
        t->key = b; t->cmdPtr++;
        b = rom_u8(t->cmdPtr);
        if (b < 0x80) {
            t->velocity = b; t->cmdPtr++;
            b = rom_u8(t->cmdPtr);
            if (b < 0x80) { t->gateTime += b; t->cmdPtr++; }
        }
    }

    mp2k_tone tn = t->tone;
    u8 key = t->key;
    s8 rpan = 0;
    if (tn.type & (T_RHY | T_SPL)) {
        u32 k2 = t->key;
        if (tn.type & T_SPL) {
            u32 tbl = tn.attack | (tn.decay << 8) | (tn.sustain << 16) | ((u32)tn.release << 24);
            if (!rom_ok(tbl + k2, 1)) return;
            k2 = rom_u8(tbl + k2);
        }
        u32 a = tn.wav + k2 * 12;
        if (!rom_ok(a, 12)) return;
        u8 sub[12];
        rom_read(a, sub, 12);
        if (sub[0] & (T_SPL | T_RHY)) return;
        if (tn.type & T_RHY) {
            if (sub[3] & 0x80) rpan = (s8)((sub[3] - 0xC0) * 2);
            key = sub[1];
        }
        tn.type = sub[0]; tn.key = sub[1]; tn.length = sub[2]; tn.pan_sweep = sub[3];
        tn.wav = sub[4] | (sub[5] << 8) | (sub[6] << 16) | ((u32)sub[7] << 24);
        tn.attack = sub[8]; tn.decay = sub[9]; tn.sustain = sub[10]; tn.release = sub[11];
    }
    u32 prio = p->priority + t->priority;
    if (prio > 255) prio = 255;
    int cgbType = tn.type & T_CGB;

    if (cgbType) {
        if (cgbType > 4) return;
        mp2k_cgbchan *c = &p->cgb[cgbType - 1];
        if ((c->status & SF_ON) && !(c->status & SF_STOP)) {
            if (c->priority > prio) return;
            if (c->priority == prio && c->track < ti) return;
        }
        c->track = ti;
        t->lfoDelayC = t->lfoDelay;
        if (t->lfoDelay) clear_modM(t);
        trk_volpit(p, t);
        c->gateTime = t->gateTime;
        c->midiKey = t->key;
        c->velocity = t->velocity;
        c->priority = prio;
        c->key = key;
        c->rhythmPan = rpan;
        c->type = tn.type;
        c->wave = tn.wav;
        c->attack = tn.attack; c->decay = tn.decay; c->sustain = tn.sustain; c->release = tn.release;
        c->echoVol = t->echoVol; c->echoLen = t->echoLen;
        chn_vol(&c->rightVolume, &c->leftVolume, c->velocity, c->rhythmPan, t);
        s32 k = key + t->keyM;
        if (k < 0) k = 0;
        c->length = tn.length;
        c->sweep = ((tn.pan_sweep & 0x80) || !(tn.pan_sweep & 0x70)) ? 8 : tn.pan_sweep;
        c->frequency = cgb_freq(cgbType, k, t->pitM);
        c->status = SF_START;
        t->flags &= 0xF0;
        return;
    }

    /* Direct Sound: pick a channel */
    mp2k_dschan *best = 0;
    {
        u32 bp = prio;
        s32 bt = ti;
        int haveStopped = 0;
        for (int i = 0; i < p->maxChans; i++) {
            mp2k_dschan *c = &p->ds[i];
            if (!(c->status & SF_ON)) { best = c; break; }
            if (c->status & SF_STOP) {
                if (!haveStopped) {
                    haveStopped = 1;
                    bp = c->priority; bt = c->track; best = c;
                    continue;
                }
            } else if (haveStopped) {
                continue;
            }
            if (c->priority < bp) { bp = c->priority; bt = c->track; best = c; }
            else if (c->priority == bp) {
                if (c->track > bt) { bt = c->track; best = c; }
                else if (c->track == bt) best = c;
            }
        }
        if (!best) return;
    }
    mp2k_dschan *c = best;
    const mp2k_sample *smp = cache_get(tn.wav);
    c->track = ti;
    t->lfoDelayC = t->lfoDelay;
    if (t->lfoDelay) clear_modM(t);
    trk_volpit(p, t);
    c->gateTime = t->gateTime;
    c->midiKey = t->key;
    c->velocity = t->velocity;
    c->priority = prio;
    c->key = key;
    c->rhythmPan = rpan;
    c->type = tn.type;
    c->smp = smp;
    c->attack = tn.attack; c->decay = tn.decay; c->sustain = tn.sustain; c->release = tn.release;
    c->echoVol = t->echoVol; c->echoLen = t->echoLen;
    chn_vol(&c->rightVolume, &c->leftVolume, c->velocity, c->rhythmPan, t);
    s32 k = key + t->keyM;
    if (k < 0) k = 0;
    c->count0 = t->count0;
    ds_set_freq(p, c, k, t->pitM);
    c->order = ++p->order;
    c->status = smp ? SF_START : 0;
    t->flags &= 0xF0;
}

static void ply_endtie(mp2k_player *p, int ti)
{
    mp2k_track *t = &p->tracks[ti];
    u8 b = rom_u8(t->cmdPtr);
    u8 key;
    if (b < 0x80) { t->key = b; t->cmdPtr++; key = b; }
    else key = t->key;
    for (int i = 0; i < p->maxChans; i++) {
        mp2k_dschan *c = &p->ds[i];
        if (c->track != ti) continue;
        if ((c->status & (SF_START | SF_ENV)) && !(c->status & SF_STOP) && c->midiKey == key) {
            c->status |= SF_STOP;
            return;
        }
    }
    for (int i = 0; i < 4; i++) {
        mp2k_cgbchan *c = &p->cgb[i];
        if (c->track != ti) continue;
        if ((c->status & (SF_START | SF_ENV)) && !(c->status & SF_STOP) && c->midiKey == key) {
            c->status |= SF_STOP;
            return;
        }
    }
}

static void ply_memacc(mp2k_player *p, mp2k_track *t)
{
    u8 op = rd(t);
    u8 *addr = &p->memacc[rd(t) & 15];
    u8 data = rd(t);
    int cond;
    switch (op) {
    case 0: *addr = data; return;
    case 1: *addr += data; return;
    case 2: *addr -= data; return;
    case 3: *addr = p->memacc[data & 15]; return;
    case 4: *addr += p->memacc[data & 15]; return;
    case 5: *addr -= p->memacc[data & 15]; return;
    case 6: cond = *addr == data; break;
    case 7: cond = *addr != data; break;
    case 8: cond = *addr > data; break;
    case 9: cond = *addr >= data; break;
    case 10: cond = *addr <= data; break;
    case 11: cond = *addr < data; break;
    case 12: cond = *addr == p->memacc[data & 15]; break;
    case 13: cond = *addr != p->memacc[data & 15]; break;
    case 14: cond = *addr > p->memacc[data & 15]; break;
    case 15: cond = *addr >= p->memacc[data & 15]; break;
    case 16: cond = *addr <= p->memacc[data & 15]; break;
    case 17: cond = *addr < p->memacc[data & 15]; break;
    default: return;
    }
    if (cond) do_goto(t);
    else t->cmdPtr += 4;
}

static void ply_xcmd(mp2k_player *p, int ti)
{
    mp2k_track *t = &p->tracks[ti];
    u8 n = rd(t);
    switch (n) {
    case 0x01: t->tone.wav = rom_u32(t->cmdPtr); t->cmdPtr += 4; break;
    case 0x02: t->tone.type = rd(t); break;
    case 0x04: t->tone.attack = rd(t); break;
    case 0x05: t->tone.decay = rd(t); break;
    case 0x06: t->tone.sustain = rd(t); break;
    case 0x07: t->tone.release = rd(t); break;
    case 0x08: t->echoVol = rd(t); break;
    case 0x09: t->echoLen = rd(t); break;
    case 0x0A: t->tone.length = rd(t); break;
    case 0x0B: t->tone.pan_sweep = rd(t); break;
    case 0x0C: {
        u16 len = rom_u8(t->cmdPtr) | (rom_u8(t->cmdPtr + 1) << 8);
        if (t->timer < len) { t->timer++; t->cmdPtr -= 2; t->wait = 1; }
        else { t->timer = 0; t->cmdPtr += 2; }
        break;
    }
    case 0x0D: t->count0 = rom_u32(t->cmdPtr); t->cmdPtr += 4; break;
    default: ply_fine(p, ti); break; /* unknown: m4a calls ply_fine */
    }
}

static void run_cmd(mp2k_player *p, int ti, u8 cmd)
{
    mp2k_track *t = &p->tracks[ti];
    switch (cmd) {
    case 0xB1: ply_fine(p, ti); break;
    case 0xB2: /* GOTO */
        if (ti == 0 || !(p->tracks[0].flags & F_EXIST)) p->loops++;
        t->gotoCount++;
        do_goto(t);
        break;
    case 0xB3: /* PATT */
        if (t->patternLevel < 3) {
            t->patternStack[t->patternLevel++] = t->cmdPtr + 4;
            do_goto(t);
        } else ply_fine(p, ti);
        break;
    case 0xB4: /* PEND */
        if (t->patternLevel) t->cmdPtr = t->patternStack[--t->patternLevel];
        break;
    case 0xB5: { /* REPT */
        u8 n = rom_u8(t->cmdPtr);
        if (n == 0) { t->cmdPtr++; do_goto(t); break; }
        t->repN++;
        t->cmdPtr++;
        if (t->repN < n) { do_goto(t); }
        else { t->repN = 0; t->cmdPtr += 4; }
        break;
    }
    case 0xB9: ply_memacc(p, t); break;
    case 0xBA: t->priority = rd(t); break;
    case 0xBB: p->tempoD = rd(t) * 2; p->tempoI = (p->tempoD * p->tempoU) >> 8; break;
    case 0xBC: t->keyShift = (s8)rd(t); t->flags |= F_PITCHG; break;
    case 0xBD: {
        u8 v = rd(t);
        u32 a = p->tone + v * 12;
        if (rom_ok(a, 12)) {
            u8 b[12];
            rom_read(a, b, 12);
            t->tone.type = b[0]; t->tone.key = b[1]; t->tone.length = b[2]; t->tone.pan_sweep = b[3];
            t->tone.wav = b[4] | (b[5] << 8) | (b[6] << 16) | ((u32)b[7] << 24);
            t->tone.attack = b[8]; t->tone.decay = b[9]; t->tone.sustain = b[10]; t->tone.release = b[11];
        }
        break;
    }
    case 0xBE: t->vol = rd(t); t->flags |= F_VOLCHG; break;
    case 0xBF: t->pan = (s8)(rd(t) - 0x40); t->flags |= F_VOLCHG; break;
    case 0xC0: t->bend = (s8)(rd(t) - 0x40); t->flags |= F_PITCHG; break;
    case 0xC1: t->bendRange = rd(t); t->flags |= F_PITCHG; break;
    case 0xC2: t->lfoSpeed = rd(t); if (!t->lfoSpeed) clear_modM(t); break;
    case 0xC3: t->lfoDelay = rd(t); break;
    case 0xC4: t->mod = rd(t); if (!t->mod) clear_modM(t); break;
    case 0xC5: { u8 v = rd(t); if (t->modT != v) { t->modT = v; t->flags |= F_VOLCHG | F_PITCHG; } break; }
    case 0xC8: t->tune = (s8)(rd(t) - 0x40); t->flags |= F_PITCHG; break;
    case 0xCC: t->cmdPtr += 2; break; /* PORT: writes a sound register; ignored */
    case 0xCD: ply_xcmd(p, ti); break;
    case 0xCE: ply_endtie(p, ti); break;
    default: ply_fine(p, ti); break;
    }
}

static void tick(mp2k_player *p)
{
    u32 active = 0;
    for (int ti = 0; ti < p->trackCount; ti++) {
        mp2k_track *t = &p->tracks[ti];
        if (!(t->flags & F_EXIST)) continue;
        active |= 1u << ti;
        /* gate time */
        for (int i = 0; i < p->maxChans; i++) {
            mp2k_dschan *c = &p->ds[i];
            if (c->track != ti) continue;
            if (c->status & SF_ON) {
                if (c->gateTime && --c->gateTime == 0) c->status |= SF_STOP;
            } else c->track = -1;
        }
        for (int i = 0; i < 4; i++) {
            mp2k_cgbchan *c = &p->cgb[i];
            if (c->track != ti) continue;
            if (c->status & SF_ON) {
                if (c->gateTime && --c->gateTime == 0) c->status |= SF_STOP;
            } else c->track = -1;
        }
        if (t->flags & F_START) {
            u32 cmd = t->cmdPtr;
            u32 st0 = t->patternStack[0], st1 = t->patternStack[1], st2 = t->patternStack[2];
            memset(t, 0, sizeof(*t));
            t->cmdPtr = cmd;
            t->patternStack[0] = st0; t->patternStack[1] = st1; t->patternStack[2] = st2;
            t->flags = F_EXIST;
            t->bendRange = 2;
            t->volX = 64;
            t->lfoSpeed = 22;
            t->tone.type = 1;
        }
        int guard = 0;
        while (t->wait == 0) {
            if (++guard > 4096) { ply_fine(p, ti); break; }
            u8 cmd = rom_u8(t->cmdPtr);
            if (cmd < 0x80) {
                cmd = t->runningStatus;
            } else {
                t->cmdPtr++;
                if (cmd >= 0xBD) t->runningStatus = cmd;
            }
            if (cmd >= 0xCF) {
                ply_note(p, ti, cmd - 0xCF);
            } else if (cmd > 0xB0) {
                run_cmd(p, ti, cmd);
                if (t->flags == 0) break;
            } else if (cmd >= 0x80) {
                t->wait = clockTable[cmd - 0x80];
            } else {
                /* running status not set: bad data */
                ply_fine(p, ti);
                break;
            }
        }
        if (!(t->flags & F_EXIST)) continue;
        t->wait--;
        if (t->lfoSpeed && t->mod) {
            if (t->lfoDelayC) t->lfoDelayC--;
            else {
                t->lfoSpeedC += t->lfoSpeed;
                u8 c = t->lfoSpeedC;
                s32 r2;
                if ((s8)(u8)(c - 0x40) < 0) r2 = (s8)c;
                else r2 = 0x80 - c;
                r2 = (t->mod * r2) >> 6;
                if ((u8)(t->modM ^ r2)) {
                    t->modM = (s8)r2;
                    t->flags |= t->modT == 0 ? F_PITCHG : F_VOLCHG;
                }
            }
        }
    }
    p->clock++;
    if (!active) p->playing = 0;
}

static void update_volpit(mp2k_player *p)
{
    for (int ti = 0; ti < p->trackCount; ti++) {
        mp2k_track *t = &p->tracks[ti];
        if (!(t->flags & F_EXIST) || !(t->flags & (F_VOLCHG | F_PITCHG))) continue;
        trk_volpit(p, t);
        for (int i = 0; i < p->maxChans; i++) {
            mp2k_dschan *c = &p->ds[i];
            if (c->track != ti) continue;
            if (!(c->status & SF_ON)) { c->track = -1; continue; }
            if (t->flags & F_VOLCHG) chn_vol(&c->rightVolume, &c->leftVolume, c->velocity, c->rhythmPan, t);
            if (t->flags & F_PITCHG) {
                s32 k = c->key + t->keyM;
                if (k < 0) k = 0;
                ds_set_freq(p, c, k, t->pitM);
            }
        }
        for (int i = 0; i < 4; i++) {
            mp2k_cgbchan *c = &p->cgb[i];
            if (c->track != ti) continue;
            if (!(c->status & SF_ON)) { c->track = -1; continue; }
            if (t->flags & F_VOLCHG) {
                chn_vol(&c->rightVolume, &c->leftVolume, c->velocity, c->rhythmPan, t);
                c->modify |= MO_VOL;
            }
            if (t->flags & F_PITCHG) {
                s32 k = c->key + t->keyM;
                if (k < 0) k = 0;
                c->frequency = cgb_freq(i + 1, k, t->pitM);
                c->modify |= MO_PIT;
            }
        }
        t->flags &= 0xF0;
    }
}

/* ------------------------------------------------------------------ */
/* CGB (PSG) channels: envelope logic per frame, then a software PSG    */
/* ------------------------------------------------------------------ */
static void cgb_modvol(mp2k_cgbchan *c)
{
    u32 r = c->rightVolume, l = c->leftVolume;
    int panned = 0;
    if (r >= l) { if (r / 2 >= l) { c->pan = 0x0F; panned = 1; } }
    else { if (l / 2 >= r) { c->pan = 0xF0; panned = 1; } }
    if (!panned) c->pan = 0xFF;
    u32 g = (l + r) / 16;
    if (g > 15) g = 15;
    c->envGoal = g;
    c->sustainGoal = (c->envGoal * c->sustain + 15) >> 4;
    c->pan &= c->panMask;
}

static void cgb_trigger(mp2k_player *p, mp2k_cgbchan *c, int ch)
{
    c->on = 1;
    if (c->n4 & 0x40) {
        if (c->lenCounter <= 0) {
            u32 units = ch == 3 ? 256 - c->length : 64 - (c->length & 63);
            c->lenCounter = (s32)(units * p->rate / 256);
            if (c->lenCounter <= 0) c->lenCounter = 1;
        }
    } else c->lenCounter = -1;
    if (ch == 4) c->lfsr = 0x7FFF;
}

static void cgb_frame(mp2k_player *p)
{
    if (p->c15) p->c15--;
    else p->c15 = 14;

    for (int ch = 1; ch <= 4; ch++) {
        mp2k_cgbchan *c = &p->cgb[ch - 1];
        if (!(c->status & SF_ON)) continue;
        int prevC15 = p->c15;

        if (c->status & SF_START) {
            if (c->status & SF_STOP) goto osc_off;
            c->status = ENV_ATTACK;
            c->modify = MO_PIT | MO_VOL;
            cgb_modvol(c);
            switch (ch) {
            case 1:
            case 2:
                c->duty = c->wave & 3;
                c->n4 = c->length ? 0x40 : 0x00;
                break;
            case 3:
                if (c->wave != c->curWave) {
                    for (int i = 0; i < 16; i++) {
                        u8 b = rom_ok(c->wave + i, 1) ? rom_u8(c->wave + i) : 0x88;
                        c->waveRam[i * 2] = b >> 4;
                        c->waveRam[i * 2 + 1] = b & 15;
                    }
                    c->curWave = c->wave;
                }
                c->n4 = c->length ? 0xC0 : 0x80;
                break;
            default:
                c->noiseReg = (u8)((c->wave & 1) << 3);
                c->n4 = c->length ? 0x40 : 0x00;
                break;
            }
            c->lenCounter = 0;
            c->envCounter = c->attack;
            if (c->attack) { c->envVol = 0; goto step_complete; }
            goto decay_start;
        } else if (c->status & SF_IEC) {
            c->echoLen--;
            if ((s8)c->echoLen <= 0) goto osc_off;
            goto env_complete;
        } else if ((c->status & SF_STOP) && (c->status & SF_ENV)) {
            c->status &= ~SF_ENV;
            c->envCounter = c->release;
            if (c->release) { c->modify |= MO_VOL; goto step_complete; }
            goto echo_start;
        }
    step_repeat:
        if (c->envCounter == 0) {
            if (ch == 3) c->modify |= MO_VOL;
            cgb_modvol(c);
            if ((c->status & SF_ENV) == ENV_RELEASE) {
                c->envVol--;
                if ((s8)c->envVol <= 0) {
                echo_start:
                    c->envVol = ((c->envGoal * c->echoVol) + 0xFF) >> 8;
                    if (c->envVol) {
                        c->status |= SF_IEC;
                        c->modify |= MO_VOL;
                        goto env_complete;
                    }
                    goto osc_off;
                }
                c->envCounter = c->release;
            } else if ((c->status & SF_ENV) == ENV_SUSTAIN) {
            sustain:
                c->envVol = c->sustainGoal;
                c->envCounter = 7;
            } else if ((c->status & SF_ENV) == ENV_DECAY) {
                c->envVol--;
                if ((s8)c->envVol <= (s8)c->sustainGoal) {
                sustain_start:
                    if (c->sustain == 0) {
                        c->status &= ~SF_ENV;
                        goto echo_start;
                    }
                    c->status--;
                    c->modify |= MO_VOL;
                    goto sustain;
                }
                c->envCounter = c->decay;
            } else {
                c->envVol++;
                if (c->envVol >= c->envGoal) {
                decay_start:
                    c->status--;
                    c->envCounter = c->decay;
                    if (c->envCounter) {
                        c->modify |= MO_VOL;
                        c->envVol = c->envGoal;
                    } else goto sustain_start;
                } else c->envCounter = c->attack;
            }
        }
    step_complete:
        c->envCounter--;
        if (prevC15 == 0) { prevC15--; goto step_repeat; }

    env_complete:
        if (c->modify & MO_PIT) {
            if (ch == 4) c->noiseReg = (c->noiseReg & 0x08) | (c->frequency & 0xF7);
            else c->regFreq = c->frequency & 0x7FF;
            c->n4 = (c->n4 & 0xC0) | ((c->frequency >> 8) & 7);
        }
        if (c->modify & MO_VOL) {
            c->hwPan = ((c->pan & (1 << (ch - 1))) ? 1 : 0) | ((c->pan & (0x10 << (ch - 1))) ? 2 : 0);
            if (ch == 3) {
                if (c->n4 & 0x80) { cgb_trigger(p, c, ch); c->n4 &= 0x7F; }
            } else {
                cgb_trigger(p, c, ch);
            }
        }
        c->hwVol = c->envVol > 15 ? 15 : c->envVol;
        c->modify = 0;
        continue;

    osc_off:
        cgb_off(c);
        c->status = 0;
        c->modify = 0;
    }
}

static void psg_render(mp2k_player *p, s32 *L, s32 *R, u32 n)
{
    static const u8 dutyHigh[4] = {1, 2, 4, 6}; /* eighths */
    for (int ch = 1; ch <= 4; ch++) {
        mp2k_cgbchan *c = &p->cgb[ch - 1];
        if (!c->on || !c->hwPan) continue;
        s32 amp;
        if (ch == 3) {
            /* m4a: 0,0,25%x4,50%x4,75%x4,100%x2 */
            static const u8 w3[16] = {0, 0, 4, 4, 4, 4, 8, 8, 8, 8, 12, 12, 12, 12, 16, 16};
            amp = w3[c->hwVol];
        } else amp = c->hwVol * 16 / 15;
        if (!amp) {
            if (c->lenCounter > 0) { c->lenCounter -= n; if (c->lenCounter <= 0) c->on = 0; }
            continue;
        }
        u32 inc;
        if (ch == 4) {
            u32 r = c->noiseReg & 7, s = c->noiseReg >> 4;
            u32 hz = r ? 524288 / r : 1048576;
            hz >>= (s + 1);
            inc = (u32)(((uint64_t)hz << 16) / p->rate);
        } else {
            u32 div = 2048 - (c->regFreq & 0x7FF);
            /* steps per second: square = 8 steps per cycle, wave = 32 */
            uint64_t sps = ch == 3 ? (uint64_t)2097152 / div : (uint64_t)1048576 / div;
            inc = (u32)((sps << 16) / p->rate);
        }
        for (u32 i = 0; i < n; i++) {
            s32 v;
            if (ch == 3) {
                u32 idx = (c->phase >> 16) & 31;
                v = ((s32)c->waveRam[idx] * 2 - 15) * amp / 2;
            } else if (ch == 4) {
                v = (c->lfsr & 1) ? -amp * 8 : amp * 8;
            } else {
                u32 idx = (c->phase >> 16) & 7;
                v = idx < dutyHigh[c->duty] ? amp * 8 : -amp * 8;
            }
            c->phase += inc;
            if (ch == 4) {
                while (c->phase >= 0x10000) {
                    c->phase -= 0x10000;
                    u16 bit = (c->lfsr ^ (c->lfsr >> 1)) & 1;
                    c->lfsr = (c->lfsr >> 1) | (bit << 14);
                    if (c->noiseReg & 8) c->lfsr = (c->lfsr & ~0x40) | (bit << 6);
                }
            }
            if (c->hwPan & 1) R[i] += v;
            if (c->hwPan & 2) L[i] += v;
            if (c->lenCounter > 0 && --c->lenCounter == 0) { c->on = 0; break; }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Direct Sound mixer                                                  */
/* ------------------------------------------------------------------ */
static void ds_mix(mp2k_player *p, s32 *L, s32 *R, u32 n)
{
    for (int ci = 0; ci < p->maxChans; ci++) {
        mp2k_dschan *c = &p->ds[ci];
        u8 st = c->status;
        if (!(st & SF_ON)) continue;
        const mp2k_sample *s = c->smp;
        if (!s) { c->status = 0; continue; }
        u32 env;
        if (st & SF_START) {
            if (st & SF_STOP) { c->status = 0; continue; }
            st = ENV_ATTACK;
            c->pos = c->count0 < s->size ? c->count0 : 0;
            c->frac = 0;
            c->envVol = 0;
            if (s->loop) st |= SF_LOOP;
            env = 0;
            goto attack;
        }
        env = c->envVol;
        if (st & SF_IEC) {
            if (c->echoLen <= 1) { c->status = 0; continue; }
            c->echoLen--;
        } else if (st & SF_STOP) {
            env = (env * c->release) >> 8;
            if (env <= c->echoVol) {
            echo:
                env = c->echoVol;
                if (!env) { c->status = 0; continue; }
                st |= SF_IEC;
            }
        } else if ((st & SF_ENV) == ENV_DECAY) {
            env = (env * c->decay) >> 8;
            if (env <= c->sustain) {
                env = c->sustain;
                if (!env) goto echo;
                st--;
            }
        } else if ((st & SF_ENV) == ENV_ATTACK) {
        attack:
            env += c->attack;
            if (env >= 0xFF) { env = 0xFF; st--; }
        }
        c->envVol = env;
        c->status = st;
        u32 v = ((p->masterVolume + 1) * env) >> 4;
        s32 vr = (c->rightVolume * v) >> 8;
        s32 vl = (c->leftVolume * v) >> 8;
        c->envR = vr; c->envL = vl;

        const s8 *d = s->data;
        u32 pos = c->pos, frac = c->frac, step = c->step;
        u32 size = s->size;
        int loop = (st & SF_LOOP) != 0;
        u32 lstart = s->loopStart;
        u32 llen = size - lstart;
        if (c->type & T_REV) {
            for (u32 i = 0; i < n; i++) {
                if (pos >= size) { c->status = 0; break; }
                s32 smp = d[size - 1 - pos];
                L[i] += smp * vl;
                R[i] += smp * vr;
                frac += step;
                pos += frac >> 16;
                frac &= 0xFFFF;
            }
        } else if (step == 0x10000 && !frac) {
            for (u32 i = 0; i < n; i++) {
                if (pos >= size) {
                    if (loop && llen) pos = lstart + (pos - size) % llen;
                    else { c->status = 0; break; }
                }
                s32 smp = d[pos++];
                L[i] += smp * vl;
                R[i] += smp * vr;
            }
        } else {
            for (u32 i = 0; i < n; i++) {
                if (pos >= size) {
                    if (loop && llen) pos = lstart + (pos - size) % llen;
                    else { c->status = 0; break; }
                }
                s32 a = d[pos], b = d[pos + 1];
                s32 smp = a + (((b - a) * (s32)frac) >> 16);
                L[i] += smp * vl;
                R[i] += smp * vr;
                frac += step;
                pos += frac >> 16;
                frac &= 0xFFFF;
            }
        }
        c->pos = pos;
        c->frac = frac;
    }
}

/* ------------------------------------------------------------------ */
void mp2k_init(mp2k_player *p, u32 mode)
{
    memset(p, 0, sizeof(*p));
    u32 fr = (mode >> 16) & 0xF;
    if (fr < 1 || fr > 12) fr = 4;
    p->rate = mp2k_rate_table[fr];
    p->spf = mp2k_spf_table[fr];
    p->maxChans = mode ? (mode >> 8) & 0xF : 8;
    if (p->maxChans < 1) p->maxChans = 8;
    if (p->maxChans > 12) p->maxChans = 12;
    p->masterVolume = mode ? (mode >> 12) & 0xF : 15;
    p->modeReverb = (mode & 0x80) ? (mode & 0x7F) : 0;
    p->reverb = p->modeReverb;
    p->fixStep = 0x10000;
    p->invRate = (u32)(((uint64_t)1 << 32) / p->rate);
    p->ringFrames = 1584 / p->spf;
    if (p->ringFrames < 2) p->ringFrames = 2;
    while (p->ringFrames * p->spf > 2048) p->ringFrames--;
    for (int i = 0; i < MP2K_MAX_DS; i++) p->ds[i].track = -1;
    for (int i = 0; i < 4; i++) {
        p->cgb[i].track = -1;
        p->cgb[i].panMask = 0x11 << i;
        p->cgb[i].lfsr = 0x7FFF;
    }
    p->tempoU = 0x100;
}

void mp2k_stop(mp2k_player *p)
{
    for (int i = 0; i < MP2K_MAX_TRACKS; i++) {
        track_stop(p, i);
        p->tracks[i].flags = 0;
    }
    for (int i = 0; i < MP2K_MAX_DS; i++) { p->ds[i].status = 0; p->ds[i].track = -1; }
    for (int i = 0; i < 4; i++) { p->cgb[i].status = 0; p->cgb[i].on = 0; p->cgb[i].track = -1; }
    p->playing = 0;
    p->fading = 0;
}

void mp2k_start(mp2k_player *p, u32 h)
{
    mp2k_stop(p);
    memset(p->ringL, 0, sizeof(p->ringL));
    memset(p->ringR, 0, sizeof(p->ringR));
    memset(p->memacc, 0, sizeof(p->memacc));
    p->ringPos = 0;
    p->songHeader = h;
    p->loops = 0;
    p->frames = 0;
    if (!rom_ok(h, 8)) return;
    u8 nt = rom_u8(h);
    if (nt > MP2K_MAX_TRACKS) nt = MP2K_MAX_TRACKS;
    p->trackCount = nt;
    p->priority = rom_u8(h + 2);
    u8 rv = rom_u8(h + 3);
    p->reverb = (rv & 0x80) ? (rv & 0x7F) : p->modeReverb;
    p->tone = rom_u32(h + 4);
    p->clock = 0;
    p->tempoD = 150;
    p->tempoI = 150;
    p->tempoU = 0x100;
    p->tempoC = 0;
    p->fadeOV = 0;
    for (int i = 0; i < nt; i++) {
        memset(&p->tracks[i], 0, sizeof(p->tracks[i]));
        p->tracks[i].flags = F_EXIST | F_START;
        p->tracks[i].cmdPtr = rom_u32(h + 8 + i * 4);
    }
    p->playing = nt > 0;
}

void mp2k_fadeout(mp2k_player *p, u16 frames)
{
    if (!p->playing || p->fading) return;
    p->fading = 1;
    p->fadeOV = 64 << 8;
    p->fadeStep = frames ? (64 << 8) / frames : 64 << 8;
    if (!p->fadeStep) p->fadeStep = 1;
}

int mp2k_active_voices(const mp2k_player *p)
{
    int n = 0;
    for (int i = 0; i < p->maxChans; i++) if (p->ds[i].status & SF_ON) n++;
    for (int i = 0; i < 4; i++) if (p->cgb[i].on) n++;
    return n;
}

void mp2k_frame(mp2k_player *p, s16 *out)
{
    u32 n = p->spf;
    p->frames++;
    if (p->playing) {
        if (p->fading) {
            if (p->fadeOV <= p->fadeStep) {
                mp2k_stop(p);
            } else {
                p->fadeOV -= p->fadeStep;
                for (int i = 0; i < p->trackCount; i++)
                    if (p->tracks[i].flags & F_EXIST) {
                        p->tracks[i].volX = p->fadeOV >> 8;
                        p->tracks[i].flags |= F_VOLCHG;
                    }
            }
        }
    }
    if (p->playing) {
        p->tempoC += p->tempoI;
        while (p->tempoC >= 150 && p->playing) {
            tick(p);
            p->tempoC -= 150;
        }
        update_volpit(p);
    }
    cgb_frame(p);

    s32 *L = p->mixL, *R = p->mixR;
    memset(L, 0, n * sizeof(s32));
    memset(R, 0, n * sizeof(s32));
    ds_mix(p, L, R, n);

    /* reverb + clamp to 8-bit like the GBA FIFO */
    u32 cur = p->ringPos * n;
    u32 nxt = ((p->ringPos + 1) % p->ringFrames) * n;
    s8 *rl = p->ringL, *rr = p->ringR;
    u32 rv = p->reverb;
    for (u32 i = 0; i < n; i++) {
        s32 base = 0;
        if (rv) {
            base = ((s32)rl[cur + i] + rr[cur + i] + rl[nxt + i] + rr[nxt + i]) * (s32)rv >> 9;
            if (base & 0x80) base++;
            base = (s8)base;
        }
        s32 l = base + (L[i] >> 8), r = base + (R[i] >> 8);
        if (l > 127) l = 127; else if (l < -128) l = -128;
        if (r > 127) r = 127; else if (r < -128) r = -128;
        rl[cur + i] = (s8)l;
        rr[cur + i] = (s8)r;
        L[i] = l * 4;
        R[i] = r * 4;
    }
    p->ringPos = (p->ringPos + 1) % p->ringFrames;

    psg_render(p, L, R, n);
    for (u32 i = 0; i < n; i++) {
        s32 l = L[i] * 40, r = R[i] * 40;
        if (l > 32767) l = 32767; else if (l < -32768) l = -32768;
        if (r > 32767) r = 32767; else if (r < -32768) r = -32768;
        out[i * 2] = (s16)l;
        out[i * 2 + 1] = (s16)r;
    }
}

/* ------------------------------------------------------------------ */
/* Preload: walk every track once and load the samples of all voices    */
/* ------------------------------------------------------------------ */
static int load_tone(u32 addr, int depth)
{
    if (!rom_ok(addr, 12)) return 0;
    u8 b[12];
    rom_read(addr, b, 12);
    u32 wav = b[4] | (b[5] << 8) | (b[6] << 16) | ((u32)b[7] << 24);
    if (b[0] & (T_SPL | T_RHY)) {
        if (depth) return 0;
        int n = 0;
        if (b[0] & T_SPL) {
            u32 tbl = b[8] | (b[9] << 8) | (b[10] << 16) | ((u32)b[11] << 24);
            u8 used[128];
            memset(used, 0, sizeof(used));
            for (int k = 0; k < 128; k++)
                if (rom_ok(tbl + k, 1)) { u8 v = rom_u8(tbl + k); if (v < 128) used[v] = 1; }
            for (int k = 0; k < 128; k++) if (used[k]) n += load_tone(wav + k * 12, 1);
        } else {
            for (int k = 0; k < 128; k++) n += load_tone(wav + k * 12, 1);
        }
        return n;
    }
    if (b[0] & T_CGB) return 0;
    return cache_get(wav) ? 1 : 0;
}

int mp2k_preload(mp2k_player *p, u32 h)
{
    (void)p;
    if (!rom_ok(h, 8)) return 0;
    u8 nt = rom_u8(h);
    if (nt > MP2K_MAX_TRACKS) nt = MP2K_MAX_TRACKS;
    u32 tone = rom_u32(h + 4);
    u8 used[128];
    memset(used, 0, sizeof(used));
    for (int ti = 0; ti < nt; ti++) {
        u32 ptr = rom_u32(h + 8 + ti * 4);
        u32 stack[3];
        int sp = 0;
        u8 rs = 0;
        for (int guard = 0; guard < 65536; guard++) {
            if (!rom_ok(ptr, 1)) break;
            u8 c = rom_u8(ptr);
            if (c < 0x80) { c = rs; }
            else { ptr++; if (c >= 0xBD) rs = c; }
            if (c < 0x80) break;
            if (c <= 0xB0) continue;                     /* wait */
            if (c >= 0xCF) {                              /* note: up to 3 args */
                for (int k = 0; k < 3 && rom_ok(ptr, 1) && rom_u8(ptr) < 0x80; k++) ptr++;
                continue;
            }
            if (c == 0xB1) {
                break;
            } else if (c == 0xB2) {
                break; /* loop back: everything was seen */
            } else if (c == 0xB3) {
                if (sp < 3) { stack[sp++] = ptr + 4; ptr = rom_u32(ptr); } else break;
            } else if (c == 0xB4) {
                if (sp) ptr = stack[--sp];
            } else if (c == 0xB5) {
                ptr += 5;
            } else if (c == 0xB9) {
                u8 op = rom_u8(ptr);
                ptr += 3;
                if (op >= 6) ptr += 4;
            } else if (c == 0xBD) {
                used[rom_u8(ptr) & 127] = 1;
                ptr++;
            } else if (c == 0xCC) {
                ptr += 2;
            } else if (c == 0xCD) {
                u8 x = rom_u8(ptr++);
                if (x == 1 || x == 0x0D) ptr += 4;
                else if (x == 0x0C) ptr += 2;
                else ptr += 1;
            } else if (c == 0xCE) {
                if (rom_ok(ptr, 1) && rom_u8(ptr) < 0x80) ptr++;
            } else {
                ptr++; /* one-argument commands */
            }
        }
    }
    int n = 0;
    for (int v = 0; v < 128; v++) if (used[v]) n += load_tone(tone + v * 12, 0);
    return n;
}
