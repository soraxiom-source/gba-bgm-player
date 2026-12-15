/* ROM access for the player: Slot-2 cartridge or a .gba file on microSD */
#include <nds.h>
#include <stdio.h>
#include <string.h>
#include "mp2k.h"
#include "romsrc.h"

static int  srcKind = SRC_NONE;
static u32  srcSize;
static FILE *romfp;

/* ---- page cache for file mode ---- */
#define PAGE_BITS 12
#define PAGE_SIZE (1 << PAGE_BITS)
#define NPAGES 96
static u8  pageData[NPAGES][PAGE_SIZE];
static u32 pageTag[NPAGES];
static u32 pageAge[NPAGES];
static u32 ageClock;
static int lastPage = -1;

static void pages_reset(void)
{
    for (int i = 0; i < NPAGES; i++) pageTag[i] = 0xFFFFFFFF;
    lastPage = -1;
}

static const u8 *page_get(u32 pn)
{
    if (lastPage >= 0 && pageTag[lastPage] == pn) return pageData[lastPage];
    int victim = 0;
    u32 oldest = 0xFFFFFFFF;
    for (int i = 0; i < NPAGES; i++) {
        if (pageTag[i] == pn) { pageAge[i] = ++ageClock; lastPage = i; return pageData[i]; }
        if (pageAge[i] < oldest) { oldest = pageAge[i]; victim = i; }
    }
    u32 off = pn << PAGE_BITS;
    memset(pageData[victim], 0, PAGE_SIZE);
    if (off < srcSize) {
        fseek(romfp, off, SEEK_SET);
        fread(pageData[victim], 1, PAGE_SIZE, romfp);
    }
    pageTag[victim] = pn;
    pageAge[victim] = ++ageClock;
    lastPage = victim;
    return pageData[victim];
}

/* ---- slot-2: read with 16-bit accesses only ---- */
static inline u16 cart16(u32 a) { return *(vu16 *)(a & ~1u); }

int romsrc_open_cart(void)
{
    if (isDSiMode()) return 0;
    sysSetCartOwner(BUS_OWNER_ARM9);
    /* slowest ROM timings (18/6 cycles) for any cartridge */
    REG_EXMEMCNT = (REG_EXMEMCNT & ~0x1C) | (3 << 2);
    romsrc_close();
    srcKind = SRC_CART;
    srcSize = 32 << 20;
    /* fixed value 0x96 at 0xB2 marks a GBA header */
    u16 v = cart16(0x080000B2);
    if ((v & 0xFF) != 0x96) { srcKind = SRC_NONE; return 0; }
    return 1;
}

int romsrc_open_file(const char *path)
{
    romsrc_close();
    romfp = fopen(path, "rb");
    if (!romfp) return 0;
    setvbuf(romfp, NULL, _IONBF, 0);
    fseek(romfp, 0, SEEK_END);
    srcSize = ftell(romfp);
    fseek(romfp, 0, SEEK_SET);
    if (srcSize < 0xC0 || srcSize > (32 << 20)) { fclose(romfp); romfp = 0; return 0; }
    pages_reset();
    srcKind = SRC_FILE;
    return 1;
}

void romsrc_close(void)
{
    if (romfp) fclose(romfp);
    romfp = 0;
    srcKind = SRC_NONE;
    srcSize = 0;
}

int romsrc_kind(void) { return srcKind; }

/* sequential bulk read for scanning */
u32 romsrc_read_chunk(u32 off, void *dst, u32 len)
{
    if (off >= srcSize) return 0;
    if (len > srcSize - off) len = srcSize - off;
    if (srcKind == SRC_FILE) {
        fseek(romfp, off, SEEK_SET);
        return fread(dst, 1, len, romfp);
    }
    if (srcKind == SRC_CART) {
        u16 *d = (u16 *)dst;
        vu16 *s = (vu16 *)(ROM_BASE + off);
        for (u32 i = 0; i < len / 2; i++) d[i] = s[i];
        return len;
    }
    return 0;
}

u32 rom_size(void) { return srcSize; }

void rom_read(u32 addr, void *dst, u32 len)
{
    u8 *d = (u8 *)dst;
    if (!rom_ok(addr, len)) { memset(dst, 0, len); return; }
    if (srcKind == SRC_CART) {
        u32 a = addr;
        if (a & 1) { *d++ = cart16(a) >> 8; a++; len--; }
        while (len >= 2) { u16 v = cart16(a); d[0] = v; d[1] = v >> 8; d += 2; a += 2; len -= 2; }
        if (len) *d = cart16(a) & 0xFF;
        return;
    }
    if (srcKind == SRC_FILE) {
        u32 off = addr - ROM_BASE;
        while (len) {
            u32 pn = off >> PAGE_BITS, po = off & (PAGE_SIZE - 1);
            u32 n = PAGE_SIZE - po;
            if (n > len) n = len;
            memcpy(d, page_get(pn) + po, n);
            d += n; off += n; len -= n;
        }
        return;
    }
    memset(dst, 0, len);
}

u8 rom_u8(u32 addr)
{
    if (!rom_ok(addr, 1)) return 0;
    if (srcKind == SRC_CART) { u16 v = cart16(addr); return (addr & 1) ? v >> 8 : v & 0xFF; }
    u32 off = addr - ROM_BASE;
    return page_get(off >> PAGE_BITS)[off & (PAGE_SIZE - 1)];
}

u32 rom_u32(u32 addr)
{
    u8 b[4];
    rom_read(addr, b, 4);
    return b[0] | (b[1] << 8) | (b[2] << 16) | ((u32)b[3] << 24);
}

int romsrc_cart_present(void)
{
    return (cart16(0x080000B2) & 0xFF) == 0x96;
}
