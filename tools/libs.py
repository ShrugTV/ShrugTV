#!/usr/bin/env python3
r"""The libraries inside the packages: which version, which file, and the oldest version that may still be published.

  python tools/libs.py                  the list as a table; exit 1 when a library is below its minimum
  python tools/libs.py fetch [windows] [android] [webos]
                                        loads what the list names and the SDK folder lacks, and every newer version
                                        under "next", which then becomes the listed one; no platform: all three

third_party/libs.json is the only place with versions and checksums. One part is one archive:
  name, for           its name and the platform, windows, android or webos; all: the certificate list
  folder              where it lies below %LOCALAPPDATA%\webos-sdk (or WEBOS_SDK). A new version gets a new folder, so
                      older checkouts still build
  url, mirror, size, sha256   the archive
  at                  the folder of the files inside the archive
  whole, only         keep the archive as it is (sources, SDKs), or just these folders of it
  into                the folder of the Windows app the files go to
  files               every file that ships, with its SHA-256
  built               files that ship and that the build makes from this source: no fixed SHA-256, only expected
  libs                the libraries in it. version: a git build counts by the day of its commit. min: the oldest version
                      without a known hole, one per branch, and why. news: where the project publishes holes
  next                the same keys of the version to change to, "versions" instead of "libs"
"checked" is the day somebody last read the news pages and set the minimums.

build.py stops when a file of a package is not the listed one, publish.py stops below a minimum. To publish an old
library all the same, lower its min in the list and write the reason into why.
"""
import datetime
import glob
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SDK = os.environ.get('WEBOS_SDK') or os.path.join(os.environ.get('LOCALAPPDATA', ''), 'webos-sdk')
LIST = os.path.join('third_party', 'libs.json')
NEWS_DAYS = 30


def load(root=ROOT):
    with open(os.path.join(root, LIST), encoding='utf-8') as f:
        return json.load(f)


def parts(platform, root=ROOT):
    return [p for p in load(root)['parts'] if p['for'] == platform]


def where(part):
    return os.path.join(SDK, *part['folder'].split('/'))


def folder(name, platform, root=ROOT):
    """The folder of a part, whether it is there or not."""
    return next(where(p) for p in parts(platform, root) if p['name'] == name)


def need(platform, root=ROOT):
    """Stops when a folder of the platform is missing."""
    gone = [where(p) for p in parts(platform, root) if not os.path.isdir(where(p))]
    if gone:
        sys.exit('missing: %s\nload them with: python tools/libs.py fetch %s' % (', '.join(gone), platform))


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        while block := f.read(1 << 20):
            h.update(block)
    return h.hexdigest()


# ---- what the builds and the release check ----

def num(version):
    return tuple(int(n) for n in re.findall(r'\d+', version)[:3])


def too_old(lib):
    """Below its minimum. With several, the one of its own branch counts (3.5.10, 4.0.4), else the highest."""
    mins = lib.get('min', [])
    mins = [num(m) for m in ([mins] if isinstance(mins, str) else mins)]
    if not mins:
        return False
    v = num(lib['version'])
    return v < next((m for m in mins if m[:2] == v[:2]), max(mins))


def old(root=ROOT):
    """One line per library below its minimum."""
    return ['%s: %s %s, at least %s (%s)%s' % (
                p['for'], n, lib['version'], lib['min'] if isinstance(lib['min'], str) else ' or '.join(lib['min']), lib['why'],
                '; %s is ready to fetch' % p['next']['versions'][n] if n in p.get('next', {}).get('versions', {}) else '')
            for p in load(root)['parts'] for n, lib in p['libs'].items() if too_old(lib)]


def unread(root=ROOT, today=None):
    """A line when nobody has looked at the projects' news for NEWS_DAYS days, else ''."""
    data = load(root)
    days = ((today or datetime.date.today()) - datetime.date.fromisoformat(data['checked'])).days
    if days <= NEWS_DAYS:
        return ''
    pages = sorted({lib['news'] for p in data['parts'] for lib in p['libs'].values()})
    return 'third_party/libs.json: known holes last looked up %d days ago. Read these pages, set min and checked:\n  %s' % (
        days, '\n  '.join(pages))


