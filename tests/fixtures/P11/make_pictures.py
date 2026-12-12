#!/usr/bin/env python3
"""Writes the net recording tests/net/P11/cards/ for the card gallery (src/ui/dev_cards.c): synthetic PNG pictures
(flat colour blocks, no third-party image) under the Twitch URL forms the cards ask for, so the gallery exercises
template filling, decode sizes, masks and the upload budget without network. Stdlib only.

    python tests/fixtures/P11/make_pictures.py          (re-run when dev_cards.c changes its URLs)
"""
import os
import struct
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
OUT = os.path.join(ROOT, 'tests', 'net', 'P11', 'cards')
CDN = 'https://static-cdn.jtvnw.net/'
PALETTES = [
    [(0x2E, 0x6F, 0x9E), (0x4F, 0xA3, 0xC7), (0xE8, 0xD9, 0xA0), (0x3B, 0x2F, 0x2F)],
    [(0x5B, 0x3A, 0x29), (0x9C, 0x6B, 0x3E), (0x3E, 0x5C, 0x2E), (0x1F, 0x1F, 0x24)],
    [(0x87, 0xCE, 0xEB), (0x6B, 0x8E, 0x23), (0x80, 0x80, 0x80), (0x2F, 0x4F, 0x4F)],
    [(0xF4, 0xF1, 0xEA), (0x2B, 0x2B, 0x2B), (0x8B, 0x00, 0x8B), (0x1E, 0x90, 0xFF)],
    [(0x55, 0x6B, 0x2F), (0x8F, 0xBC, 0x8F), (0x2E, 0x2E, 0x1F), (0xB8, 0x86, 0x0B)],
    [(0xD2, 0x69, 0x1E), (0x46, 0x82, 0xB4), (0xF5, 0xDE, 0xB3), (0x4B, 0x00, 0x82)],
]


def png(w, h, pal):
    """Four horizontal bands and a light block in the middle: compresses to a few KB."""
    rows = []
    for y in range(h):
        band = pal[min(3, y * 4 // h)]
        line = bytearray(b'\x00')
        for x in range(w):
            inner = w // 3 <= x < 2 * w // 3 and h // 3 <= y < 2 * h // 3
            c = tuple(min(255, v + 70) for v in band) if inner else band
            line += bytes(c)
        rows.append(bytes(line))
    raw = zlib.compress(b''.join(rows), 9)

    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xFFFFFFFF)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
            chunk(b'IDAT', raw) + chunk(b'IEND', b''))


def fnv(s):
    h = 1469598103934665603
    for b in s.encode('utf-8'):
        h = ((h ^ b) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def main():
    os.makedirs(OUT, exist_ok=True)
    pics = []
    for i in range(6):
        pics.append((CDN + 'previews-ttv/live_user_gallery_%d-800x450.jpg' % i, png(800, 450, PALETTES[i])))
        pics.append((CDN + 'jtv_user_pictures/gallery_%d-profile_image-300x300.png' % i,
                     png(300, 300, PALETTES[(i + 2) % 6])))
        pics.append((CDN + 'ttv-boxart/%d-272x380.jpg' % (9000 + i), png(272, 380, PALETTES[(i + 4) % 6])))
    index = []
    for url, body in pics:
        key = 'GET %s %016x' % (url, 0)
        name = '%016x.http' % fnv(key)
        with open(os.path.join(OUT, name), 'wb') as f:
            f.write(b'SHRUG-NETREPLAY 1\nstatus 200\nkey %s\nlength %d\n\n' % (key.encode(), len(body)))
            f.write(body)
        index.append('%s\t200\t%d\t%s\n' % (name, len(body), key))
    with open(os.path.join(OUT, 'index.tsv'), 'w', encoding='utf-8', newline='\n') as f:
        f.write(''.join(index))
    print('%d pictures, %d KB in %s' % (len(pics), sum(len(b) for _, b in pics) // 1024, OUT))


if __name__ == '__main__':
    main()
