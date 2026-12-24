#!/usr/bin/env python3
r"""Generates the preference schema of the port from the pinned Android inputs (docs/arch/ARCHITECTURE.md 5, P02).

  python tools/gen_prefs.py --tree <tree> --out <gen dir>      what gen_all.py runs before every build
  python tools/gen_prefs.py --tree . --report                  counts per type and flag, no files written

Inputs (tools/android_ref/, pinned in tools/android_ref.txt):
  app/src/main/java/com/shrug/shrugtv/prefs/Prefs.kt   key, stored class and default of every setting; FROM_XML order
  app/src/main/res/xml/settings.xml                    widget type, entryValues array, min/max/step, page nesting
Outputs (the file names and tables of gen_bootstrap.py, appended to):
  prefs_ids.h         enum { PREF_<key>... PREF__N } + PREF__FROM_XML_N, PREF__ANDROID_N, PREFS_EDITION
  prefs_schema.h      extern const PrefDef gen_prefs[PREF__N]
  prefs_schema_gen.c  the table: key, PrefType, default as stored text, A_<entryValues> (strings_ids.h), min/max/step,
                      PF_* flags

Checks (the run fails, like Android's PrefsDefaultsTest): every value entry of settings.xml has a Prefs.kt descriptor
in FROM_XML and the other way round, defaults are equal, widget and stored class fit together, no key twice.

The rules that live in Kotlin files outside the pinned inputs are copied here with their source (keep them in step
when tools/android_ref.txt is bumped; docs/arch/archive/cr_P02.md 1 asks to pin those files so this can read them):
  ADVANCED_KEYS  ui/tv/settings/SettingsModel.kt:53-59        -> PF_ADVANCED (also every key below such a page)
  SECRET_KEYS    ui/tv/settings/SettingsModel.kt:113          -> PF_SECRET, PF_NOBACKUP, PF_KEEP
  inBackup       companion/SettingsApi.kt:43-45                -> PF_NOBACKUP (prefixes pref_mqtt_, pref_companion_)
  guarded        companion/SettingsApi.kt:54-56                -> PF_GUARDED
  KEEP           ui/tv/settings/PageChanges.kt:9               -> PF_KEEP (secrets + pref_app_language)
  hiddenPages / hiddenKeys  ui/tv/settings/SettingsModel.kt:118-122 -> PF_EDITION (hidden by this build's edition)
  state keys     docs/parity/data.md 3.3                       -> code-only entries after Prefs.kt's
Stdlib only.
"""
import argparse
import os
import re
import sys
import xml.etree.ElementTree as ET

# ---- the edition (res_webos/edition.txt): homelab is the private build, oss the public one (tools/publish.py) ----
with open(os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'res_webos', 'edition.txt'),
          encoding='utf-8') as _f:
    EDITION = _f.read().strip()
NO_UPDATES = {'pref_update_check', 'pref_update_check_now', 'pref_update_install'}   # the private edition never asks
EDITIONS = {
    # hiddenPages (PROXY_PAGE = false hides the proxy page) and hiddenKeys (UPDATE_CHECK = false hides the update
    # entries); the public edition has the update check (src/services/update.c) but no in-app install
    'homelab': {'pages': set(), 'keys': NO_UPDATES},
    'oss': {'pages': {'pref_ProxyServer'}, 'keys': {'pref_update_install'}},
}