def wrong(platform, files, root=ROOT, built=False):
    """What is not as listed in {name: bytes}, the libraries of a package. With built (a finished package) also the files
    made from source, which a build adds only after its own check."""
    want = {n: s for p in parts(platform, root) for n, s in p.get('files', {}).items()}
    want.update((n, None) for p in parts(platform, root) for n in p.get('built', []) if built)
    return ['%s is not in third_party/libs.json' % n for n in sorted(set(files) - set(want))] + \
           ['%s is missing' % n for n in sorted(set(want) - set(files))] + \
           ['%s is another file than listed' % n for n in sorted(set(files) & set(want))
            if want[n] and hashlib.sha256(files[n]).hexdigest() != want[n]]


def copy(platform, out, root=ROOT):
    """The files of the platform into the app folder; parts kept whole are the build's own business."""
    for p in parts(platform, root):
        if p.get('whole'):
            continue
        dst = os.path.join(out, p.get('into', ''))
        os.makedirs(dst, exist_ok=True)
        for n in p['files']:
            src = os.path.join(where(p), n)
            if not os.path.exists(src):
                sys.exit('%s not found, load it with: python tools/libs.py fetch %s' % (src, platform))
            shutil.copyfile(src, os.path.join(dst, n))


def notice(platform, root=ROOT):
    """Versions and checksums as the end of windows/THIRD-PARTY.txt."""
    lines = ['', '', 'Versions and checksums', '----------------------', '',
             'Written by tools/build.py from third_party/libs.json; it stops when a file is not the listed one.', '']
    for p in parts(platform, root) + parts('all', root):
        libs = ', '.join('%s %s' % (n, lib['version']) for n, lib in p['libs'].items())
        for n, s in p['files'].items():
            lines += ['%s - %s' % (n, libs), '    SHA-256: ' + s]
    return '\n'.join(lines) + '\n'


# ---- fetch ----

def download(part, tmp):
    """The archive in tmp, from the first address that gives the listed file."""
    for url in filter(None, (part['url'], part.get('mirror'))):
        path = os.path.join(tmp, url.rsplit('/', 1)[1])
        try:
            with urllib.request.urlopen(url, timeout=60) as r, open(path, 'wb') as f:
                shutil.copyfileobj(r, f, 1 << 20)
        except OSError as e:
            print('%s: %s' % (url, e), file=sys.stderr)
            continue
        size, sha = os.path.getsize(path), sha256(path)
        if (size, sha) == (part['size'], part['sha256']):
            print('loaded %s (%.1f MB)' % (os.path.basename(path), size / 1e6), flush=True)
            return path
        print('%s: %d bytes with SHA-256 %s, listed are %d and %s' % (url, size, sha, part['size'], part['sha256']), file=sys.stderr)
    sys.exit('%s: no address gave the listed file, nothing changed' % part['name'])


def unpack(path, part, dst):
    """The files of the archive into the new folder dst, or all of it when the part is kept whole."""
    tmp = dst + '.tmp'
    shutil.rmtree(tmp, ignore_errors=True)
    os.makedirs(tmp)
    src = os.path.join(tmp, *part.get('at', '').split('/'))
    if path.endswith('.pem'):
        shutil.copyfile(path, os.path.join(tmp, *part['files']))
    elif part.get('whole'):
        only = ['/%s/' % d for d in part.get('only', ())]
        with tarfile.open(path) as t:                  # links stay out: Windows creates none without extra rights
            for m in t:
                if m.isfile() and (not only or any(d in m.name for d in only)):
                    t.extract(m, tmp, filter='data')
        src = os.path.join(tmp, *os.listdir(tmp))      # one folder, named by the version
    else:                                              # .7z and .tar.zst: Windows' own tar reads both
        at = part['at'] + '/' if 'at' in part else ''
        r = subprocess.run([os.path.join(os.environ['SystemRoot'], 'System32', 'tar.exe'), '-xf', path, '-C', tmp] +
                           [at + n for n in part['files']], capture_output=True, text=True, errors='replace')
        if r.returncode:
            sys.exit('%s: %s' % (os.path.basename(path), r.stderr.strip()))
    shutil.rmtree(dst, ignore_errors=True)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    os.rename(src, dst)
    shutil.rmtree(tmp, ignore_errors=True)


def file_of(part, name):
    """The file in the unpacked part; a .so.6 without its link is the longest .so.6.x.y."""
    base = os.path.join(where(part), *part['at'].split('/')) if part.get('whole') and part.get('at') else where(part)
    hits = glob.glob(glob.escape(os.path.join(base, name)) + '*')
    if not hits:
        sys.exit('%s is not in %s' % (name, base))
    return max(hits, key=len)


