#!/usr/bin/env python3
r"""Launcher icons and the webOS start image from the Android app's vectors (docs/arch/ARCHITECTURE.md 5, P05).

  python tools/gen_brand.py [--android <shrugtv checkout>]   writes the three files below
  python tools/gen_brand.py --check                          exit 1 when a committed file differs from a new render

  pkg/icon.png 80 x 80, pkg/largeIcon.png 130 x 130
        the adaptive launcher icon of Android (mipmap-anydpi-v26/ic_launcher.xml): background
        @color/ic_launcher_background #000000, foreground res/drawable/ic_launcher_foreground.xml (108 dp layer), of
        which a launcher shows the inner 72 dp; webOS shows the square unmasked.
  assets/brand/splash.png 1920 x 1080
        the Android start window (res/values/styles_start.xml, res/drawable/splash_logo.xml): #0B0B0E with
        shrugtv_logo at 160 dp = 320 px, centred - the same spot as the in-app splash (theme.md 5.10), so the hand-over
        does not jump. appinfo.json names it as splashBackground (home-40). It sits in assets/ and not in pkg/ because
        build.py copies only appinfo.json, icon.png and largeIcon.png from pkg/ (docs/arch/archive/cr_P05.md 2).
Rasterised with tools/gen_icons.py (same parser and anti-aliasing as the in-app icons); stdlib only.
"""
import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import gen_icons as gi  # noqa: E402

ROOT = os.path.dirname(HERE)
LAUNCHER_BG = (0x00, 0x00, 0x00)     # values/colors_shrugtv.xml ic_launcher_background
START_BG = (0x0B, 0x0B, 0x0E)        # values/styles_start.xml shrug_start_background #FF0B0B0E
LOGO_PX = 320                        # splash_logo.xml 160 dp


def over(rgba, w, h, bg):
    """RGB bytes of straight-alpha RGBA over an opaque colour."""
    out = bytearray(w * h * 3)
    for i in range(w * h):
        a = rgba[i * 4 + 3] / 255
        for c in range(3):
            out[i * 3 + c] = int(rgba[i * 4 + c] * a + bg[c] * (1 - a) + 0.5)
    return bytes(out)


def launcher(src, size):
    doc = gi.vector_from_xml(src.read(gi.DRAWABLE + '/ic_launcher_foreground.xml'))
    s = size / 72.0                      # the visible 72 dp of the 108 dp layer fill the square
    rgba = gi.render(doc, size, box=(-18 * s, -18 * s, 108 * s, 108 * s))
    return over(rgba, size, size, LAUNCHER_BG)


def splash(src):
    doc = gi.vector_from_xml(src.read(gi.DRAWABLE + '/shrugtv_logo.xml'))
    logo = gi.render(doc, LOGO_PX)
    W, H = 1920, 1080
    ox, oy = (W - LOGO_PX) // 2, (H - LOGO_PX) // 2
    buf = bytearray(bytes(START_BG) * (W * H))
    for y in range(LOGO_PX):
        for x in range(LOGO_PX):
            i = (y * LOGO_PX + x) * 4
            a = logo[i + 3] / 255
            if a <= 0:
                continue
            o = ((oy + y) * W + ox + x) * 3
            for c in range(3):
                buf[o + c] = int(logo[i + c] * a + START_BG[c] * (1 - a) + 0.5)
    return W, H, bytes(buf)


def outputs(tree, android):
    src = gi.Source(tree, android)
    yield 'pkg/icon.png', 80, 80, launcher(src, 80)
    yield 'pkg/largeIcon.png', 130, 130, launcher(src, 130)
    yield ('assets/brand/splash.png',) + splash(src)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--tree', default=ROOT)
    ap.add_argument('--check', action='store_true')
    ap.add_argument('--android', help='a checkout to read files from that tools/android_ref/ lacks')
    a = ap.parse_args()
    tree = os.path.abspath(a.tree)
    bad = 0
    for rel, w, h, rgb in outputs(tree, a.android):
        path = os.path.join(tree, *rel.split('/'))
        rgba = b''.join(rgb[i:i + 3] + b'\xff' for i in range(0, len(rgb), 3))
        if a.check:
            ok = os.path.exists(path)
            if ok:
                with open(path, 'rb') as f:
                    ok = gi.png_decode(f.read()) == (w, h, rgba)
            if not ok:
                print('differs or missing: ' + rel)
                bad += 1
            continue
        os.makedirs(os.path.dirname(path), exist_ok=True)
        data = gi.png_encode(w, h, rgb, 3)
        if not os.path.exists(path) or open(path, 'rb').read() != data:
            with open(path, 'wb') as f:
                f.write(data)
        print('gen_brand: %s %dx%d' % (rel, w, h))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
