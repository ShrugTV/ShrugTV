#!/usr/bin/env python3
"""Unicode tables for src/base/utf.c (ICU regex semantics of the Android app, chat.md 0 and chat-v6).

    python tools/gen_unicode.py            third_party/unicode/* -> src/base/unicode_tables.c (committed)
    python tools/gen_unicode.py --check    exit 1 when src/base/unicode_tables.c is not what the inputs give
    python tools/gen_unicode.py --extract  rewrites third_party/unicode/* from this Python's unicodedata

Inputs (third_party/unicode/, Unicode data, see its README.md):
    CaseFolding.txt  status C, S and F lines in the format of the UCD file of the same name
    props.txt        "XXXX..YYYY ; <set>" ranges of the sets below

Sets (props.txt) and what they stand for in ICU:
    word    \\w without UREGEX_UWORD: [\\p{Alphabetic}\\p{M}\\p{Nd}\\p{Pc}\\u200c\\u200d] (ICU regexst.cpp)
    extend  what ICU's \\b steps over: Grapheme_Extend or general category Cf (RegexMatcher::isWordBoundary)
    alnum   [\\p{L}\\p{N}] (the look-arounds of ChatHighlights.mentions and ChatPrefs.wordsRegex)

--extract derives them from unicodedata, which has no Alphabetic or Grapheme_Extend property: the few code points of
Other_Alphabetic outside the categories L/M/Nl and Other_Grapheme_Extend are listed below. Python stdlib only.
"""
import argparse
import os
import sys
import unicodedata

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DATA = os.path.join(ROOT, 'third_party', 'unicode')
OUT = os.path.join(ROOT, 'src', 'base', 'unicode_tables.c')

# Other_Alphabetic code points that are not L*, M* or Nl (PropList.txt): circled and squared Latin letters (So)
OTHER_ALPHABETIC_SO = [(0x24B6, 0x24E9), (0x1F130, 0x1F149), (0x1F150, 0x1F169), (0x1F170, 0x1F189)]
# Other_Grapheme_Extend (PropList.txt, Unicode 16.0): Grapheme_Extend = Me + Mn + these
OTHER_GRAPHEME_EXTEND = [
    (0x09BE, 0x09BE), (0x09D7, 0x09D7), (0x0B3E, 0x0B3E), (0x0B57, 0x0B57), (0x0BBE, 0x0BBE), (0x0BD7, 0x0BD7),
    (0x0CC0, 0x0CC0), (0x0CC2, 0x0CC2), (0x0CC7, 0x0CC8), (0x0CCA, 0x0CCB), (0x0CD5, 0x0CD6), (0x0D3E, 0x0D3E),
    (0x0D57, 0x0D57), (0x0DCF, 0x0DCF), (0x0DDF, 0x0DDF), (0x1715, 0x1715), (0x1734, 0x1734), (0x1B35, 0x1B35),
    (0x1B3B, 0x1B3B), (0x1B3D, 0x1B3D), (0x1B43, 0x1B44), (0x1BAA, 0x1BAA), (0x1BF2, 0x1BF3), (0x200C, 0x200C),
    (0x302E, 0x302F), (0xA953, 0xA953), (0xA9C0, 0xA9C0), (0xFF9E, 0xFF9F), (0x111C0, 0x111C0), (0x11235, 0x11235),
    (0x1133E, 0x1133E), (0x1134D, 0x1134D), (0x11357, 0x11357), (0x113B8, 0x113B8), (0x113C2, 0x113C2),
    (0x113C5, 0x113C5), (0x113C7, 0x113C9), (0x113CF, 0x113CF), (0x114B0, 0x114B0), (0x114BD, 0x114BD),
    (0x115AF, 0x115AF), (0x116B6, 0x116B6), (0x11930, 0x11930), (0x1193D, 0x1193D), (0x11F41, 0x11F41),
    (0x16FF0, 0x16FF1), (0x1D165, 0x1D166), (0x1D16D, 0x1D172), (0xE0020, 0xE007F)]


def ranges(pred):
    out, start = [], None
    for cp in range(0x110000):
        if pred(cp):
            if start is None:
                start = cp
        elif start is not None:
            out.append((start, cp - 1))
            start = None
    if start is not None:
        out.append((start, 0x10FFFF))
    return out


def in_list(cp, lst):
    return any(lo <= cp <= hi for lo, hi in lst)


