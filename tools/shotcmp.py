#!/usr/bin/env python3
r"""Compares a screenshot with a reference shot only inside the regions of a region file (ARCHITECTURE.md 10).

  python tools/shotcmp.py <shot.png> <regions.json> [--ref <ref.png>] [--diff <out.png>] [--scale]

The region file (tests/regions/<pkg>/<name>.json):
  {
    "ref": "ref/shots/04_home_top.png",     reference, relative to the repo (or --ref)
    "tolerance": 24,                        per channel: a smaller difference counts as equal (default 24)
    "max_diff": 0.02,                       allowed share of differing pixels per region (default 0.02)
    "regions": [ {"name": "rail", "rect": [x, y, w, h], "tolerance": 10, "max_diff": 0.0}, ... ],
    "ignore":  [ [x, y, w, h], ... ]        cut out of every region (live thumbnails, clocks, chat)
  }
Compares chrome, geometry and colours, not content that changes by itself. Prints one line per region (share of
differing pixels, mean difference) and writes a diff picture (default <shot>_diff.png): the reference greyed, differing
pixels red, passing regions outlined green, failing ones red. Exit 1 when a region fails. Sizes must match (--scale
resizes the shot to the reference, nearest neighbour). Uses Pillow when it is installed, else a stdlib PNG codec
(slower: about 10 s for 1920x1080).
"""
import argparse
import json
import os
import struct
import sys
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STDLIB = bool(os.environ.get('SHOTCMP_STDLIB'))   # tests the codec without Pillow


# ---- PNG (8-bit, non-interlaced: what SDL_image and the Android tools write) ----

def png_read(path):
    """(w, h, bytearray RGB)"""
    try:
        if STDLIB:
            raise ImportError
        from PIL import Image
        im = Image.open(path).convert('RGB')
        return im.width, im.height, bytearray(im.tobytes())
    except ImportError:
        pass
    data = open(path, 'rb').read()
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        sys.exit('%s: not a PNG' % path)
    pos, idat, plte, trns = 8, b'', None, None
    w = h = depth = ctype = 0
    while pos < len(data):
        n, kind = struct.unpack('>I4s', data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        pos += 12 + n
        if kind == b'IHDR':
            w, h, depth, ctype, _, _, inter = struct.unpack('>IIBBBBB', body)
            if depth != 8 or inter:
                sys.exit('%s: only 8-bit non-interlaced PNGs without Pillow' % path)
        elif kind == b'PLTE':
            plte = body
        elif kind == b'IDAT':
            idat += body
        elif kind == b'IEND':
            break
    ch = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ctype]
    raw = zlib.decompress(idat)
    stride = w * ch
    out = bytearray(h * stride)
    prev = bytearray(stride)
    i = 0
    for y in range(h):
        f = raw[i]
        line = bytearray(raw[i + 1:i + 1 + stride])
        i += 1 + stride
        if f == 1:
            for x in range(ch, stride):
                line[x] = (line[x] + line[x - ch]) & 255
        elif f == 2:
            line = bytearray((a + b) & 255 for a, b in zip(line, prev))
        elif f == 3:
            for x in range(stride):
                left = line[x - ch] if x >= ch else 0
                line[x] = (line[x] + ((left + prev[x]) >> 1)) & 255
        elif f == 4:
            for x in range(stride):
                a = line[x - ch] if x >= ch else 0
                b = prev[x]
                c = prev[x - ch] if x >= ch else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        out[y * stride:(y + 1) * stride] = line
        prev = line
    if ch == 3:
        return w, h, out
    rgb = bytearray(w * h * 3)
    for p in range(w * h):
        if ctype == 6:
            rgb[p * 3:p * 3 + 3] = out[p * 4:p * 4 + 3]
        elif ctype == 4:
            rgb[p * 3:p * 3 + 3] = bytes([out[p * 2]] * 3)
        elif ctype == 0:
            rgb[p * 3:p * 3 + 3] = bytes([out[p]] * 3)
        else:
            rgb[p * 3:p * 3 + 3] = plte[out[p] * 3:out[p] * 3 + 3]
    return w, h, rgb


def png_write(path, w, h, rgb):
    try:
        if STDLIB:
            raise ImportError
        from PIL import Image
        Image.frombytes('RGB', (w, h), bytes(rgb)).save(path)
        return
    except ImportError:
        pass
    raw = b''.join(b'\0' + bytes(rgb[y * w * 3:(y + 1) * w * 3]) for y in range(h))

    def chunk(kind, body):
        return struct.pack('>I', len(body)) + kind + body + struct.pack('>I', zlib.crc32(kind + body) & 0xFFFFFFFF)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))


