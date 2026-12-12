#!/usr/bin/env python3
r"""Builds the bundled fonts of assets/fonts/ from the fonts of an Android TV system image (P04, theme.md 2.2, 2.2a).

  python tools/gen_fonts.py --sysimg <system.img> [--out assets/fonts]
  python tools/gen_fonts.py --src <dir with the extracted font files> [--out assets/fonts]

Not a build step: the outputs are committed, and the build never runs this script. It needs fontTools
(pip install fonttools) and is re-run only when the font set changes.

Inputs: the system image of the Android SDK package "system-images;android-34;android-tv;x86" (the device the
reference screenshots come from). The image is read directly (GPT -> super partition -> "system" ext4), so no
emulator, no mount and no download is needed. Files used, as the Android families of /system/etc/fonts.xml map them:

  sans-serif  Roboto-Regular.ttf (variable, wght 100..900)  -> roboto_<w>.ttf static instances 300..900
  serif       NotoSerif-Regular.ttf, NotoSerif-Bold.ttf      -> noto_serif_regular.ttf, noto_serif_bold.ttf
  monospace   DroidSansMono.ttf (400 only)                    -> droid_sans_mono.ttf
  CJK         NotoSansCJK-Regular.ttc (Regular only, faces JP 0, KR 1, SC 2) -> cjk_{sc,jp,kr}.otf subsets
  Inter       assets/inter_*.ttf (the four files of the Android app's res/font, unchanged) -> inter_*.fm only

Each Latin font gets a .fm file (advances, vertical metrics and the GPOS kerning flattened to classes, see write_fm):
the runtime lays text out from these like Android (unhinted advances + GPOS kerning), which SDL_ttf cannot.

Android has no Bold CJK on this image: bold CJK text is synthesised (fake bold), so only Regular is bundled.
Subsets: SC = GB 2312, JP = JIS X 0208, KR = KS X 1001 (enumerated through Python's codecs), plus kana, CJK
punctuation, full-width forms and every CJK character of the Android string tables (tools/android_ref) and
res_webos, so all UI texts of ja/ko/zh and the language names render in every UI language.
The Latin families are subset to Latin, Latin Extended, Greek, Cyrillic and general punctuation (what Inter covers).
Licences: Noto (SIL OFL 1.1), Roboto and Droid Sans Mono (Apache 2.0); the texts are written next to the fonts.
"""
import argparse
import glob
import io
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)


# ---------------------------------------------------------------- system image reader (GPT, super, ext4)

def super_partition(img, name='system'):
    """Byte offset of a logical partition inside the GPT 'super' partition of an Android emulator image."""
    with open(img, 'rb') as f:
        f.seek(512)
        h = f.read(92)
        if h[:8] != b'EFI PART':
            raise SystemExit('%s: no GPT' % img)
        ent_lba, n_ent, ent_sz = struct.unpack_from('<QII', h, 72)
        sup = None
        f.seek(ent_lba * 512)
        for _ in range(n_ent):
            e = f.read(ent_sz)
            first = struct.unpack_from('<Q', e, 32)[0]
            if first and e[56:128].decode('utf-16le').rstrip('\0') == 'super':
                sup = first * 512
        if sup is None:
            raise SystemExit('%s: no super partition' % img)
        f.seek(sup + 4096)
        g = f.read(4096)
        if struct.unpack_from('<I', g, 0)[0] != 0x616C4467:
            raise SystemExit('super: bad geometry')
        meta_max = struct.unpack_from('<I', g, 40)[0]
        f.seek(sup + 4096 * 3)
        m = f.read(meta_max)
        if struct.unpack_from('<I', m, 0)[0] != 0x414C5030:
            raise SystemExit('super: bad metadata')
        hsz = struct.unpack_from('<I', m, 8)[0]
        off = 4 + 2 + 2 + 4 + 32 + 4 + 32
        p_off, p_n, p_sz = struct.unpack_from('<III', m, off)
        e_off, e_n, e_sz = struct.unpack_from('<III', m, off + 12)
        for i in range(p_n):
            o = hsz + p_off + i * p_sz
            if m[o:o + 36].rstrip(b'\0').decode() != name:
                continue
            first_ext = struct.unpack_from('<I', m, o + 40)[0]
            eo = hsz + e_off + first_ext * e_sz
            nsec, ttype, tdata = struct.unpack_from('<QIQ', m, eo)
            if ttype != 0:
                raise SystemExit('super: %s is not linear' % name)
            return sup + tdata * 512
    raise SystemExit('super: no partition %s' % name)