ADVANCED_KEYS = {
    'pref_splash_min_ms', 'pref_theme_focus_scale', 'pref_theme_border', 'pref_theme_hero_dim',
    'pref_chat_reply_chars', 'pref_chat_merge_repeats', 'pref_chat_zero_width', 'pref_chat_7tv_paints',
    'pref_chat_7tv_badges', 'pref_chat_7tv_personal',
    'pref_player_replay_seconds', 'pref_player_rest_after', 'pref_player_self_heal', 'pref_clock_date_format',
    'prefs_autorefresh_minutes', 'pref_stream_preview_quality', 'pref_mqtt_advanced', 'pref_mqtt_interval',
    'pref_companion_log', 'prefs_notification_font_size', 'pref_notification_animation',
    # the single colours and the charts of the statistics page
    'pref_theme_background', 'pref_theme_surface', 'pref_theme_text', 'pref_theme_text_muted', 'pref_theme_live',
    'pref_theme_focus', 'pref_stats_show_tiles', 'pref_stats_show_activity', 'pref_stats_show_hours',
    'pref_stats_show_channels', 'pref_stats_show_categories', 'pref_stats_show_live', 'pref_stats_show_clips',
    'pref_stats_top_count', 'pref_stats_rank_by', 'pref_stats_activity_style', 'pref_stats_highlight_busiest',
    'pref_stats_hours_style', 'pref_stats_live_style',
}
SECRET_KEYS = {'pref_mqtt_password'}
# + pref_win_: the Windows app's own device state and look (volume, interface size), never exported or imported
NO_BACKUP_PREFIXES = ('pref_mqtt_', 'pref_companion_', 'pref_win_')
GUARDED_PREFIXES = ('pref_companion_',)
GUARDED_KEYS = {'pref_update_install', 'pref_mqtt_url', 'pref_mqtt_user', 'pref_mqtt_password', 'pref_mqtt_commands'}
KEEP_KEYS = SECRET_KEYS | {'pref_app_language'}

# State in the default SharedPreferences that is no settings entry (data.md 3.3), key -> (type, default, source).
# Unset means "not stored" for all of them; readers that care ask pref_is_set().
STATE_KEYS = [
    ('pref_live_stream_history_channel_ids', 'PT_STRING', '', 'apihelpers/LiveStreamHistory.kt:23-41'),
    ('pref_row_order', 'PT_STRING', '', 'ui/tv/home/HomeRowOrder.kt:9-46'),
    ('pref_custom_skins', 'PT_JSON', '', 'ui/tv/theme/ThemeSettings.kt:35, CustomSkins.kt:52-66'),
    ('pref_start_last_login', 'PT_STRING', '', 'startup/StartResume.kt:18-35'),
    ('watch_stats_card_month', 'PT_STRING', '', 'ui/tv/home/HomeActivity.kt:180-187'),
    ('prefs_chat_delay_auto_migrated', 'PT_BOOL', 'false', 'chat/ChatPrefs.kt:137-143'),
]
# Keys only the webOS port has (settings-24: pref_prefetch kept, shown under Advanced by P14 - an assumption, Android
# has no such key). Not part of the Android count.
WEBOS_KEYS = [
    ('pref_prefetch', 'PT_BOOL', 'true', 'webOS 0.6.x: prepare streams ahead (src/play/playstart.c)'),
    # the Windows app's volume (src/play/volume.c): device state, never exported or imported
    ('pref_win_volume', 'PT_INT', '100', 'Windows app: the listener\'s volume 0..100 (src/play/volume.c)'),
    ('pref_win_muted', 'PT_BOOL', 'false', 'Windows app: muted (src/play/volume.c)'),
    # the switch in the player's bar, there only while a stream carries captions
    ('pref_captions', 'PT_BOOL', 'false', 'player: a stream\'s captions are shown (src/play/captions.c)'),
    # the last searches, one per line: this device's history, never exported or imported
    ('pref_search_recent', 'PT_STRING', '', 'search page: the last searches (src/screens/search/suggest.c)'),
    # multiview's arrangement as last chosen with the bar button
    ('pref_multiview_large_small', 'PT_BOOL', 'false', 'multiview: one large and one small picture (pl_multi.c)'),
]
WEBOS_FLAGS = {'pref_prefetch': ['PF_ADVANCED'], 'pref_win_volume': ['PF_NOBACKUP'], 'pref_win_muted': ['PF_NOBACKUP'],
               'pref_search_recent': ['PF_NOBACKUP']}

CLASS_TYPE = {'BoolPref': 'PT_BOOL', 'StringPref': 'PT_STRING', 'IntListPref': 'PT_INTLIST', 'IntPref': 'PT_INT_TEXT'}
# widget of settings.xml -> stored classes it may have in Prefs.kt
WIDGET_CLASSES = {
    'SwitchPreference': {'BoolPref'}, 'CheckBoxPreference': {'BoolPref'},
    'ListPreference': {'StringPref', 'IntListPref'}, 'EditTextPreference': {'StringPref'},
    'SeekBarPreference': {'IntPref'}, 'ColorPreference': {'StringPref'}, 'SkinPreference': {'StringPref'},
}
NS = '{http://schemas.android.com/apk/res/android}'
HEAD = '/* Generated by tools/gen_prefs.py from tools/android_ref/ - do not edit, never committed. */\n'