def extract():
    cat = [unicodedata.category(chr(cp)) for cp in range(0x110000)]

    def word(cp):
        c = cat[cp]
        return (c[0] in 'LM' or c in ('Nd', 'Pc', 'Nl') or cp in (0x200C, 0x200D)
                or in_list(cp, OTHER_ALPHABETIC_SO))

    def extend(cp):
        return cat[cp] in ('Mn', 'Me', 'Cf') or in_list(cp, OTHER_GRAPHEME_EXTEND)

    def alnum(cp):
        return cat[cp][0] in 'LN'

    os.makedirs(DATA, exist_ok=True)
    with open(os.path.join(DATA, 'props.txt'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('# Property subsets for tools/gen_unicode.py, derived from Unicode %s (CPython %s unicodedata).\n'
                % (unicodedata.unidata_version, sys.version.split()[0]))
        f.write('# word = ICU \\w, extend = Grapheme_Extend + Cf, alnum = L + N. Regenerate: gen_unicode.py --extract\n')
        for name, pred in (('word', word), ('extend', extend), ('alnum', alnum)):
            for lo, hi in ranges(pred):
                f.write('%04X..%04X ; %s\n' % (lo, hi, name) if lo != hi else '%04X ; %s\n' % (lo, name))
    with open(os.path.join(DATA, 'CaseFolding.txt'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('# Case folding (status C, S, F) in the format of the UCD CaseFolding.txt, derived from Unicode %s\n'
                '# (CPython %s: str.casefold() for C/F, str.lower() for the S line of a code point that also has F).\n'
                '# Status T (Turkic) is not used. Regenerate: gen_unicode.py --extract\n'
                % (unicodedata.unidata_version, sys.version.split()[0]))
        for cp in range(0x110000):
            if 0xD800 <= cp <= 0xDFFF:
                continue
            ch = chr(cp)
            full = ch.casefold()
            if full == ch:
                continue
            name = unicodedata.name(ch, '')
            if len(full) == 1:
                f.write('%04X; C; %04X; # %s\n' % (cp, ord(full), name))
                continue
            low = ch.lower()
            if len(low) == 1 and low != ch and low.casefold() == full:
                f.write('%04X; S; %04X; # %s\n' % (cp, ord(low), name))
            f.write('%04X; F; %s; # %s\n' % (cp, ' '.join('%04X' % ord(c) for c in full), name))


def read_inputs():
    sets = {'word': [], 'extend': [], 'alnum': []}
    with open(os.path.join(DATA, 'props.txt'), encoding='utf-8') as f:
        for line in f:
            line = line.split('#')[0].strip()
            if not line:
                continue
            rng, name = [x.strip() for x in line.split(';')]
            lo, _, hi = rng.partition('..')
            sets[name].append((int(lo, 16), int(hi or lo, 16)))
    simple, full = {}, {}
    with open(os.path.join(DATA, 'CaseFolding.txt'), encoding='utf-8') as f:
        for line in f:
            line = line.split('#')[0].strip()
            if not line:
                continue
            code, status, mapping = [x.strip() for x in line.split(';')[:3]]
            cp, to = int(code, 16), [int(x, 16) for x in mapping.split()]
            if status in ('C', 'S'):
                simple[cp] = to[0]
            if status in ('C', 'F'):
                full[cp] = to
    for cp, to in simple.items():
        full.setdefault(cp, [to])
    return sets, simple, full


def render(sets, simple, full):
    out = ['/* Generated by tools/gen_unicode.py from third_party/unicode/ - do not edit, regenerate. */',
           '#include <stdint.h>', '']
    out.append('typedef struct { uint32_t lo, hi; } UniRange;')
    out.append('')
    for name in ('word', 'extend', 'alnum'):
        r = sets[name]
        out.append('const UniRange uni_%s_ranges[] = {' % name)
        for i in range(0, len(r), 6):
            out.append('    ' + ' '.join('{ 0x%04X, 0x%04X },' % x for x in r[i:i + 6]))
        out.append('};')
        out.append('const int uni_%s_count = %d;' % (name, len(r)))
        out.append('')
    keys = sorted(simple)
    out.append('/* simple case folding (C + S): code point, folded */')
    out.append('const uint32_t uni_fold_simple[][2] = {')
    for i in range(0, len(keys), 6):
        out.append('    ' + ' '.join('{ 0x%04X, 0x%04X },' % (k, simple[k]) for k in keys[i:i + 6]))
    out.append('};')
    out.append('const int uni_fold_simple_count = %d;' % len(keys))
    out.append('')
    multi = sorted(k for k in full if len(full[k]) > 1)
    out.append('/* full case folding where it differs from the simple one (F): code point, up to 3 folded */')
    out.append('const uint32_t uni_fold_full[][4] = {')
    for i in range(0, len(multi), 3):
        out.append('    ' + ' '.join('{ 0x%04X, %s },' % (k, ', '.join('0x%04X' % c for c in (full[k] + [0, 0])[:3]))
                                     for k in multi[i:i + 3]))
    out.append('};')
    out.append('const int uni_fold_full_count = %d;' % len(multi))
    return '\n'.join(out) + '\n'


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--extract', action='store_true', help='rewrite third_party/unicode/* from unicodedata')
    ap.add_argument('--check', action='store_true', help='compare instead of writing')
    ap.add_argument('--out', default=OUT)
    a = ap.parse_args()
    if a.extract:
        extract()
    text = render(*read_inputs())
    if a.check:
        with open(a.out, encoding='utf-8') as f:
            same = f.read() == text
        print('unicode_tables.c', 'up to date' if same else 'OUT OF DATE')
        return 0 if same else 1
    with open(a.out, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    print('wrote', a.out)
    return 0


if __name__ == '__main__':
    sys.exit(main())