class Ext4:
    """Read-only ext4 (extent-mapped files, linear directories): enough for /system/fonts and /system/etc."""

    def __init__(self, path, off):
        self.f = open(path, 'rb')
        self.off = off
        sb = self.rd(1024, 1024)
        if struct.unpack_from('<H', sb, 56)[0] != 0xEF53:
            raise SystemExit('no ext4 at %d' % off)
        self.bs = 1024 << struct.unpack_from('<I', sb, 24)[0]
        self.ipg = struct.unpack_from('<I', sb, 40)[0]
        self.isz = struct.unpack_from('<H', sb, 88)[0]
        incompat = struct.unpack_from('<I', sb, 96)[0]
        self.desc = struct.unpack_from('<H', sb, 254)[0] if incompat & 0x80 else 32
        self.first_db = struct.unpack_from('<I', sb, 20)[0]

    def rd(self, o, n):
        self.f.seek(self.off + o)
        return self.f.read(n)

    def inode(self, ino):
        g, i = divmod(ino - 1, self.ipg)
        d = self.rd((self.first_db + 1) * self.bs + g * self.desc, self.desc)
        tbl = struct.unpack_from('<I', d, 8)[0]
        if self.desc >= 64:
            tbl |= struct.unpack_from('<I', d, 0x28)[0] << 32
        return self.rd(tbl * self.bs + i * self.isz, self.isz)

    def extents(self, node):
        magic, n, _, depth = struct.unpack_from('<HHHH', node, 0)
        if magic != 0xF30A:
            raise SystemExit('ext4: bad extent header')
        out = []
        for k in range(n):
            e = node[12 + 12 * k:24 + 12 * k]
            if depth == 0:
                lblk, ln, hi, lo = struct.unpack('<IHHI', e)
                out.append((lblk, ln - 32768 if ln > 32768 else ln, (hi << 32) | lo))
            else:
                _, lo, hi, _ = struct.unpack('<IIHH', e)
                out += self.extents(self.rd(((hi << 32) | lo) * self.bs, self.bs))
        return out

    def data(self, ino):
        nd = self.inode(ino)
        size = struct.unpack_from('<I', nd, 4)[0] | (struct.unpack_from('<I', nd, 108)[0] << 32)
        if not struct.unpack_from('<I', nd, 32)[0] & 0x80000:
            if size <= 60:
                return nd[40:40 + size]
            raise SystemExit('ext4: file without extents')
        buf = bytearray(size)
        for lb, ln, pb in self.extents(nd[40:100]):
            o = lb * self.bs
            if o < size:
                chunk = self.rd(pb * self.bs, ln * self.bs)
                buf[o:o + len(chunk)] = chunk[:size - o]
        return bytes(buf)

    def lookup(self, path):
        ino = 2
        for part in path.strip('/').split('/'):
            d, o, found = self.data(ino), 0, None
            while o < len(d):
                inode, rec, nl, _ = struct.unpack_from('<IHBB', d, o)
                if rec == 0:
                    break
                if inode and d[o + 8:o + 8 + nl].decode('utf-8', 'replace') == part:
                    found = inode
                    break
                o += rec
            if found is None:
                raise SystemExit('ext4: %s not found' % path)
            ino = found
        return ino

    def read(self, path):
        return self.data(self.lookup(path))


def system_files(img, names, folder='/system/fonts'):
    """{name: bytes} of files in the image's system partition."""
    fs = Ext4(img, super_partition(img))
    return {n: fs.read(folder + '/' + n) for n in names}


# ---------------------------------------------------------------- character sets

def charset(codec, lo=0xA1, hi=0xFE):
    """Every character of a two-byte EUC-style codec in the rows lo..hi (cells 0xA1..0xFE)."""
    out = set()
    for a in range(lo, hi + 1):
        for b in range(0xA1, 0xFF):
            try:
                out.update(bytes([a, b]).decode(codec))
            except UnicodeDecodeError:
                pass
    return out


