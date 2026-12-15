#ifndef ROMSRC_H
#define ROMSRC_H
enum { SRC_NONE, SRC_CART, SRC_FILE };
int  romsrc_open_cart(void);
int  romsrc_open_file(const char *path);
void romsrc_close(void);
int  romsrc_kind(void);
int  romsrc_cart_present(void);
#include <stdint.h>
uint32_t romsrc_read_chunk(uint32_t off, void *dst, uint32_t len);
#endif
