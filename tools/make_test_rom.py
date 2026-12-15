#!/usr/bin/env python3
"""Build a small fake GBA ROM that contains an MP2K (m4a) song table, so the
scanner and the player can be tested without commercial software."""
import math, struct, sys

ROM = bytearray(0x40000)
BASE = 0x08000000
cur = 0x2000

def alloc(data, align=4):
    global cur
    cur = (cur + align - 1) & ~(align - 1)
    a = cur
    ROM[a:a + len(data)] = data
    cur += len(data)
    return BASE + a

def u32(v): return struct.pack('<I', v)

# header
ROM[0:4] = u32(0xEA00002E)
ROM[0xA0:0xAC] = b'MP2K TEST   '
ROM[0xAC:0xB0] = b'TEST'
ROM[0xB0:0xB2] = b'01'
ROM[0xB2] = 0x96

# m4aSoundMode literal near the function: reverb off, 8 ch, vol 12, 13379 Hz, DA 8bit
ROM[0xFF0:0xFF4] = u32(0x0094C800)

# samples
def wave(samples, rate, loop_start=None, comp=False):
    n = len(samples)
    flags = 0x40 if loop_start is not None else 0
    hdr = struct.pack('<HBBIII', 1 if comp else 0, 0, flags, int(rate * 1024), loop_start or 0, n)
    if not comp:
        body = bytes((s & 0xFF) for s in samples) + b'\0'
    else:
        table = [0, 1, 4, 9, 16, 25, 36, 49, -64, -49, -36, -25, -16, -9, -4, -1]
        body = bytearray()
        for b in range(0, n, 64):
            blk = samples[b:b + 64] + [samples[-1]] * (64 - len(samples[b:b + 64]))
            out = [blk[0] & 0xFF]
            cur_v = blk[0]
            nibs = []
            for k in range(1, 64):
                best = min(range(16), key=lambda i: abs(((cur_v + table[i] + 128) % 256 - 128) - blk[k]))
                cur_v = (cur_v + table[best] + 128) % 256 - 128
                nibs.append(best)
            out.append(nibs[0])          # low nibble of byte 1
            for k in range(1, 63, 2):
                out.append((nibs[k] << 4) | nibs[k + 1])
            body += bytes(out)
    return alloc(hdr + body)

saw = [int(100 * (2 * (i / 64) - 1)) for i in range(64)]
w_saw = wave(saw, 261.63 * 64, loop_start=0)
sine = [int(110 * math.sin(2 * math.pi * i / 64)) for i in range(64 * 40)]
w_sine_c = wave(sine, 261.63 * 64, loop_start=64 * 20, comp=True)
import random
random.seed(1)
snare = [int(random.uniform(-100, 100) * math.exp(-i / 900)) for i in range(4000)]
w_snare = wave(snare, 13379)
wav_tri = alloc(bytes([0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF, 0xFE, 0xDC, 0xBA, 0x98, 0x76, 0x54, 0x32, 0x10]))

def tone(t, key, length, ps, wav, a, d, s, r):
    return struct.pack('<BBBBIBBBB', t, key, length, ps, wav, a, d, s, r)

# drum kit: key 36 noise, 38 fixed sample snare, 42 short noise (hihat)
drum = bytearray(tone(0, 60, 0, 0, w_saw, 255, 0, 255, 0) * 128)
drum[36 * 12:37 * 12] = tone(0x04, 60, 0, 0x80 + 0x40, 0, 0, 2, 0, 0)       # noise, centered
drum[38 * 12:39 * 12] = tone(0x08, 60, 0, 0x80 + 0x40 + 10, w_snare, 255, 0, 255, 0)
drum[42 * 12:43 * 12] = tone(0x04, 60, 0, 0x80 + 0x40 - 20, 1, 0, 1, 0, 0)  # 7-bit noise
drum_a = alloc(bytes(drum))

ksplit_sub = alloc(tone(0, 60, 0, 0, w_saw, 255, 200, 160, 200) + tone(2, 60, 0, 0, 1, 0, 2, 8, 2))
ksplit_tbl = alloc(bytes([0] * 60 + [1] * 68))

vg = bytearray(tone(0, 60, 0, 0, w_saw, 255, 0, 255, 0) * 128)
vg[0:12] = tone(0x00, 60, 0, 0, w_saw, 255, 230, 180, 220)          # 0 saw
vg[12:24] = tone(0x01, 60, 0, 0, 2, 0, 3, 10, 2)                     # 1 square1 duty 50%
vg[24:36] = tone(0x03, 60, 0, 0, wav_tri, 0, 0, 15, 0)               # 2 wave
vg[36:48] = tone(0x80, 60, 0, 0, drum_a, 0, 0, 0, 0)                 # 3 drums
vg[48:60] = struct.pack('<BBBBII', 0x40, 60, 0, 0, ksplit_sub, ksplit_tbl)  # 4 key split
vg[60:72] = tone(0x00, 60, 0, 0, w_sine_c, 255, 0, 255, 230)         # 5 DPCM sine
vg_a = alloc(bytes(vg))

