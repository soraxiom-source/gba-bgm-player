#ifndef GFX_H
#define GFX_H
#include <nds.h>

#define RGB(r, g, b) (RGB15(r, g, b) | BIT(15))
#define C_BG     RGB(3, 4, 8)
#define C_TEXT   RGB(28, 29, 31)
#define C_DIM    RGB(15, 17, 21)
#define C_HI     RGB(31, 26, 8)
#define C_SEL    RGB(6, 10, 20)
#define C_OK     RGB(10, 28, 12)
#define C_NG     RGB(31, 10, 10)
#define C_BAR    RGB(8, 22, 31)

extern u16 *scrTop, *scrBot;
void gfx_init(void);
void gfx_fill(u16 *s, int x, int y, int w, int h, u16 c);
void gfx_clear(u16 *s, u16 c);
/* draws UTF-8 text, returns x after the text; clips at maxx */
int gfx_text(u16 *s, int x, int y, const char *utf8, u16 c, int maxx);
int gfx_text_width(const char *utf8);
#endif