def imports(path, dll=None):
    """The DLLs a 64-bit Windows library needs when it is loaded, or the functions it takes from the one named dll."""
    with open(path, 'rb') as f:
        d = f.read()
    pe, = struct.unpack_from('<I', d, 0x3c)
    count, = struct.unpack_from('<H', d, pe + 6)
    opt, = struct.unpack_from('<H', d, pe + 20)
    rows = [struct.unpack_from('<4I', d, pe + 24 + opt + 40 * i + 8) for i in range(count)]

    def at(rva):
        return next(rva - va + raw for size, va, length, raw in rows if va <= rva < va + max(size, length))
    pos, = struct.unpack_from('<I', d, pe + 24 + 120)
    out, pos = [], at(pos) if pos else None
    while pos is not None and struct.unpack_from('<I', d, pos + 12)[0]:
        n = at(struct.unpack_from('<I', d, pos + 12)[0])
        out.append(d[n:d.index(b'\0', n)].decode())
        if dll and out[-1].lower() == dll:
            row, out = at(struct.unpack_from('<I', d, pos)[0]), []
            while name := struct.unpack_from('<Q', d, row)[0]:
                n = at(name) + 2
                out.append(d[n:d.index(b'\0', n)].decode())
                row += 8
            return out
        pos += 20
    return [] if dll else out


def unmet(files):
    """The DLLs that {name: path} needs and neither has nor finds in Windows."""
    have = {n.lower() for n in files} | {'vulkan-1.dll'}    # the graphics driver's; build.py adds one for PCs without
    system = os.path.join(os.environ.get('SystemRoot', r'C:\Windows'), 'System32')
    return sorted({'%s (for %s)' % (d, n) for n, path in files.items() if n.endswith('.dll') for d in imports(path)
                   if d.lower() not in have and not d.lower().startswith('api-ms-') and not os.path.exists(os.path.join(system, d))})


def fetch(platforms, root=ROOT):
    data, todo = load(root), []
    for p in data['parts']:
        if platforms and p['for'] not in platforms + ['all']:
            continue
        if 'next' in p:
            todo.append((p, dict({k: p[k] for k in ('name', 'for', 'files', 'at', 'whole', 'only') if k in p}, **p['next'])))
        elif not os.path.isdir(where(p)):
            todo.append((p, p))
    with tempfile.TemporaryDirectory(prefix='libs', ignore_cleanup_errors=True) as tmp:
        archives = [download(new, tmp) for _, new in todo]      # all of them before anything changes
        for (_, new), path in zip(todo, archives):
            unpack(path, new, where(new))
    for p, new in todo:
        files = {n: sha256(file_of(new, n)) for n in new.get('files', ())}
        if new is p:
            bad = [n for n in files if files[n] != p['files'][n]]
            if bad:
                sys.exit('%s: %s is another file than listed' % (p['name'], ', '.join(bad)))
            continue
        for n, v in p.pop('next')['versions'].items():
            p['libs'][n]['version'] = v
        p.update({k: v for k, v in new.items() if k != 'versions'})
        if files:
            p['files'] = files
    gone = not platforms or 'windows' in platforms
    gone = gone and unmet({n: file_of(p, n) for p in data['parts'] if p['for'] == 'windows' for n in p['files']})
    if gone:
        sys.exit('third_party/libs.json stays as it was, these DLLs are missing in it: ' + ', '.join(gone))
    with open(os.path.join(root, LIST), 'w', encoding='utf-8', newline='\n') as f:
        f.write(json.dumps(data, indent=1, ensure_ascii=False) + '\n')
    print('%d part(s) loaded, now build and test every platform they belong to' % len(todo))


def main(argv):
    if argv and argv[0] == 'fetch' and set(argv[1:]) <= {'windows', 'android', 'webos'}:
        fetch(argv[1:])
        return
    if argv:
        sys.exit(__doc__)
    for p in load()['parts']:
        for n, lib in p['libs'].items():
            new = p.get('next', {}).get('versions', {}).get(n, '')
            print('%-8s %-16s %-26s %s' % (p['for'], n, lib['version'], '-> ' + new if new not in ('', lib['version']) else ''))
    bad = old()
    print('\n'.join(['', 'below the minimum:'] + ['  ' + b for b in bad] if bad else ['', 'nothing below its minimum']))
    if unread():
        print(unread())
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    sys.stdout.reconfigure(encoding='utf-8')
    main(sys.argv[1:])
