#!/usr/bin/env python3
"""Build icons.bin (item pictures for the Flipper app) from YOUR OWN Paradise ROM dump.

    python3 make_icons.py tamadump.bin tama_items.h icons.bin

Copy icons.bin to the Flipper SD card as /ext/apps_data/tama_paradise/icons.bin.
The pictures are Bandai's artwork, so the file stays with you: do not publish it.
Needs Pillow (pip install pillow). The sprite format is from GMMan/tama-para-research
(formats/sprites.md, formats/archive.md); this decoder is written from that description.

icons.bin layout (little endian):
    "TPI1", u8 width, u8 height, u16 count         8 byte header
    count x u8   1 = this item has a picture
    count x (width/8*height) bytes of XBM bitmap (1 = black), in tama_items.h order
"""
import re
import struct
import sys
from PIL import Image

W = H = 24
BOX = 24
TABLES = ((1206548, 236), (1217404, 101), (1222096, 69))  # 46-byte item records in the Paradise ROM
BAYER = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]


def find_sprite_pack(d):
    best = None
    pos = 0
    while True:
        i = d.find(b'ARC2', pos)
        if i < 0:
            break
        pos = i + 1
        length, nfiles = struct.unpack_from('<II', d, i + 8)
        if nfiles >= 2 and (best is None or length > best[1]):
            best = (i, length, nfiles)
    if not best:
        sys.exit('no ARC2 archive found: is this a Paradise ROM dump?')
    base = best[0]
    _flags, off, _cl, _ul = struct.unpack_from('<IIII', d, base + 16 + 16)  # entry 1 = sprite pack
    return base + off


def rle(buf, wordwise):
    out = bytearray()
    i = 0
    u = 4 if wordwise else 1
    while i + u <= len(buf):
        c = int.from_bytes(buf[i:i + u], 'little')
        i += u
        if c == 0:
            break
        if c & (1 << (8 * u - 1)):
            n = c & (0x7f if u == 1 else 0x0fffffff)
            out += buf[i:i + n * u]
            i += n * u
        else:
            out += buf[i:i + u] * c
            i += u
    return bytes(out)


def c565(v):
    return ((v >> 11) & 31) * 255 // 31, ((v >> 5) & 63) * 255 // 63, (v & 31) * 255 // 31


class Sprites:
    def __init__(self, d):
        self.d = d
        self.pk = find_sprite_pack(d)
        first = struct.unpack_from('<I', d, self.pk)[0]
        self.n = first // 4
        self.offs = [struct.unpack_from('<I', d, self.pk + 4 * i)[0] for i in range(self.n)]

    def first_frame(self, idx):
        """First frame of sprite idx as an RGBA image (transparent where the ROM says so), or None."""
        if not 0 <= idx < self.n:
            return None
        d = self.d
        p = self.pk + self.offs[idx]
        (_dl, fl, bpp, ns, w, h, _ox, _oy, _iw, _ih, _pb, nps, tr, po, pxo, _pad) = struct.unpack_from(
            '<IBBHBBbbBBBBHHHH', d, p)
        if bpp > 3 or ns < 1 or not w or not h:
            return None
        bits = (1, 2, 4, 8)[bpp]
        ncol = 1 << bits
        pal = [c565(struct.unpack_from('<H', d, p + po + 2 * k)[0]) for k in range(ncol)]
        if fl & 0x60:
            off, ln = struct.unpack_from('<II', d, p + pxo)
            raw = bool(off & 0x80000000)
            off &= 0x7fffffff
            buf = bytes(d[p + pxo + off:p + pxo + off + ln])
            if fl & 0x80:
                buf = bytes(b ^ 0x53 for b in buf)
            if not raw:
                buf = rle(buf, bool(fl & 0x40))
        else:
            buf = bytes(d[p + pxo:p + pxo + (w * h * bits + 7) // 8])
            if fl & 0x80:
                buf = bytes(b ^ 0x53 for b in buf)
        if len(buf) * 8 < w * h * bits:
            return None
        v = int.from_bytes(buf, 'little')
        im = Image.new('RGBA', (w, h), (0, 0, 0, 0))
        px = im.load()
        for k in range(w * h):
            c = (v >> (bits * k)) & (ncol - 1)
            if c != tr:
                px[k % w, k // w] = pal[c] + (255,)
        return im


def to_xbm(im):
    """RGBA picture -> W x H 1-bit XBM bytes: dark outlines solid, mid tones lightly dithered."""
    bb = im.getchannel('A').getbbox()
    if not bb:
        return None
    im = im.crop(bb)
    sc = min(BOX / im.width, BOX / im.height)
    nw, nh = max(1, round(im.width * sc)), max(1, round(im.height * sc))
    im = im.resize((nw, nh), Image.LANCZOS)
    bg = Image.new('RGBA', im.size, (255, 255, 255, 255))
    bg.alpha_composite(im)
    g = Image.new('L', (W, H), 255)
    g.paste(bg.convert('L'), ((W - nw) // 2, (H - nh) // 2))
    p = g.load()
    dark, light = 110, 215
    rows = []
    for y in range(H):
        row = bytearray(W // 8)
        for x in range(W):
            v = p[x, y]
            black = False
            if v < dark:
                black = True
            elif v < light:
                t = (light - v) / (light - dark)
                black = t * 16 * 0.55 > BAYER[y % 4][x % 4] + 0.5
            if black:
                row[x // 8] |= 1 << (x % 8)
        rows.append(bytes(row))
    return b''.join(rows)


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    dump, items_h, out = sys.argv[1:]
    d = open(dump, 'rb').read()
    items = [int(m.group(1)) for m in re.finditer(r'\{(\d+),\s*\d+,\s*\d+,\s*"', open(items_h).read())]
    spr = Sprites(d)
    recs = {}  # item id -> sprite number (word 2 of the record, or word 3 when word 2 is 0)
    for off, cnt in TABLES:
        for k in range(cnt):
            w = struct.unpack_from('<23H', d, off + 46 * k)
            if w[0] and w[0] not in recs:
                for s in (w[2], w[3]):
                    if 0 < s < spr.n:
                        recs[w[0]] = s
                        break
    if sum(1 for i in items if i in recs) < len(items) * 0.9:
        sys.exit('item records not where expected: this dump differs from the one the tool was written for')
    present = bytearray()
    bitmaps = []
    size = W // 8 * H
    for i in items:
        xb = None
        if i in recs:
            im = spr.first_frame(recs[i])
            xb = to_xbm(im) if im else None
        present.append(1 if xb else 0)
        bitmaps.append(xb or bytes(size))
    with open(out, 'wb') as f:
        f.write(b'TPI1' + struct.pack('<BBH', W, H, len(items)))
        f.write(bytes(present))
        for b in bitmaps:
            f.write(b)
    print('%d items, %d with a picture -> %s (%d bytes)' % (len(items), sum(present), out, 8 + len(items) * (1 + size)))
    print('without a picture:', [i for i, p in zip(items, present) if not p])


if __name__ == '__main__':
    main()
