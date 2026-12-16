#!/usr/bin/env python3
r"""Runs the code generators of a build tree, and pins their Android inputs (docs/arch/ARCHITECTURE.md 5).

tools/android_ref/ is this repository's own source since the Kotlin app is frozen (2026-12-12): new strings, settings
and drawables go straight into it. --bump would overwrite such changes.

  python tools/gen_all.py --tree <tree> --out <gen dir> [--target pc|tv] [--sources <list file>]
        what build.py runs before every compile: for strings, prefs, icons and settings the real generator
        (tools/gen_<group>.py of the tree) when it exists, else tools/gen_bootstrap.py for that group; then every
        other tools/gen_*.py that declares BUILD_STEP = True; then tools/gen_registry.py (always, it is cheap).
        Results are cached per group by a hash of the generator and its inputs.
  python tools/gen_all.py --bump <commit> --android <shrugtv checkout>
        copies the files named in tools/android_ref.txt from that shrugtv commit into tools/android_ref/ (git show,
        byte for byte), removes copies no longer named, pins the commit and prints what changed (strings, prefs,
        settings keys, drawables, other files).
  python tools/gen_all.py --check [--android <shrugtv checkout>]
        exit 1 when tools/android_ref/ does not match android_ref.txt (and, when the checkout is there, the commit).

Interface of a real generator (P01 gen_strings, P02 gen_prefs, P05 gen_icons, P14 gen_settings, ...):
    python tools/gen_<x>.py --tree <tree> --out <gen dir>
reads <tree>/tools/android_ref/ and <tree>/res_webos/, writes into <gen dir>, exits non-zero on an error. Generated .c
files start with "/* NEEDS-CONTRACT: <header> */" when they need a frozen header: build.py compiles them only once
that header (with its CONTRACT banner) is in the tree. Stdlib Python only.
"""
import argparse
import hashlib
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
GROUPS = ('strings', 'prefs', 'icons', 'settings')
SKIP = {'gen_all.py', 'gen_bootstrap.py', 'gen_registry.py'} | {'gen_%s.py' % g for g in GROUPS}


def glob_re(pattern):
    """'*' stays inside one path segment, '**' crosses them."""
    out, i = '', 0
    while i < len(pattern):
        if pattern.startswith('**/', i):
            out += '(?:.*/)?'
            i += 3
        elif pattern.startswith('**', i):
            out += '.*'
            i += 2
        elif pattern[i] == '*':
            out += '[^/]*'
            i += 1
        elif pattern[i] == '?':
            out += '[^/]'
            i += 1
        else:
            out += re.escape(pattern[i])
            i += 1
    return re.compile('^' + out + '$')


def read_ref_list(path):
    commit, globs = None, []
    with open(path, encoding='utf-8') as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith('#'):
                continue
            if line.startswith('commit '):
                commit = line.split()[1]
            else:
                globs.append(line)
    return commit, globs


def write_commit(path, commit):
    with open(path, encoding='utf-8') as f:
        text = f.read()
    text = re.sub(r'(?m)^commit \S+', 'commit ' + commit, text)
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)


def git(repo, *args, binary=False):
    r = subprocess.run(['git', '-C', repo] + list(args), capture_output=True)
    if r.returncode:
        sys.exit('git %s failed: %s' % (' '.join(args), r.stderr.decode(errors='replace').strip()))
    return r.stdout if binary else r.stdout.decode('utf-8')


def matched(paths, globs):
    res = [glob_re(g) for g in globs]
    return sorted(p for p in paths if any(r.match(p) for r in res))


def local_files(ref_dir):
    out = []
    for d, _, names in os.walk(ref_dir):
        for n in names:
            out.append(os.path.relpath(os.path.join(d, n), ref_dir).replace('\\', '/'))
    return sorted(out)


# ---- the change report of --bump ----

def strings_of(blobs):
    names = set()
    for path, data in blobs.items():
        if re.search(r'/res/values/[^/]+\.xml$', path):
            names |= set(re.findall(rb'<(?:string|string-array|plurals|integer-array)\s+name="([^"]+)"', data))
    return {n.decode() for n in names}


