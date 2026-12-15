/* 16-bit bitmap screens + 12px Japanese text (Shinonome font) */
#include "gfx.h"

extern const unsigned char font_half[95][12];
extern const unsigned int font_full_count;
extern const unsigned short font_full_code[];
extern const unsigned short font_full[][12];

u16 *scrTop, *scrBot;

void gfx_init(void)
{
    videoSetMode(MODE_5_2D);
    videoSetModeSub(MODE_5_2D);
    vramSetBankA(VRAM_A_MAIN_BG);
    vramSetBankC(VRAM_C_SUB_BG);
    int t = bgInit(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    int b = bgInitSub(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    scrTop = bgGetGfxPtr(t);
    scrBot = bgGetGfxPtr(b);
    gfx_clear(scrTop, C_BG);
    gfx_clear(scrBot, C_BG);
}

void gfx_fill(u16 *s, int x, int y, int w, int h, u16 c)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > 256) w = 256 - x;
    if (y + h > 192) h = 192 - y;
    for (int j = 0; j < h; j++) {
        u16 *p = s + (y + j) * 256 + x;
        for (int i = 0; i < w; i++) p[i] = c;
    }
}

void gfx_clear(u16 *s, u16 c) { gfx_fill(s, 0, 0, 256, 192, c); }

static u32 next_cp(const char **pp)
{
    const u8 *p = (const u8 *)*pp;
    u32 c = *p++;
    if (c >= 0xF0 && (p[0] & 0xC0) == 0x80) { c = ((c & 7) << 18) | ((p[0] & 63) << 12) | ((p[1] & 63) << 6) | (p[2] & 63); p += 3; }
    else if (c >= 0xE0 && (p[0] & 0xC0) == 0x80) { c = ((c & 15) << 12) | ((p[0] & 63) << 6) | (p[1] & 63); p += 2; }
    else if (c >= 0xC0 && (p[0] & 0xC0) == 0x80) { c = ((c & 31) << 6) | (p[0] & 63); p += 1; }
    *pp = (const char *)p;
    return c;
}

static int find_full(u32 cp)
{
    int lo = 0, hi = (int)font_full_count - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (font_full_code[m] == cp) return m;
        if (font_full_code[m] < cp) lo = m + 1;
        else hi = m - 1;
    }
    return -1;
}

int gfx_text(u16 *s, int x, int y, const char *t, u16 c, int maxx)
{
    if (maxx > 256) maxx = 256;
    while (*t) {
        u32 cp = next_cp(&t);
        if (cp >= 0x20 && cp < 0x7F) {
            if (x + 6 > maxx) break;
            const unsigned char *g = font_half[cp - 0x20];
            for (int j = 0; j < 12; j++) {
                if (y + j < 0 || y + j >= 192) continue;
                u16 *p = s + (y + j) * 256 + x;
                for (int i = 0; i < 6; i++) if (g[j] & (1 << i)) p[i] = c;
            }
            x += 6;
        } else {
            int gi = find_full(cp);
            if (x + 12 > maxx) break;
            if (gi < 0) gi = find_full(0x3013); /* geta mark */
            if (gi >= 0) {
                const unsigned short *g = font_full[gi];
                for (int j = 0; j < 12; j++) {
                    if (y + j < 0 || y + j >= 192) continue;
                    u16 *p = s + (y + j) * 256 + x;
                    for (int i = 0; i < 12; i++) if (g[j] & (1 << i)) p[i] = c;
                }
            }
            x += 12;
        }
    }
    return x;
}

int gfx_text_width(const char *t)
{
    int w = 0;
    while (*t) {
        u32 cp = next_cp(&t);
        w += (cp >= 0x20 && cp < 0x7F) ? 6 : 12;
    }
    return w;
}