def fail(msg):
    sys.exit('gen_prefs: ' + msg)


def ident(name):
    return re.sub(r'[^A-Za-z0-9_]', '_', name)


def c_str(s):
    out = []
    for ch in s.encode('utf-8'):
        if ch == 0x5C:
            out.append('\\\\')
        elif ch == 0x22:
            out.append('\\"')
        elif ch < 0x20 or ch >= 0x7F:
            out.append('\\%03o' % ch)
        else:
            out.append(chr(ch))
    return '"' + ''.join(out) + '"'


def write(out, name, text):
    path = os.path.join(out, name)
    if os.path.exists(path) and open(path, encoding='utf-8').read() == text:
        return
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)


# ---- Prefs.kt ----

def kt_default(cls, raw):
    raw = raw.strip()
    if cls in ('StringPref',):
        if not (raw.startswith('"') and raw.endswith('"')):
            fail('string default %s is not a literal' % raw)
        return raw[1:-1]
    if cls == 'BoolPref':
        if raw not in ('true', 'false'):
            fail('boolean default %s' % raw)
        return raw
    if not re.fullmatch(r'-?\d+', raw):
        fail('number default %s' % raw)
    return str(int(raw))


def kt_list(text, name):
    m = re.search(r'val\s+%s\s*:\s*List<Pref<\*>>\s*=\s*listOf\(([^)]*)\)' % name, text)
    if not m:
        fail('no %s list in Prefs.kt' % name)
    return [v.strip() for v in m.group(1).split(',') if v.strip()]


def read_prefs_kt(path):
    text = open(path, encoding='utf-8').read()
    vals = {}
    for v, cls, key, default in re.findall(r'val\s+(\w+)\s*=\s*(\w+Pref)\(\s*"([^"]+)"\s*,\s*([^)]*?)\s*\)', text):
        if cls not in CLASS_TYPE:
            fail('unknown preference class %s (%s)' % (cls, key))
        if v in vals:
            fail('descriptor %s twice' % v)
        vals[v] = (key, cls, kt_default(cls, default))
    from_xml, code_only = kt_list(text, 'FROM_XML'), kt_list(text, 'CODE_ONLY')
    for v in from_xml + code_only:
        if v not in vals:
            fail('%s names %s, which is not a descriptor' % ('FROM_XML/CODE_ONLY', v))
    unlisted = set(vals) - set(from_xml) - set(code_only)
    if unlisted:
        fail('descriptors in neither FROM_XML nor CODE_ONLY: %s' % ', '.join(sorted(unlisted)))
    return [vals[v] for v in from_xml], [vals[v] for v in code_only]


# ---- settings.xml ----

def read_strings(ref):
    """Untranslated string values of values/ (main, then the edition's overlay), for @string/ defaults."""
    res = {}
    for d in (os.path.join(ref, 'main', 'res', 'values'), os.path.join(ref, EDITION, 'res', 'values')):
        if not os.path.isdir(d):
            continue
        for n in sorted(os.listdir(d)):
            if n.endswith('.xml'):
                for el in ET.parse(os.path.join(d, n)).getroot():
                    if el.tag == 'string' and el.get('name'):
                        res[el.get('name')] = ''.join(el.itertext())
    return res


def read_settings_xml(path, strings):
    """[(key, widget, default, entry_values_array, min, max, step, page_keys)] of every value entry, in file order;
    an @string/ default is resolved (Android stores the resource's text)."""
    root = ET.parse(path).getroot()
    out = []

    def walk(el, pages):
        for ch in el:
            tag = ch.tag.rsplit('.', 1)[-1]
            key = ch.get(NS + 'key')
            if tag == 'PreferenceScreen':
                walk(ch, pages + [key])
                continue
            if tag == 'PreferenceCategory':
                walk(ch, pages)
                continue
            if tag in WIDGET_CLASSES and key:
                ev = ch.get(NS + 'entryValues')
                arr = ev[len('@array/'):] if ev and ev.startswith('@array/') else None
                if tag == 'ListPreference' and not arr:
                    fail('%s: ListPreference without @array entryValues' % key)
                num = lambda a, d=0: int(ch.get(NS + a, d))
                default = ch.get(NS + 'defaultValue')
                if default is not None and default.startswith('@string/'):
                    if default[8:] not in strings:
                        fail('%s: default %s not in values/' % (key, default))
                    s = strings[default[8:]]
                    if re.search(r'[\\"\'@?]', s):
                        fail('%s: default %s needs Android string decoding' % (key, default))
                    default = s
                out.append((key, tag, default, arr, num('min'), num('max'), num('stepSize'),
                            [p for p in pages if p]))
            elif tag in WIDGET_CLASSES:
                fail('a %s without key' % tag)
    walk(root, [])
    return out