# sequence helpers
def N(length): return 0xCF + {1:1,2:2,3:3,4:4,6:6,8:8,12:12,16:16,24:24,36:28,48:32,96:48}[length]
def W(length): return 0x80 + {1:1,2:2,3:3,4:4,6:6,8:8,12:12,16:16,24:24,36:28,48:32,96:48}[length]
TEMPO, VOICE, VOL, PAN, BEND, BENDR, LFOS, MOD, MODT = 0xBB, 0xBD, 0xBE, 0xBF, 0xC0, 0xC1, 0xC2, 0xC4, 0xC5
GOTO, PATT, PEND, REPT, FINE, TIE, EOT, KEYSH, PRIO = 0xB2, 0xB3, 0xB4, 0xB5, 0xB1, 0xCF, 0xCE, 0xBC, 0xBA

def track(parts):
    """parts: list of ints or ('ptr', label) ; returns bytes with label fixups later"""
    return parts

def build(seq, loop_label_index=None):
    # seq: list of ints, or ('goto', idx)
    pass

def put_track(cmds):
    """cmds: list of ints; a tuple ('L',) marks the loop point, ('GOTO',) jumps there"""
    global cur
    cur = (cur + 3) & ~3
    start = BASE + cur
    out = bytearray()
    loop = start
    fix = []
    for c in cmds:
        if c == 'L':
            loop = start + len(out)
        elif c == 'GOTO':
            out += bytes([GOTO]) + u32(loop)
        elif isinstance(c, tuple) and c[0] == 'PATT':
            out += bytes([PATT]) + u32(c[1])
        elif isinstance(c, tuple) and c[0] == 'REPT':
            out += bytes([REPT, c[1]]) + u32(loop)
        else:
            out.append(c)
    return alloc(bytes(out), 1)

# a drum pattern (called with PATT): kick, hat, snare, hat
drum_pat = put_track([N(12), 36, 100, W(12), N(6), 42, 80, W(12), N(12), 38, 110, W(12), N(6), 42, W(12), PEND])

melody = [TEMPO, 60, VOICE, 0, VOL, 100, PAN, 0x40 - 20, PRIO, 10, LFOS, 30, 'L',
          N(24), 60, 100, W(24), N(24), 64, W(24), N(24), 67, W(24), N(48), 72, W(48),
          MOD, 20, N(24), 71, W(24), N(24), 67, W(24), MOD, 0, BENDR, 2,
          TIE, 64, 90, W(24), BEND, 0x40 + 32, W(12), BEND, 0x40, W(12), EOT, 64, W(24),
          'GOTO', FINE]
bass = [VOICE, 1, VOL, 90, PAN, 0x40 + 20, 'L',
        N(12), 36, 110, W(24), N(12), 43, W(24), N(12), 41, W(24), N(12), 43, W(24),
        N(12), 36, W(24), N(12), 43, W(24), N(12), 41, W(24), N(12), 43, W(24),
        'GOTO', FINE]
wavet = [VOICE, 2, VOL, 70, 'L', N(96), 48, 90, W(96), N(96), 53, W(96), 'GOTO', FINE]
drums = [VOICE, 3, VOL, 110, 'L', ('PATT', drum_pat), ('PATT', drum_pat), ('PATT', drum_pat), ('PATT', drum_pat), 'GOTO', FINE]

def header(tracks, prio=0, reverb=0):
    data = struct.pack('<BBBBI', len(tracks), 0, prio, reverb, vg_a) + b''.join(u32(t) for t in tracks)
    return alloc(data)

t1 = put_track(melody); t2 = put_track(bass); t3 = put_track(wavet); t4 = put_track(drums)
song0 = header([t1, t2, t3, t4], reverb=0x80 | 40)

split = put_track([TEMPO, 75, VOICE, 4, VOL, 100, 'L', N(24), 48, 100, W(24), N(24), 55, W(24), N(24), 64, W(24), N(24), 72, W(24),
                   VOICE, 5, N(48), 60, W(48), N(24), 67, W(24), KEYSH, 2, N(24), 60, W(24), KEYSH, 0, ('REPT', 2), FINE])
song1 = header([split])
song2 = header([])

# song table
songtable = alloc(u32(song0) + u32(0) + u32(song1) + u32(0) + u32(song2) + u32(1) + u32(song0) + u32(0))
mplay = alloc(u32(0x03007000) + u32(0x03007100) + u32(0x0000000A))

# m4aSongNumStart at 0x1000 (4-aligned)
fn = bytes([0x00, 0xB5, 0x00, 0x04, 0x07, 0x4A, 0x08, 0x49, 0x40, 0x0B, 0x40, 0x18, 0x83, 0x88, 0x59,
            0x00, 0xC9, 0x18, 0x89, 0x00, 0x89, 0x18, 0x0A, 0x68, 0x01, 0x68, 0x10, 0x1C, 0x00, 0xF0,
            0x00, 0xF8, 0x01, 0xBC, 0x00, 0x47])
ROM[0x1000:0x1000 + len(fn)] = fn
ROM[0x1024:0x1028] = u32(mplay)
ROM[0x1028:0x102C] = u32(songtable)
# trailing garbage entry to stop the table
open(sys.argv[1] if len(sys.argv) > 1 else 'test.gba', 'wb').write(ROM[:cur + 64])
print('ok', hex(songtable), 'size', cur)