def string_chars(tree):
    """Characters of every Android and webOS string table (all languages)."""
    files = glob.glob(os.path.join(tree, 'tools', 'android_ref', '**', 'values*', '*.xml'), recursive=True)
    files += glob.glob(os.path.join(tree, 'res_webos', '*', '*.xml'))
    out = set()
    for fn in files:
        with open(fn, encoding='utf-8') as f:
            out.update(f.read())
    return out


def is_cjk(c):
    cp = ord(c)
    return (0x1100 <= cp <= 0x11FF or 0x2E80 <= cp <= 0x9FFF or 0xA960 <= cp <= 0xA97F or 0xAC00 <= cp <= 0xD7FF
            or 0xF900 <= cp <= 0xFAFF or 0xFE30 <= cp <= 0xFE4F or 0xFF00 <= cp <= 0xFFEF or 0x20000 <= cp <= 0x3FFFF)


COMMON_CJK = set(chr(c) for r in ((0x3000, 0x303F), (0x3040, 0x30FF), (0x31F0, 0x31FF), (0xFF00, 0xFFEF))
                 for c in range(r[0], r[1] + 1))
LATIN = [(0x20, 0x7E), (0xA0, 0x24F), (0x2B0, 0x2FF), (0x300, 0x36F), (0x370, 0x3FF), (0x400, 0x52F),
         (0x1E00, 0x1EFF), (0x2000, 0x206F), (0x20A0, 0x20CF), (0x2100, 0x214F), (0x2190, 0x21FF), (0x2200, 0x22FF),
         (0x25A0, 0x25FF), (0xFFFD, 0xFFFD)]


# ---------------------------------------------------------------- metrics files (.fm)

FM_CPS = 0x530        # advances and kerning for U+0000..U+052F (Latin, Greek, Cyrillic); others come from SDL_ttf


def kern_pairs(font, cps):
    """{(left cp, right cp): x advance adjustment in font units} of the 'kern' feature (GPOS pair adjustment, first
    subtable that covers a pair wins, as in OpenType) or of a legacy 'kern' table."""
    cmap = font.getBestCmap()
    gl = {}
    for c in cps:
        if c in cmap:
            gl.setdefault(cmap[c], []).append(c)
    out = {}
    if 'GPOS' in font:
        gpos = font['GPOS'].table
        idx = set()
        for fr in gpos.FeatureList.FeatureRecord:
            if fr.FeatureTag == 'kern':
                idx.update(fr.Feature.LookupListIndex)
        for i in sorted(idx):
            lk = gpos.LookupList.Lookup[i]
            for st in lk.SubTable:
                if lk.LookupType == 9:
                    st = st.ExtSubTable
                if getattr(st, 'LookupType', 2) != 2:
                    continue
                if st.Format == 1:
                    for gi, ps in zip(st.Coverage.glyphs, st.PairSet):
                        if gi not in gl:
                            continue
                        for pvr in ps.PairValueRecord:
                            x = getattr(pvr.Value1, 'XAdvance', 0) if pvr.Value1 else 0
                            if pvr.SecondGlyph in gl:
                                out.setdefault((gi, pvr.SecondGlyph), x or 0)
                elif st.Format == 2:
                    cov = set(st.Coverage.glyphs)
                    c1, c2 = st.ClassDef1.classDefs, st.ClassDef2.classDefs
                    for a in set(gl) & cov:
                        row = st.Class1Record[c1.get(a, 0)]
                        for b in gl:
                            if (a, b) in out:
                                continue
                            v = row.Class2Record[c2.get(b, 0)].Value1
                            x = getattr(v, 'XAdvance', 0) if v else 0
                            if x or c2.get(b, 0):
                                out[(a, b)] = x or 0
    elif 'kern' in font:
        for st in font['kern'].kernTables:
            for (a, b), v in st.kernTable.items():
                if a in gl and b in gl:
                    out.setdefault((a, b), v)
    pairs = {}
    for (a, b), v in out.items():
        if v:
            for ca in gl[a]:
                for cb in gl[b]:
                    pairs[(ca, cb)] = v
    return pairs