# ---- the schema ----

def build(tree, report_order=False):
    ref = os.path.join(tree, 'tools', 'android_ref', 'app', 'src', 'main')
    kt = os.path.join(ref, 'java', 'com', 'shrug', 'shrugtv', 'prefs', 'Prefs.kt')
    sx = os.path.join(ref, 'res', 'xml', 'settings.xml')
    for p in (kt, sx):
        if not os.path.exists(p):
            fail('missing input %s' % os.path.relpath(p, tree))
    from_xml, code_only = read_prefs_kt(kt)
    xml = read_settings_xml(sx, read_strings(os.path.join(tree, 'tools', 'android_ref', 'app', 'src')))
    if EDITION not in EDITIONS:
        fail('unknown edition %s' % EDITION)
    ed = EDITIONS[EDITION]

    by_key = {e[0]: e for e in xml}
    if len(by_key) != len(xml):
        fail('a key twice in settings.xml')
    kt_keys = [k for k, _, _ in from_xml]
    if len(set(kt_keys)) != len(kt_keys):
        fail('a key twice in FROM_XML')
    missing_kt = [k for k in by_key if k not in kt_keys]
    missing_xml = [k for k in kt_keys if k not in by_key]
    if missing_kt or missing_xml:
        fail('settings.xml and FROM_XML differ: only in the XML %s, only in Prefs.kt %s' % (missing_kt, missing_xml))
    if [e[0] for e in xml] != kt_keys and report_order:
        i = next(i for i, (a, b) in enumerate(zip([e[0] for e in xml], kt_keys)) if a != b)
        print('gen_prefs: note: FROM_XML order differs from settings.xml from %s / %s on (the schema follows Prefs.kt)'
              % (xml[i][0], kt_keys[i]), file=sys.stderr)

    rows = []
    for key, cls, default in from_xml:
        _, widget, xdef, arr, mn, mx, step, pages = by_key[key]
        if cls not in WIDGET_CLASSES[widget]:
            fail('%s: %s in settings.xml but %s in Prefs.kt' % (key, widget, cls))
        if xdef != default:
            fail('%s: default %r in settings.xml, %r in Prefs.kt' % (key, xdef, default))
        t = {'ColorPreference': 'PT_COLOR', 'SkinPreference': 'PT_SKIN'}.get(widget, CLASS_TYPE[cls])
        flags = []
        if any(key.startswith(p) for p in NO_BACKUP_PREFIXES) or key in SECRET_KEYS:
            flags.append('PF_NOBACKUP')
        if any(key.startswith(p) for p in GUARDED_PREFIXES) or key in GUARDED_KEYS:
            flags.append('PF_GUARDED')
        if key in SECRET_KEYS:
            flags.append('PF_SECRET')
        if key in ADVANCED_KEYS or any(p in ADVANCED_KEYS for p in pages):
            flags.append('PF_ADVANCED')
        if key in KEEP_KEYS:
            flags.append('PF_KEEP')
        if key in ed['keys'] or any(p in ed['pages'] for p in pages):
            flags.append('PF_EDITION')
        rows.append((key, t, default, arr, mn, mx, step, flags, 'settings.xml'))
    for key, cls, default in code_only:
        if key in by_key:
            fail('%s is CODE_ONLY but in settings.xml' % key)
        rows.append((key, CLASS_TYPE[cls], default, None, 0, 0, 0, ['PF_CODE_ONLY'], 'Prefs.kt CODE_ONLY'))
    android_n = len(rows)
    for key, t, default, src in STATE_KEYS + WEBOS_KEYS:
        rows.append((key, t, default, None, 0, 0, 0, ['PF_CODE_ONLY'] + WEBOS_FLAGS.get(key, []), src))
    seen, cnames = set(), {}
    for r in rows:
        if r[0] in seen:
            fail('key %s twice in the schema' % r[0])
        seen.add(r[0])
        c = ident(r[0])
        if c in cnames:
            fail('keys %s and %s give the same C name' % (cnames[c], r[0]))
        cnames[c] = r[0]
    return rows, len(from_xml), android_n


