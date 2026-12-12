# Unicode data subsets

Inputs of `tools/gen_unicode.py`, which turns them into `src/base/unicode_tables.c` (committed).

| File | Content |
|---|---|
| `CaseFolding.txt` | case folding lines with status C, S and F in the format of the UCD file of the same name (no T) |
| `props.txt` | ranges of three sets: `word` (ICU `\w`), `extend` (Grapheme_Extend + Cf, what ICU's `\b` steps over), `alnum` (`\p{L}` + `\p{N}`) |

Both are **derived** from Unicode 16.0 as shipped in CPython 3.14's `unicodedata`, by `python tools/gen_unicode.py
--extract` (the few Other_Alphabetic and Other_Grapheme_Extend code points that `unicodedata` cannot give are listed in
the script). They were compared with node's ICU for every assigned code point: no difference
(`tests/fixtures/P06/gen/uni_check.mjs`).

The data is Unicode data and falls under the Unicode License v3 (https://www.unicode.org/license.txt).