def prefs_of(blobs):
    keys = set()
    for path, data in blobs.items():
        if path.endswith('Prefs.kt'):
            keys |= {k.decode() for k in re.findall(rb'Pref\(\s*"([^"]+)"', data)}
    return keys


def settings_of(blobs):
    keys = set()
    for path, data in blobs.items():
        if path.endswith('xml/settings.xml'):
            keys |= {k.decode() for k in re.findall(rb'android:key="([^"]+)"', data)}
    return keys


def drawables_of(blobs):
    return {os.path.splitext(os.path.basename(p))[0] for p in blobs if '/res/drawable/' in p}


def report(old, new):
    for title, fn in (('strings', strings_of), ('prefs', prefs_of), ('settings keys', settings_of),
                      ('drawables', drawables_of)):
        a, b = fn(old), fn(new)
        if a != b:
            print('%s: +%d -%d' % (title, len(b - a), len(a - b)))
            for n in sorted(b - a):
                print('  + ' + n)
            for n in sorted(a - b):
                print('  - ' + n)
    changed = sorted(p for p in set(old) | set(new) if old.get(p) != new.get(p))
    print('files changed: %d' % len(changed))
    for p in changed:
        print('  %s %s' % ('+' if p not in old else '-' if p not in new else 'M', p))


def bump(commit, android):
    ref_txt = os.path.join(HERE, 'android_ref.txt')
    ref_dir = os.path.join(HERE, 'android_ref')
    _, globs = read_ref_list(ref_txt)
    full = git(android, 'rev-parse', commit + '^{commit}').strip()
    wanted = matched(git(android, 'ls-tree', '-r', '--name-only', full).splitlines(), globs)
    if not wanted:
        sys.exit('no file of android_ref.txt found at ' + full)
    old = {p: open(os.path.join(ref_dir, p), 'rb').read() for p in local_files(ref_dir)} \
        if os.path.isdir(ref_dir) else {}
    new = {p: git(android, 'show', '%s:%s' % (full, p), binary=True) for p in wanted}
    for p in old:
        if p not in new:
            os.remove(os.path.join(ref_dir, p))
    for p, data in new.items():
        dst = os.path.join(ref_dir, p)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        if old.get(p) != data:
            with open(dst, 'wb') as f:
                f.write(data)
    for d, dirs, names in sorted(os.walk(ref_dir), reverse=True):
        if not dirs and not names and d != ref_dir:
            os.rmdir(d)
    write_commit(ref_txt, full)
    print('pinned %s: %d files' % (full[:10], len(new)))
    report(old, new)


def check(android):
    ref_txt = os.path.join(HERE, 'android_ref.txt')
    ref_dir = os.path.join(HERE, 'android_ref')
    commit, globs = read_ref_list(ref_txt)
    have = local_files(ref_dir) if os.path.isdir(ref_dir) else []
    bad = 0
    for g in globs:
        if not matched(have, [g]):
            print('no copy for %s' % g)
            bad += 1
    stray = [p for p in have if not matched([p], globs)]
    for p in stray:
        print('copy not named in android_ref.txt: %s' % p)
        bad += 1
    if android and os.path.isdir(os.path.join(android, '.git')):
        wanted = matched(git(android, 'ls-tree', '-r', '--name-only', commit).splitlines(), globs)
        for p in sorted(set(wanted) | set(have)):
            if p not in have:
                print('missing copy: %s' % p)
                bad += 1
            elif p not in wanted:
                print('not in %s: %s' % (commit[:10], p))
                bad += 1
            elif git(android, 'show', '%s:%s' % (commit, p), binary=True) != \
                    open(os.path.join(ref_dir, p), 'rb').read():
                print('differs from %s: %s' % (commit[:10], p))
                bad += 1
        head = git(android, 'rev-parse', 'HEAD').strip()
        if head != commit:
            print('note: the checkout is at %s, pinned is %s (bump when the port follows it)' % (head[:10], commit[:10]))
    print('android_ref: %d files, %s' % (len(have), 'ok' if not bad else '%d problem(s)' % bad))
    return 1 if bad else 0