def emit(rows, from_xml_n, android_n, out):
    os.makedirs(out, exist_ok=True)
    ids = [HEAD, '#ifndef SHRUG_PREFS_IDS_H\n#define SHRUG_PREFS_IDS_H\n\n',
           '/* Prefs.kt FROM_XML (settings.xml order), Prefs.kt CODE_ONLY, state keys of data.md 3.3, webOS-only keys */\n',
           'enum {\n']
    ids += ['    PREF_%s,\n' % ident(r[0]) for r in rows]
    ids.append('    PREF__N\n};\n\n')
    ids.append('#define PREF__FROM_XML_N %d   /* value entries of settings.xml = Prefs.FROM_XML */\n' % from_xml_n)
    ids.append('#define PREF__ANDROID_N %d    /* Prefs.ALL = FROM_XML + CODE_ONLY */\n' % android_n)
    ids.append('#define PREFS_EDITION "%s"   /* res_webos/edition.txt */\n' % EDITION)
    ids.append('#define PREFS_EDITION_HOMELAB %d\n' % (EDITION == 'homelab'))
    ids.append('\n#endif\n')
    write(out, 'prefs_ids.h', ''.join(ids))
    write(out, 'prefs_schema.h', HEAD + '#ifndef SHRUG_PREFS_SCHEMA_H\n#define SHRUG_PREFS_SCHEMA_H\n'
          '#include "prefs.h"\n#include "prefs_ids.h"\n\nextern const PrefDef gen_prefs[PREF__N];\n\n#endif\n')
    c = ['/* NEEDS-CONTRACT: prefs.h */\n', HEAD, '#include "prefs_schema.h"\n#include "strings_ids.h"\n'
         '#include <stddef.h>\n\n', 'const PrefDef gen_prefs[PREF__N] = {\n']
    for key, t, default, arr, mn, mx, step, flags, _ in rows:
        c.append('    { %s, %s, %s, %s, %d, %d, %d, %s },\n' % (
            c_str(key), t, c_str(default), 'A_' + ident(arr) if arr else '-1', mn, mx, step,
            ' | '.join(flags) if flags else '0'))
    c.append('};\n')
    write(out, 'prefs_schema_gen.c', ''.join(c))


def report(rows, from_xml_n, android_n):
    print('edition %s: %d keys (%d from settings.xml, %d Android, %d state/webOS)' %
          (EDITION, len(rows), from_xml_n, android_n, len(rows) - android_n))
    types, flags = {}, {}
    for r in rows:
        types[r[1]] = types.get(r[1], 0) + 1
        for f in r[7]:
            flags.setdefault(f, []).append(r[0])
    print('types: ' + ', '.join('%s %d' % kv for kv in sorted(types.items())))
    for f, keys in sorted(flags.items()):
        print('%-13s %3d  %s' % (f, len(keys), ' '.join(keys) if len(keys) <= 8 else ''))
    exported = [r[0] for r in rows[:from_xml_n] if not ({'PF_NOBACKUP', 'PF_EDITION'} & set(r[7]))]
    print('in a settings export of this edition: %d keys' % len(exported))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--tree', required=True)
    ap.add_argument('--out')
    ap.add_argument('--report', action='store_true')
    a = ap.parse_args()
    rows, from_xml_n, android_n = build(os.path.abspath(a.tree), a.report)
    if a.report:
        report(rows, from_xml_n, android_n)
    if a.out:
        emit(rows, from_xml_n, android_n, a.out)
        print('gen_prefs: %d keys (%d Android, edition %s)' % (len(rows), android_n, EDITION))
    elif not a.report:
        ap.error('--out or --report')


if __name__ == '__main__':
    main()
