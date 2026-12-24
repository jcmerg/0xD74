/* Full-screen power-on logo.
 *
 * Stock boot (0xC006270C) calls FUN_c00a8c14, which draws the 240x30 KENWOOD strip at y=75 through the
 * synchronous 16-bpp blit c0079056 -> c00b2768 (LCD window + bottom-up row copy, c00b2b76), and then sets the
 * backlight (c00a8c7a). The Makefile retargets that one BL (0xC006270E) here. We blit a 240x180 RGB565 image
 * straight from the firmware image: the framebuffer is not touched, and the stock strip routine is left as is.
 *
 * LOGO_BIN is made by tools/boot_logo.py --full: 86400 bytes, little-endian RGB565, rows stored bottom-up.
 */
#include <stdint.h>

#ifndef LOGO_BIN
#error "LOGO_BIN (tools/boot_logo.py --full output) not given"
#endif

__asm__(".section .rodata.logo,\"a\"\n"
        "    .balign 4\n"
        "    .global logo_px\n"
        "logo_px:\n"
        "    .incbin \"" LOGO_BIN "\"\n"
        "logo_px_end:\n"
        "    .if logo_px_end - logo_px - 86400\n"
        "    .error \"logo image is not 240x180 RGB565 (86400 bytes)\"\n"
        "    .endif\n"
        "    .previous\n");
extern const uint16_t logo_px[];

/* c0079056(desc, rect): copies 16 bytes of desc and the 8-byte rect, then calls c00b2768 */
struct blit16 {
    const uint16_t *px;         /* source; row (height-1) is sent first */
    uint16_t stride, height;    /* in pixels */
    uint16_t sx, sy;            /* unused by the 16-bpp path (stock: 0, y) */
    uint8_t invert, pad[3];     /* invert != 0 XORs pixels on the bus */
};
struct lcd_rect { uint16_t x, y, w, h; };
_Static_assert(sizeof(struct blit16) == 16, "blit16 layout");

#define LCD_BLIT16 ((int (*)(const struct blit16 *, const struct lcd_rect *))0xC0079057u)

void boot_logo(void)
{
    static const struct blit16 d = { logo_px, 240, 180, 0, 0, 0, { 0, 0, 0 } };
    static const struct lcd_rect r = { 0, 0, 240, 180 };
    LCD_BLIT16(&d, &r);
}