def write_fm(font, out):
    """Metrics file read by src/gfx/fonts.c (all little endian, font units):
         "SFM1", u16 upem, i16 ascender, i16 descender, i16 line gap (hhea), i16 underline position, i16 underline
         thickness (post), i16 strikeout position, i16 strikeout size (OS/2), u16 n (= FM_CPS),
         u16 advance[n] (0xFFFF = no glyph), u16 left classes, u16 right classes, u8 left[n], u8 right[n],
         i16 kern[left classes * right classes] (class 0 = no kerning).
       Android lays text out with unhinted advances and GPOS kerning; SDL_ttf 2.24 gives only rounded advances and
       legacy 'kern' tables (FT_Get_Kerning), which Inter does not have."""
    cmap = font.getBestCmap()
    hmtx = font['hmtx']
    adv = [hmtx[cmap[c]][0] if c in cmap else 0xFFFF for c in range(FM_CPS)]
    pairs = kern_pairs(font, range(FM_CPS))
    lefts = sorted(set(a for a, _ in pairs))
    rights = sorted(set(b for _, b in pairs))
    rows, lcls = {(0,) * len(rights): 0}, {}
    for a in lefts:
        vec = tuple(pairs.get((a, b), 0) for b in rights)
        lcls[a] = rows.setdefault(vec, len(rows))
    cols, rcls = {(0,) * len(lefts): 0}, {}
    for b in rights:
        vec = tuple(pairs.get((a, b), 0) for a in lefts)
        rcls[b] = cols.setdefault(vec, len(cols))
    if len(rows) > 255 or len(cols) > 255:
        raise SystemExit('%s: %d x %d kerning classes do not fit u8' % (out, len(rows), len(cols)))
    left_rep = {c: a for a, c in sorted(lcls.items(), reverse=True)}
    right_rep = {c: b for b, c in sorted(rcls.items(), reverse=True)}
    matrix = []
    for i in range(len(rows)):
        for j in range(len(cols)):
            matrix.append(pairs.get((left_rep[i], right_rep[j]), 0) if i and j else 0)
    hhea, post, os2 = font['hhea'], font['post'], font['OS/2']
    b = bytearray(b'SFM1')
    b += struct.pack('<HhhhhhhhH', font['head'].unitsPerEm, hhea.ascent, hhea.descent, hhea.lineGap,
                     post.underlinePosition, post.underlineThickness, os2.yStrikeoutPosition, os2.yStrikeoutSize,
                     FM_CPS)
    b += struct.pack('<%dH' % FM_CPS, *adv)
    b += struct.pack('<HH', len(rows), len(cols))
    b += bytes(lcls.get(c, 0) for c in range(FM_CPS)) + bytes(rcls.get(c, 0) for c in range(FM_CPS))
    b += struct.pack('<%dh' % len(matrix), *matrix)
    with open(out, 'wb') as f:
        f.write(b)
    print('%-28s %6d pairs %3d x %3d classes %7d bytes' % (os.path.basename(out), len(pairs), len(rows), len(cols),
                                                         len(b)))


# ---------------------------------------------------------------- subsetting

def subset(data, out, unicodes, font_number=0, instance=None, features=None, fm=True):
    """Subsets (and for a variable font first instantiates) a font; fm: also write its .fm next to it."""
    from fontTools import subset as ftsubset
    from fontTools.ttLib import TTFont
    font = TTFont(io.BytesIO(data), fontNumber=font_number, lazy=False)
    if instance is not None:
        from fontTools.varLib import instancer
        font = instancer.instantiateVariableFont(font, instance, updateFontNames=False)
    if fm:
        write_fm(font, os.path.splitext(out)[0] + '.fm')
    opts = ftsubset.Options()
    # Glyphs are laid out one code point at a time (text.c), so only what the runtime reads is kept: no GSUB closure
    # (for CJK it more than doubled the glyph count); kerning comes from the .fm files.
    opts.layout_features = features or []
    opts.name_IDs = ['*']
    opts.name_languages = ['*']
    opts.notdef_outline = True
    opts.glyph_names = False
    opts.hinting = True
    sub = ftsubset.Subsetter(opts)
    sub.populate(unicodes=sorted(ord(c) for c in unicodes))
    sub.subset(font)
    font.save(out)
    print('%-28s %6d glyphs %8d bytes' % (os.path.basename(out), len(font.getGlyphOrder()), os.path.getsize(out)))


def write_text(path, text):
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)


OFL_HEAD = 'Copyright %s\n\n'