# ---- build step ----

_DIR_HASH = {}


def dir_hash(p):
    """One folder's hash, once per run: every group hashes android_ref/ and res_webos/ again otherwise
."""
    if p not in _DIR_HASH:
        h = hashlib.sha256()
        for d, dirs, names in os.walk(p):
            dirs.sort()
            for n in sorted(names):
                f = os.path.join(d, n)
                h.update(os.path.relpath(f, p).encode())
                with open(f, 'rb') as fh:
                    h.update(fh.read())
        _DIR_HASH[p] = h.digest()
    return _DIR_HASH[p]


def tree_hash(*paths):
    h = hashlib.sha256()
    for p in paths:
        if os.path.isfile(p):
            h.update(p.encode())
            with open(p, 'rb') as fh:
                h.update(fh.read())
        elif os.path.isdir(p):
            h.update(dir_hash(p))
    return h.hexdigest()


def run_step(cmd, tree, out, stamp_name, inputs):
    stamp = os.path.join(out, '.stamp_' + stamp_name)
    digest = tree_hash(*inputs)
    if os.path.exists(stamp) and open(stamp).read() == digest:
        return
    r = subprocess.run(cmd, cwd=tree)
    if r.returncode:
        sys.exit('generator failed: %s' % ' '.join(os.path.basename(c) for c in cmd[1:2]))
    with open(stamp, 'w') as f:
        f.write(digest)


def run(tree, out, target, sources=None):
    os.makedirs(out, exist_ok=True)
    tools = os.path.join(tree, 'tools')
    inputs = [os.path.join(tree, 'tools', 'android_ref'), os.path.join(tree, 'res_webos')]
    for g in GROUPS:
        real = os.path.join(tools, 'gen_%s.py' % g)
        if os.path.exists(real):
            cmd = [sys.executable, real, '--tree', tree, '--out', out]
            run_step(cmd, tree, out, g, [real] + inputs)
        else:
            boot = os.path.join(tools, 'gen_bootstrap.py')
            cmd = [sys.executable, boot, '--tree', tree, '--out', out, '--only', g]
            run_step(cmd, tree, out, 'boot_' + g, [boot] + inputs)
    for name in sorted(os.listdir(tools)):
        if not name.startswith('gen_') or not name.endswith('.py') or name in SKIP:
            continue
        path = os.path.join(tools, name)
        if re.search(r'(?m)^BUILD_STEP\s*=\s*True', open(path, encoding='utf-8').read()):
            run_step([sys.executable, path, '--tree', tree, '--out', out], tree, out, name[4:-3],
                     [path] + inputs + [os.path.join(tree, 'assets')])
    r = subprocess.run([sys.executable, os.path.join(tools, 'gen_registry.py'), '--tree', tree, '--out', out,
                        '--target', target] + (['--sources', sources] if sources else []))
    if r.returncode:
        sys.exit('gen_registry failed')


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--tree')
    ap.add_argument('--out')
    ap.add_argument('--target', default='pc', choices=('pc', 'tv'))
    ap.add_argument('--sources', help='list file of the compiled .c files (passed to gen_registry.py)')
    ap.add_argument('--bump', metavar='COMMIT')
    ap.add_argument('--check', action='store_true')
    ap.add_argument('--android', help='checkout of the Kotlin app (--bump needs it, --check compares with it)')
    a = ap.parse_args()
    if a.bump:
        if not a.android:
            ap.error('--bump needs --android <checkout>')
        bump(a.bump, a.android)
    elif a.check:
        sys.exit(check(a.android))
    elif a.tree and a.out:
        run(os.path.abspath(a.tree), os.path.abspath(a.out), a.target, a.sources)
    else:
        ap.error('--tree and --out, --bump or --check')


if __name__ == '__main__':
    main()