def scale(w, h, rgb, nw, nh):
    out = bytearray(nw * nh * 3)
    for y in range(nh):
        sy = y * h // nh
        for x in range(nw):
            sx = x * w // nw
            out[(y * nw + x) * 3:(y * nw + x) * 3 + 3] = rgb[(sy * w + sx) * 3:(sy * w + sx) * 3 + 3]
    return out


# ---- comparison ----

def compare(shot, ref, w, h, spec):
    tol0, max0 = spec.get('tolerance', 24), spec.get('max_diff', 0.02)
    ignore = [tuple(r) for r in spec.get('ignore', [])]
    regions = spec.get('regions') or [{'name': 'all', 'rect': [0, 0, w, h]}]
    mask = bytearray(w * h)       # 1 = differs
    results = []
    for reg in regions:
        x0, y0, rw, rh = reg['rect']
        x1, y1 = min(w, x0 + rw), min(h, y0 + rh)
        tol, mx = reg.get('tolerance', tol0), reg.get('max_diff', max0)
        n = bad = 0
        total = 0
        for y in range(max(0, y0), y1):
            row_ign = [(ix, ix + iw) for ix, iy, iw, ih in ignore if iy <= y < iy + ih]
            for x in range(max(0, x0), x1):
                if any(a <= x < b for a, b in row_ign):
                    continue
                i = (y * w + x) * 3
                d = max(abs(shot[i] - ref[i]), abs(shot[i + 1] - ref[i + 1]), abs(shot[i + 2] - ref[i + 2]))
                n += 1
                total += d
                if d > tol:
                    bad += 1
                    mask[y * w + x] = 1
        share = bad / n if n else 0.0
        results.append((reg.get('name', '%d,%d' % (x0, y0)), share, total / n if n else 0.0, share <= mx, mx,
                        (x0, y0, x1, y1)))
    return results, mask


def diff_picture(ref, w, h, mask, results):
    out = bytearray(len(ref))
    for p in range(w * h):
        if mask[p]:
            out[p * 3:p * 3 + 3] = b'\xff\x20\x20'
        else:
            g = (ref[p * 3] + ref[p * 3 + 1] + ref[p * 3 + 2]) // 6
            out[p * 3:p * 3 + 3] = bytes((g, g, g))
    for name, share, mean, ok, mx, (x0, y0, x1, y1) in results:
        col = b'\x30\xe0\x30' if ok else b'\xff\x30\x30'
        for t in range(3):
            for x in range(max(0, x0), min(w, x1)):
                for y in (y0 + t, y1 - 1 - t):
                    if 0 <= y < h:
                        out[(y * w + x) * 3:(y * w + x) * 3 + 3] = col
            for y in range(max(0, y0), min(h, y1)):
                for x in (x0 + t, x1 - 1 - t):
                    if 0 <= x < w:
                        out[(y * w + x) * 3:(y * w + x) * 3 + 3] = col
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('shot')
    ap.add_argument('regions')
    ap.add_argument('--ref')
    ap.add_argument('--diff')
    ap.add_argument('--scale', action='store_true')
    a = ap.parse_args()
    spec = json.load(open(a.regions, encoding='utf-8'))
    ref_path = a.ref or os.path.join(ROOT, spec['ref'])
    w, h, ref = png_read(ref_path)
    sw, sh, shot = png_read(a.shot)
    if (sw, sh) != (w, h):
        if not a.scale:
            sys.exit('size %dx%d differs from the reference %dx%d (--scale resizes the shot)' % (sw, sh, w, h))
        shot = scale(sw, sh, shot, w, h)
    results, mask = compare(shot, ref, w, h, spec)
    failed = 0
    for name, share, mean, ok, mx, _ in results:
        print('%-24s %6.2f %% differ (allowed %.2f %%), mean %.1f  %s' % (name, share * 100, mx * 100, mean,
                                                                          'ok' if ok else 'FAILED'))
        failed += not ok
    diff = a.diff or os.path.splitext(a.shot)[0] + '_diff.png'
    png_write(diff, w, h, diff_picture(ref, w, h, mask, results))
    print('diff:', diff)
    score = sum(r[1] for r in results) / len(results) if results else 0.0
    print('score %.4f (mean share of differing pixels), %s' % (score, 'ok' if not failed else '%d region(s) failed'
                                                                % failed))
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
