#!/usr/bin/env python3
"""Replace the KENWOOD power-on logo in a TH-D74 V1.11 FIRMWARE image.

The logo is drawn by FUN_c00a8c14 right after the LCD init clears the screen to white: a 240 x 30 strip at
y = 75, rows stored bottom-up, 1 byte per pixel (palette index 0..15) at 0xC00A8CD4 (7200 bytes), 16-entry RGB565 palette at
0xC00A8CB4. This tool rewrites those two tables in place (same size, no code change) from text or an image.

  boot_logo.py IN.bin OUT.bin --text N0CALL [--fg 000000] [--bg ffffff] [--font PATH --face N] [--size 30]
  boot_logo.py IN.bin OUT.bin --image logo.png          (scaled to fit 240x30, centred on --bg)
  boot_logo.py IN.bin --show preview.png                 (render what IN.bin shows at power-on)

The rest of the screen stays the LCD-init white (0xFFFF), so --bg other than white gives a coloured band.
Writes OUT.bin and OUT.bin's preview (OUT_logo.png). Refuses if the drawing code differs from stock V1.11
or the region holds neither the stock logo nor a valid 16-colour replacement.

Full-screen mode (what the ARM build uses): src/arm/logo.c retargets the boot call to the strip routine
(BL at 0xC006270E) to its own routine, which blits a 240 x 180 RGB565 image linked into the mod code.
This tool makes that image:

  boot_logo.py --full logo_full.raw --image logo.png     (240x180 recommended; other sizes are shrunk to fit
                                                          and centred on --bg, never enlarged)
  boot_logo.py --full logo_full.raw --text N0CALL        (text centred, same place as the stock logo)

The .raw file is 86400 bytes: little-endian RGB565, rows bottom-up (the LCD blit reads the last row first).
A preview of what the radio will show is written next to it (logo_full.png, 2x scale).
"""
import argparse
import os
import struct
import sys

BASE = 0xC0000000
FUNC, FUNC_END = 0xC00A8C14, 0xC00A8CB4     # drawing code + its literal pool (must match stock)
PAL = 0xC00A8CB4                            # 16 x u16 RGB565
PIX = 0xC00A8CD4                            # 240 x 30 x u8
W, H, Y0 = 240, 30, 75
SW, SH = 240, 180                           # full screen
STOCK = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 're', 'v111', '00_FIRMWARE_00200000.bin')


def off(a):
    return a - BASE


def rgb565(r, g, b):
    return (r >> 3) << 11 | (g >> 2) << 5 | b >> 3


def from565(p):
    r, g, b = (p >> 8) & 0xF8, (p >> 3) & 0xFC, (p << 3) & 0xF8
    return r | r >> 5, g | g >> 6, b | b >> 5


def check(img, stock):
    if img[off(FUNC):off(FUNC_END)] != stock[off(FUNC):off(FUNC_END)]:
        sys.exit('refusing: logo drawing code at 0xC00A8C14 differs from stock V1.11')
    region = slice(off(PAL), off(PIX) + W * H)
    if img[region] == stock[region]:
        return 'stock KENWOOD logo'
    if max(img[off(PIX):off(PIX) + W * H]) > 15:
        sys.exit('refusing: logo region holds neither the stock logo nor a 16-colour replacement')
    return 'earlier replacement'


