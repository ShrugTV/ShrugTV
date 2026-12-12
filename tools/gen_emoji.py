#!/usr/bin/env python3
r"""Builds the Noto Color Emoji atlases of assets/emoji/ (P04, theme.md 2.2a, ARCHITECTURE.md 5).

  python tools/gen_emoji.py --sysimg <system.img> [--out assets/emoji]
  python tools/gen_emoji.py --src <dir with NotoColorEmojiLegacy.ttf and NotoColorEmojiFlags.ttf> [--out ...]

Not a build step: the atlases are committed and the build never runs this script. Needs fontTools and Pillow.

Input: the emoji fonts of the Android TV system image (system-images;android-34;android-tv;x86, read like
tools/gen_fonts.py does). Android 14 draws emoji from NotoColorEmoji.ttf (COLRv1 vectors) and NotoColorEmojiFlags.ttf;
the same release (noto-emoji 2.038, 2022-09-06) ships as bitmap font NotoColorEmojiLegacy.ttf (CBDT, PNG at 109 ppem),
which is what this script reads, so the pictures are the ones Android shows. Flags missing there come from
NotoColorEmojiFlags.ttf.

Output:
  emoji_<n>.png   512 x 512 atlases, glyphs in code point order (so related emoji share an atlas), each glyph scaled
                  to CELL_H (40) px height with 1 px transparent padding, stored as 256-colour PNG with alpha (a fifth of
                  the RGBA size: 12 MB at 48 px RGBA was too much for the IPK and the repo)
  index.txt       one line per sequence: hex code points joined by '-' (U+FE0F removed), atlas number, x, y, w, h in
                  the atlas, and the glyph metrics at 109 ppem: advance, bearing x, bearing y, bitmap w, bitmap h
                  First line: "#emoji <version> ppem 109 cell <CELL_H>"
  LICENSE.txt     SIL OFL 1.1
"""
import argparse
import io
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import gen_fonts  # noqa: E402  (system image reader and licence text)

ATLAS = 512
CELL_H = 40
PAD = 1
FE0F = 0xFE0F


def sequences(font):
    """{tuple of code points (without FE0F): glyph name} from cmap and the GSUB ligatures."""
    cmap = font.getBestCmap()
    rev = {}
    for cp, g in cmap.items():
        rev.setdefault(g, cp)
    out = {}
    for cp, g in cmap.items():
        if cp != FE0F:
            out[(cp,)] = g
    if 'GSUB' in font:
        gsub = font['GSUB'].table
        for lk in gsub.LookupList.Lookup:
            for st in lk.SubTable:
                if lk.LookupType == 7:
                    st = st.ExtSubTable
                if getattr(st, 'LookupType', lk.LookupType) != 4:
                    continue
                for first, ligs in st.ligatures.items():
                    for lig in ligs:
                        names = [first] + list(lig.Component)
                        if any(n not in rev for n in names):
                            continue
                        seq = tuple(rev[n] for n in names if rev[n] != FE0F)
                        out.setdefault(seq, lig.LigGlyph)
    return out


def glyph_png(font, name):
    """(PNG bytes, metrics) of a CBDT glyph or None."""
    for strike in font['CBDT'].strikeData:
        if name in strike:
            g = strike[name]
            g.decompile() if hasattr(g, 'decompile') and not hasattr(g, 'imageData') else None
            m = g.metrics
            return g.imageData, m
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--sysimg')
    ap.add_argument('--src')
    ap.add_argument('--out', default=os.path.join(gen_fonts.ROOT, 'assets', 'emoji'))
    a = ap.parse_args()
    from fontTools.ttLib import TTFont
    from PIL import Image
    names = ['NotoColorEmojiLegacy.ttf', 'NotoColorEmojiFlags.ttf']
    if a.sysimg:
        src = gen_fonts.system_files(a.sysimg, names)
    elif a.src:
        src = {n: open(os.path.join(a.src, n), 'rb').read() for n in names}
    else:
        ap.error('--sysimg or --src')
    fonts = [TTFont(io.BytesIO(src[n])) for n in names]
    version = fonts[0]['name'].getDebugName(5) or '?'
    ppem = fonts[0]['CBLC'].strikes[0].bitmapSizeTable.ppemY
    if ppem != 109:
        raise SystemExit('unexpected ppem %d' % ppem)

    glyphs = {}
    for font in fonts:
        for seq, g in sequences(font).items():
            if seq in glyphs:
                continue
            hit = glyph_png(font, g)
            if hit is None:
                continue
            png, m = hit
            adv = font['hmtx'][g][0] * ppem / font['head'].unitsPerEm
            glyphs[seq] = (png, m, adv)
    # Plain digits, '#', '*' and the like stay text unless a keycap or FE0F follows: the runtime decides; they are kept.
    order = sorted(glyphs)
    os.makedirs(a.out, exist_ok=True)
    for old in os.listdir(a.out):
        if old.startswith('emoji_') and old.endswith('.png'):
            os.remove(os.path.join(a.out, old))

    lines = ['#emoji %s ppem %d cell %d' % (version.replace(' ', '_'), ppem, CELL_H)]
    atlas, n_atlas, x, y, total = None, 0, 0, 0, 0
    seen = {}

    def flush():
        if atlas is not None:
            fn = os.path.join(a.out, 'emoji_%d.png' % n_atlas)
            # 256 colours with alpha, dithered: a fifth of the RGBA size; the banding is not visible at 1x
            atlas.quantize(256, method=Image.Quantize.FASTOCTREE, dither=Image.Dither.FLOYDSTEINBERG).save(
                fn, optimize=True)
            return os.path.getsize(fn)
        return 0

    for seq in order:
        png, m, adv = glyphs[seq]
        key = hash(png)
        if key in seen:                      # same picture under another sequence (e.g. with/without FE0F variants)
            lines.append('%s %s' % ('-'.join('%X' % c for c in seq), seen[key]))
            continue
        img = Image.open(io.BytesIO(png)).convert('RGBA')
        w = max(1, round(img.width * CELL_H / img.height))
        img = img.resize((w, CELL_H), Image.LANCZOS)
        cw, ch = w + 2 * PAD, CELL_H + 2 * PAD
        if atlas is None or x + cw > ATLAS:
            x, y = 0, (y + ch if atlas is not None else 0)
        if atlas is None or y + ch > ATLAS:
            total += flush()
            if atlas is not None:
                n_atlas += 1
            atlas, x, y = Image.new('RGBA', (ATLAS, ATLAS), (0, 0, 0, 0)), 0, 0
        atlas.paste(img, (x + PAD, y + PAD))
        rest = '%d %d %d %d %d %.2f %d %d %d %d' % (n_atlas, x + PAD, y + PAD, w, CELL_H, adv, m.BearingX,
                                                    m.BearingY, m.width, m.height)
        seen[key] = rest
        lines.append('%s %s' % ('-'.join('%X' % c for c in seq), rest))
        x += cw
    total += flush()
    with open(os.path.join(a.out, 'index.txt'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lines) + '\n')
    gen_fonts.write_text(os.path.join(a.out, 'LICENSE.txt'),
                         gen_fonts.ofl_text('Copyright 2013-2022 Google Inc. (Noto Color Emoji)'))
    print('%d sequences, %d atlases, %d bytes of PNG' % (len(lines) - 1, n_atlas + 1, total))


if __name__ == '__main__':
    main()