def ofl_text(copyright_line):
    """The SIL OFL 1.1 text (of the committed Noto-OFL.txt) with the font's own copyright line."""
    with open(os.path.join(ROOT, 'assets', 'fonts', 'Noto-OFL.txt'), encoding='utf-8') as f:
        body = f.read().split('\n', 1)[1]
    return copyright_line + '\n' + body


def apache_text():
    try:
        import pip._vendor.packaging as p
        fn = os.path.join(os.path.dirname(p.__file__), 'LICENSE.APACHE')
    except ImportError:
        fn = None
    if not fn or not os.path.exists(fn):
        raise SystemExit('no local copy of the Apache 2.0 text found (pip/_vendor/packaging/LICENSE.APACHE)')
    with open(fn, encoding='utf-8') as f:
        return f.read()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--sysimg', help='system.img of system-images;android-34;android-tv;x86')
    ap.add_argument('--src', help='folder with the extracted font files instead of --sysimg')
    ap.add_argument('--out', default=os.path.join(ROOT, 'assets', 'fonts'))
    a = ap.parse_args()
    names = ['Roboto-Regular.ttf', 'NotoSerif-Regular.ttf', 'NotoSerif-Bold.ttf', 'DroidSansMono.ttf',
             'NotoSansCJK-Regular.ttc']
    if a.sysimg:
        src = system_files(a.sysimg, names)
    elif a.src:
        src = {n: open(os.path.join(a.src, n), 'rb').read() for n in names}
    else:
        ap.error('--sysimg or --src')
    os.makedirs(a.out, exist_ok=True)
    latin = set(chr(c) for lo, hi in LATIN for c in range(lo, hi + 1))
    latin.add('…')

    for w in (300, 400, 500, 600, 700, 800, 900):
        subset(src['Roboto-Regular.ttf'], os.path.join(a.out, 'roboto_%d.ttf' % w), latin,
               instance={'wght': w, 'wdth': 100, 'ital': 0})
    subset(src['NotoSerif-Regular.ttf'], os.path.join(a.out, 'noto_serif_regular.ttf'), latin)
    subset(src['NotoSerif-Bold.ttf'], os.path.join(a.out, 'noto_serif_bold.ttf'), latin)
    subset(src['DroidSansMono.ttf'], os.path.join(a.out, 'droid_sans_mono.ttf'), latin)

    ui = set(c for c in string_chars(ROOT) if is_cjk(c))
    # Symbols rows plus level 1 of each standard: GB 2312 rows 0xB0-0xD7 (3755 hanzi), JIS X 0208 rows 0xB0-0xCF
    # (2965 kanji), KS X 1001 rows 0xB0-0xC8 (2350 hangul syllables, no hanja). Level 2 is rare and doubles the size.
    sets = {'sc': (2, charset('gb2312', 0xA1, 0xA9) | charset('gb2312', 0xB0, 0xD7)),
            'jp': (0, charset('euc_jp', 0xA1, 0xA8) | charset('euc_jp', 0xB0, 0xCF)),
            'kr': (1, charset('euc_kr', 0xA1, 0xAC) | charset('euc_kr', 0xB0, 0xC8))}
    for key, (face, chars) in sets.items():
        want = set(c for c in chars if is_cjk(c)) | COMMON_CJK | ui
        subset(src['NotoSansCJK-Regular.ttc'], os.path.join(a.out, 'cjk_%s.otf' % key), want, font_number=face,
               fm=False)
    from fontTools.ttLib import TTFont
    for w in ('regular', 'semibold', 'bold', 'extrabold'):
        write_fm(TTFont(os.path.join(ROOT, 'assets', 'inter_%s.ttf' % w)), os.path.join(a.out, 'inter_%s.fm' % w))

    write_text(os.path.join(a.out, 'Noto-OFL.txt'),
               ofl_text('Copyright 2012 Google Inc. (Noto Serif); 2014-2021 Adobe (Noto Sans CJK)'))
    write_text(os.path.join(a.out, 'Apache-2.0.txt'),
               'Roboto: Copyright 2011 Google Inc. All Rights Reserved.\n'
               'Droid Sans Mono: Digitized data copyright 2007, Google Corporation.\n'
               'Licensed under the Apache License, Version 2.0:\n\n' + apache_text())


if __name__ == '__main__':
    main()