def render_text(text, fg, bg, font_path, face, size):
    from PIL import Image, ImageDraw, ImageFont
    font = ImageFont.truetype(font_path, size, index=face)
    im = Image.new('RGB', (W, H), bg)
    d = ImageDraw.Draw(im)
    x0, y0, x1, y1 = d.textbbox((0, 0), text, font=font)
    if x1 - x0 > W - 4 or y1 - y0 > H:
        sys.exit(f'text {text!r} is {x1 - x0}x{y1 - y0} px at size {size}: too big for {W}x{H}, use a smaller --size')
    d.text(((W - (x1 - x0)) // 2 - x0, (H - (y1 - y0)) // 2 - y0), text, font=font, fill=fg)
    return im


def render_image(path, bg, w=W, h=H):
    from PIL import Image
    src = Image.open(path).convert('RGBA')
    if src.size != (w, h):
        print(f'note: {path} is {src.width}x{src.height}; shrinking to fit {w}x{h} and centring on the background')
    src.thumbnail((w, h), Image.LANCZOS)
    im = Image.new('RGB', (w, h), bg)
    im.paste(src, ((w - src.width) // 2, (h - src.height) // 2), src)
    return im


def full_screen(a, fg, bg):
    """240x180 RGB565 (rounded), rows bottom-up; returns (raw bytes, RGB preview image)."""
    from PIL import Image
    if a.text:
        im = Image.new('RGB', (SW, SH), bg)
        im.paste(render_text(a.text, fg, bg, a.font, a.face, a.size), (0, Y0))
    else:
        im = render_image(a.image, bg, SW, SH)
    px = list(im.getdata())
    out = bytearray()
    for y in range(SH - 1, -1, -1):
        for r, g, b in px[y * SW:(y + 1) * SW]:
            out += struct.pack('<H', ((r * 31 + 127) // 255) << 11 | ((g * 63 + 127) // 255) << 5
                               | (b * 31 + 127) // 255)
    return bytes(out)


def full_preview(raw, path):
    from PIL import Image
    im = Image.new('RGB', (SW, SH))
    for y in range(SH):
        row = SH - 1 - y                                         # stored row y = screen row SH-1-y
        for x in range(SW):
            im.putpixel((x, row), from565(struct.unpack_from('<H', raw, (y * SW + x) * 2)[0]))
    im.resize((SW * 2, SH * 2), Image.NEAREST).save(path)


def quantize(im):
    from PIL import Image
    q = im.quantize(colors=16, method=Image.MEDIANCUT, dither=Image.NONE)
    pal = q.getpalette()[:48]
    pal += [255] * (48 - len(pal))
    pal565 = [rgb565(*pal[i * 3:i * 3 + 3]) for i in range(16)]
    pix = q.tobytes()
    # stored bottom-up: the draw path ends in the LCD driver's bottom-up blit (c0079056 -> c00b2768)
    return b''.join(pix[(H - 1 - y) * W:(H - y) * W] for y in range(H)), pal565


def preview(pix, pal565, path):
    from PIL import Image
    im = Image.new('RGB', (240, 180), (255, 255, 255))
    for y in range(H):
        for x in range(W):
            im.putpixel((x, Y0 + H - 1 - y), from565(pal565[pix[y * W + x]]))   # stored row y = screen row H-1-y
    im.resize((480, 360), Image.NEAREST).save(path)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('inp', nargs='?')
    ap.add_argument('out', nargs='?')
    ap.add_argument('--full', metavar='RAW', help='write a 240x180 full-screen image for src/arm/logo.c')
    g = ap.add_mutually_exclusive_group()
    g.add_argument('--text')
    g.add_argument('--image')
    g.add_argument('--show', metavar='PNG')
    ap.add_argument('--fg', default='000000')
    ap.add_argument('--bg', default='ffffff')
    ap.add_argument('--font', default='/System/Library/Fonts/HelveticaNeue.ttc')
    ap.add_argument('--face', type=int, default=1, help='face index in a .ttc (HelveticaNeue: 1 = Bold)')
    ap.add_argument('--size', type=int, default=30)
    a = ap.parse_args()
    fg = tuple(int(a.fg[i:i + 2], 16) for i in (0, 2, 4))
    bg = tuple(int(a.bg[i:i + 2], 16) for i in (0, 2, 4))

    if a.full:
        if a.inp or a.show or not (a.text or a.image):
            ap.error('--full RAW takes --text or --image and no firmware files')
        raw = full_screen(a, fg, bg)
        assert len(raw) == SW * SH * 2
        open(a.full, 'wb').write(raw)
        pv = os.path.splitext(a.full)[0] + '.png'
        full_preview(raw, pv)
        print(f'logo: full screen {SW}x{SH} from {"text " + repr(a.text) if a.text else a.image}; {a.full}; preview {pv}')
        return
    if not a.inp:
        ap.error('give IN.bin (or --full RAW)')

    img = bytearray(open(a.inp, 'rb').read())
    stock = open(STOCK, 'rb').read()
    was = check(img, stock)
    if a.show:
        pal = list(struct.unpack_from('<16H', img, off(PAL)))
        preview(img[off(PIX):off(PIX) + W * H], pal, a.show)
        print(f'{a.inp}: {was}; preview -> {a.show}')
        return
    if not a.out or not (a.text or a.image):
        ap.error('give OUT and --text or --image')
    im = render_text(a.text, fg, bg, a.font, a.face, a.size) if a.text else render_image(a.image, bg)
    pix, pal = quantize(im)
    img[off(PAL):off(PAL) + 32] = struct.pack('<16H', *pal)
    img[off(PIX):off(PIX) + W * H] = pix
    open(a.out, 'wb').write(img)
    pv = os.path.splitext(a.out)[0] + '_logo.png'
    preview(pix, pal, pv)
    print(f'logo: replaced {was} with {"text " + repr(a.text) if a.text else a.image}; {a.out}; preview {pv}')


if __name__ == '__main__':
    main()
