#!/usr/bin/env python3
r"""Turns a ShrugTV crash file (last_crash.txt, src/services/crash.c) into function names.

  python tools/crash_resolve.py <last_crash.txt>             a local copy (the newest record)
      --all                 every record of the file, oldest first (the file collects records since)
  python tools/crash_resolve.py --host root@<tv>           reads the TV's file over ssh (read only)
  python tools/crash_resolve.py <file> --host <tv>          a local copy; the TV only for its map or libraries
      --sym <file.sym>      a symbol map of your choice instead of the one the Build line names

The map is looked up in dist/symbols/, then in the lasting archive %APPDATA%\ShrugTV\symbols (SHRUG_SYMBOL_ARCHIVE;
tools/install.py puts every installed build's map there), then, with --host, on the TV next to the installed app
(<app folder>/symbols/, also laid there by tools/install.py; copied into the archive when found).
      --libs                with --host: fetch the TV's libraries the frames name (cached in build/crash_libs/) and
                            name the nearest exported symbol of each library frame
      --lib-dir <dir>       local copies of the TV's libraries (looked up by file name), instead of --libs

The TV build (tools/build.py) links the binary unstripped, writes its functions to
dist/symbols/shrugtv-<version>-<build>.sym and strips the binary afterwards; crash.c writes "Build: <build>", so the
map of a crash is found by version and build. Frames of the binary: "shrugtv[0x24fa14]" is an absolute address (the
binary is linked ET_EXEC, not PIE), "shrugtv(+0x..)" an offset from the load base (a PIE build); the map's header says
which. Library frames "libx.so(+0x..)" are offsets from the library's load base; pc and lr of the Registers line are
turned into module+offset through the Maps lines. A library on the TV keeps only its exported symbols, so a static
function shows as "after <export>+0x.. (past its end: a function without a symbol)".

Records: every record starts with "Time:"; "Signal ..." (TV, Android), "Exception ..."
(Windows) or "Freeze: ..." (the watchdog, src/services/crashwatch.c) opens its stack. "Scan:" lists stack words that
point into the app's code: candidates, not a proven call chain (an old return address stays on the stack), each named
like a return address. A bare "?[0x..]" frame (Android, Windows without a module) goes through the Maps lines. On
Windows the Maps lines are the modules ("base-end r-xp 00000000 00:00 0 shrugtv.exe"): frames come out as
module+RVA; names need the build's shrugtv.pdb (a debugger), this tool has no PDB reader.

Map format (text): "# shrugtv symbols version=<v> build=<b> type=EXEC|DYN sha256=<stripped binary>
loads=<file offset>:<vaddr>:<size>,..." (the PT_LOAD segments, hex: a Maps line gives a file offset), then one
"<start hex> <size hex> <name>" per function, sorted by address, the Thumb bit cleared.
"""
import argparse
import bisect
import glob
import os
import re
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SYMBOLS = os.path.join(ROOT, 'dist', 'symbols')
# The lasting copy of every installed build's map (tools/install.py): dist/ is not in Git and
# gets cleaned, and the crash of a package still on the TV must stay resolvable.
ARCHIVE = os.environ.get('SHRUG_SYMBOL_ARCHIVE') or os.path.join(
    os.environ.get('APPDATA') or os.path.expanduser('~'), 'ShrugTV', 'symbols')
LIB_CACHE = os.path.join(ROOT, 'build', 'crash_libs')
APP_ID = 'com.shrug.shrugtv.webos'
TV_APP_DIR = '/media/developer/apps/usr/palm/applications/' + APP_ID
TV_CRASH = TV_APP_DIR + '/last_crash.txt'
TV_SYMBOLS = TV_APP_DIR + '/symbols'     # the installed build's map, put there by tools/install.py
BINARY = 'shrugtv'

# ---- ELF ----


class Elf:
    """The parts of an ELF file a crash needs: type, PT_LOAD segments, function symbols (.symtab, else .dynsym)."""

    def __init__(self, data):
        if data[:4] != b'\x7fELF':
            raise ValueError('not an ELF file')
        self.bits = 64 if data[4] == 2 else 32
        e = '<' if data[5] == 1 else '>'
        if self.bits == 32:
            (self.type,) = struct.unpack_from(e + 'H', data, 16)
            phoff, shoff = struct.unpack_from(e + 'II', data, 0x1C)
            phentsize, phnum, shentsize, shnum = struct.unpack_from(e + 'HHHH', data, 0x2A)
        else:
            (self.type,) = struct.unpack_from(e + 'H', data, 16)
            phoff, shoff = struct.unpack_from(e + 'QQ', data, 0x20)
            phentsize, phnum, shentsize, shnum = struct.unpack_from(e + 'HHHH', data, 0x36)
        self.loads = []                      # (p_offset, p_vaddr, p_filesz)
        for i in range(phnum):
            o = phoff + i * phentsize
            if self.bits == 32:
                p_type, p_offset, p_vaddr, _, p_filesz = struct.unpack_from(e + 'IIIII', data, o)
            else:
                p_type, _, p_offset, p_vaddr, _, p_filesz = struct.unpack_from(e + 'IIQQQQ', data, o)
            if p_type == 1:
                self.loads.append((p_offset, p_vaddr, p_filesz))
        secs = []
        for i in range(shnum):
            o = shoff + i * shentsize
            if self.bits == 32:
                _, s_type, _, _, s_off, s_size, s_link, _, _, s_ent = struct.unpack_from(e + 'IIIIIIIIII', data, o)
            else:
                _, s_type, _, _, s_off, s_size, s_link, _, _, s_ent = struct.unpack_from(e + 'IIQQQQIIQQ', data, o)
            secs.append((s_type, s_off, s_size, s_link, s_ent))
        self.has_symtab = any(s[0] == 2 for s in secs)
        want = 2 if self.has_symtab else 11      # SHT_SYMTAB, else SHT_DYNSYM
        self.funcs = {}
        for s_type, s_off, s_size, s_link, s_ent in secs:
            if s_type != want or not s_ent:
                continue
            strtab = secs[s_link]
            for o in range(s_off, s_off + s_size, s_ent):
                if self.bits == 32:
                    name, value, size, info, _, shndx = struct.unpack_from(e + 'IIIBBH', data, o)
                else:
                    name, info, _, shndx, value, size = struct.unpack_from(e + 'IBBHQQ', data, o)
                if info & 0xF != 2 or not shndx or not name:   # STT_FUNC, defined
                    continue
                start = strtab[1] + name
                n = data[start:data.index(b'\0', start)].decode('utf-8', 'replace')
                addr = value & ~1                 # Thumb functions have bit 0 set
                if addr not in self.funcs or (n[:1] != '$' and size):
                    self.funcs[addr] = (size, n)

    def file_to_vaddr(self, off):
        for p_off, p_vaddr, p_sz in self.loads:
            if p_off <= off < p_off + max(p_sz, 1):
                return off - p_off + p_vaddr
        return off

    def base_vaddr(self):
        return min((v - o for o, v, _ in self.loads), default=0)


def elf_type_name(t):
    return {2: 'EXEC', 3: 'DYN'}.get(t, str(t))


# ---- symbol maps ----


class SymMap:
    def __init__(self, funcs, meta=None):
        self.meta = dict(meta or {})
        rows = sorted((a, s, n) for a, (s, n) in funcs.items())
        self.starts = [r[0] for r in rows]
        self.rows = rows

    @classmethod
    def parse(cls, text):
        meta, funcs = {}, {}
        for line in text.splitlines():
            if line.startswith('#'):
                meta.update(kv.split('=', 1) for kv in line[1:].split() if '=' in kv)
                continue
            parts = line.split(None, 2)
            if len(parts) == 3:
                funcs[int(parts[0], 16)] = (int(parts[1], 16), parts[2])
        return cls(funcs, meta)

    def file_to_vaddr(self, off):
        """A file offset of the binary (from a Maps line) as a link address, through the header's loads."""
        for part in filter(None, self.meta.get('loads', '').split(',')):
            p_off, p_vaddr, p_sz = (int(x, 16) for x in part.split(':'))
            if p_off <= off < p_off + max(p_sz, 1):
                return off - p_off + p_vaddr
        return off

    def lookup(self, addr):
        """(name, offset, inside) of the function at or below addr; inside is False past its known size."""
        i = bisect.bisect_right(self.starts, addr) - 1
        if i < 0:
            return None
        a, size, name = self.rows[i]
        return name, addr - a, (size == 0 or addr - a < size)


def map_text(elf, version, build, sha):
    """The .sym text of an unstripped binary (tools/build.py)."""
    loads = ','.join('%x:%x:%x' % l for l in elf.loads)
    out = ['# shrugtv symbols version=%s build=%s type=%s sha256=%s loads=%s' % (
        version, build, elf_type_name(elf.type), sha, loads),
           '# <start> <size> <function>, hex, Thumb bit cleared']
    for a, (s, n) in sorted(elf.funcs.items()):
        if n.startswith('$'):           # ARM mapping symbols ($a, $t, $d)
            continue
        out.append('%08x %x %s' % (a, s, n))
    return '\n'.join(out) + '\n'


def find_map(version, build, folders=None):
    """The map of exactly this version and build: no prefix match, a "+<stamp>" build is another binary. Looked up in
    dist/symbols/ first, then in the lasting ARCHIVE."""
    if not version or not build:
        return None
    folders = (folders,) if isinstance(folders, str) else folders or (SYMBOLS, ARCHIVE)
    for folder in folders:
        path = os.path.join(folder, map_name(version, build))
        if os.path.isfile(path):
            return path
    return None


def map_header(path):
    """The key=value pairs of a map's first line."""
    with open(path, encoding='utf-8', errors='replace') as f:
        line = f.readline()
    return dict(kv.split('=', 1) for kv in line[1:].split() if '=' in kv) if line.startswith('#') else {}


def map_for_sha(sha, folders=None):
    """The map whose header names the stripped binary with this sha256 (what tools/install.py installs)."""
    folders = folders or (SYMBOLS, ARCHIVE)
    for folder in folders:
        for path in sorted(glob.glob(os.path.join(folder, 'shrugtv-*.sym'))):
            if map_header(path).get('sha256') == sha:
                return path
    return None


def ipk_binary(data, app_id=APP_ID):
    """The shipped binary out of an .ipk (ar archive, data.tar.gz as tools/build.py's package() writes it)."""
    import io
    import tarfile
    if data[:8] != b'!<arch>\n':
        raise ValueError('not an .ipk (ar archive)')
    pos = 8
    while pos + 60 <= len(data):
        name = data[pos:pos + 16].decode('ascii', 'replace').strip().rstrip('/')
        size = int(data[pos + 48:pos + 58].decode('ascii').strip())
        body = data[pos + 60:pos + 60 + size]
        if name == 'data.tar.gz':
            want = 'usr/palm/applications/%s/%s' % (app_id, BINARY)
            with tarfile.open(fileobj=io.BytesIO(body), mode='r:gz') as tar:
                for m in tar.getmembers():
                    if m.name.lstrip('./') == want and m.isfile():
                        return tar.extractfile(m).read()
            return None
        pos += 60 + size + (size & 1)
    return None


def archive_map(path, archive=None):
    """Copies a map into the lasting archive (kept as is when it is there already) and returns the copy's path."""
    import shutil
    archive = archive or ARCHIVE
    os.makedirs(archive, exist_ok=True)
    dst = os.path.join(archive, os.path.basename(path))
    if not os.path.isfile(dst):
        tmp = dst + '.tmp%d' % os.getpid()
        shutil.copyfile(path, tmp)
        os.replace(tmp, dst)
    return dst


def safe(s):
    return re.sub(r'[^0-9A-Za-z.+_-]', '_', s)


# ---- the crash file ----

FRAME = re.compile(r'^(?P<mod>[^\s(\[]+)(?:\((?P<sym>[^)+]*)(?:\+(?P<off>0x[0-9a-fA-F]+))?\))?\s*'
                   r'(?:\[(?P<abs>0x[0-9a-fA-F]+)\])?\s*$')
MAPLINE = re.compile(r'^([0-9a-f]+)-([0-9a-f]+)\s+(\S+)\s+([0-9a-f]+)\s+\S+\s+\d+\s*(.*)$')


def split_records(text):
    """The records of a crash file, oldest first; each starts with its "Time:" line (an old file has one)."""
    recs, cur = [], []
    for line in text.splitlines():
        if line.startswith('Time:') and any(l.strip() for l in cur):
            recs.append('\n'.join(cur) + '\n')
            cur = []
        if cur or line.strip():
            cur.append(line)
    if any(l.strip() for l in cur):
        recs.append('\n'.join(cur) + '\n')
    return recs


def parse_crash(text):
    """One record: the newest one of the text."""
    recs = split_records(text)
    text = recs[-1] if recs else ''
    c = {'head': {}, 'frames': [], 'regs': {}, 'maps': [], 'fault': None, 'signal': None, 'scan': [], 'ended': None}
    section = 'head'
    for line in text.splitlines():
        s = line.strip()
        if not s:
            continue
        if s.startswith('Freeze ended after '):
            c['ended'] = s
            continue
        if s == 'Maps:':
            section = 'maps'
            continue
        if section == 'maps':
            m = MAPLINE.match(s)
            if m:
                c['maps'].append((int(m.group(1), 16), int(m.group(2), 16), m.group(3), int(m.group(4), 16),
                                  m.group(5).strip()))
            continue
        if s.startswith(('Signal ', 'Exception ', 'Freeze:')):
            c['signal'] = s
            section = 'stack'
            continue
        if s.startswith('Scan:'):
            c['scan'] = [int(x, 16) for x in s[5:].split() if x.startswith('0x')]
            continue
        if s.startswith('Fault address:'):
            f = s.split(':', 1)[1].split()                 # Windows adds "(read)", "(write)" or "(execute)"
            c['fault'] = int(f[0], 16)
            c['access'] = ' '.join(f[1:])
            continue
        if s.startswith('Registers:'):
            for kv in s[len('Registers:'):].split():
                k, v = kv.split('=', 1)
                c['regs'][k] = int(v, 16)
            continue
        if section == 'head' and ':' in s:
            k, v = s.split(':', 1)
            c['head'][k.strip()] = v.strip()
            continue
        if section == 'stack':
            m = FRAME.match(s)
            if m:
                c['frames'].append({'line': s, 'mod': m.group('mod'), 'sym': m.group('sym') or '',
                                    'off': int(m.group('off'), 16) if m.group('off') else None,
                                    'abs': int(m.group('abs'), 16) if m.group('abs') else None})
    return c


def module_of(maps, addr):
    """(path, file offset) of an absolute address through the Maps lines."""
    for start, end, _, off, path in maps:
        if start <= addr < end:
            return path, addr - start + off
    return None, None


# ---- resolving ----


class Resolver:
    def __init__(self, crash, symmap=None, lib_loader=None):
        self.c, self.map, self.load_lib = crash, symmap, lib_loader
        self.libs = {}
        self.tv_tried = False

    def is_binary(self, path):
        return os.path.basename(path) == BINARY

    def thumb_mask(self):
        """ARM 32 bit (a cpsr register) sets bit 0 for Thumb code; x86-64 and AArch64 addresses are taken as they are."""
        return ~1 if 'cpsr' in self.c['regs'] else ~0

    def lib(self, path):
        if path not in self.libs:
            self.libs[path] = self.load_lib(path) if self.load_lib else None
        return self.libs[path]

    def binary_addr(self, off=None, absolute=None):
        """An address of the map from a frame's (+off) or [abs]."""
        typ = (self.map.meta.get('type') if self.map else None) or 'EXEC'
        if off is not None:
            return off
        if typ == 'EXEC':
            return absolute
        for start, end, _, off, path in self.c['maps']:      # PIE: through the binary's Maps line
            if self.is_binary(path) and start <= absolute < end:
                return self.map.file_to_vaddr(absolute - start + off)
        return None

    def name_binary(self, addr, ret=False):
        """ret: addr is a return address; the function is looked up at addr - 1 (a call as the last instruction
        of a function returns to the start of the next one), the offset shown stays the one of addr."""
        if addr is None:
            return 'no load base (no Maps lines)'
        if not self.map:
            return 'no symbol map (see below)'
        return self._name(self.map, addr, ret, '%s+0x%x', '%s+0x%x (past its end)', 'below the first function')

    def name_lib(self, path, off, ret=False):
        elf = self.lib(path)
        if not elf:
            return None
        kind = '' if elf.has_symtab else ' (nearest export)'
        return self._name(SymMap(elf.funcs), elf.file_to_vaddr(off), ret, '%s+0x%x' + kind,
                          'after %s+0x%x (ends at +0x%x: a function without a symbol)',
                          'below the first exported symbol')

    @staticmethod
    def _name(sm, addr, ret, inside_fmt, past_fmt, below):
        addr &= ~1
        look = addr - 1 if ret and addr else addr
        i = bisect.bisect_right(sm.starts, look) - 1
        if i < 0:
            return below
        start, size, name = sm.rows[i]
        d = addr - start                                   # the offset shown is the one of addr itself
        if size == 0 or look - start < size:
            return inside_fmt % (name, d)
        return past_fmt % ((name, d, size) if past_fmt.count('%') == 3 else (name, d))

    def frame(self, f, ret=True):
        """ret: the frame is a return address (every frame of backtrace() but the signal trampoline and the
        interrupted instruction right after it)."""
        if f['mod'] == '?' and f['abs'] is not None:
            return self.address(f['abs'] & self.thumb_mask(), ret)
        if self.is_binary(f['mod']):
            return self.name_binary(self.binary_addr(f['off'], f['abs']), ret)
        if f['off'] is not None and f['mod'].lower().endswith(('.exe', '.dll')):
            return '%s(+0x%x) (PE module: names come from its .pdb in a debugger)' % (f['mod'], f['off'])
        if f['off'] is not None and not f['sym']:
            named = self.name_lib(f['mod'], self.lib_offset(f['mod'], f['off']), ret)
            return named or 'library offset 0x%x (no copy of the library: --libs or --lib-dir)' % f['off']
        if f['sym']:
            return '%s+0x%x' % (f['sym'], f['off'] or 0)
        return 'unknown'

    def trampoline(self, f):
        """True for the signal return trampoline (libc's __default_sa_restorer / __restore_rt / sigreturn)."""
        name = self.frame(f, ret=False)
        return any(k in (f['sym'] + ' ' + name) for k in ('restorer', 'restore_rt', 'sigreturn'))

    def lib_offset(self, path, off):
        """backtrace_symbols gives addr - load base, which is a vaddr; turn it into a file offset for name_lib."""
        elf = self.lib(path)
        if not elf:
            return off
        for p_off, p_vaddr, p_sz in elf.loads:
            if p_vaddr <= off < p_vaddr + max(p_sz, 1):
                return off - p_vaddr + p_off
        return off

    def address(self, addr, ret=False):
        path, off = module_of(self.c['maps'], addr)
        if path is None:
            if self.map and (self.map.meta.get('type') or 'EXEC') == 'EXEC':
                return '%s %s' % (BINARY, self.name_binary(addr, ret))
            return 'not in a mapped module'
        if self.is_binary(path):
            typ = (self.map.meta.get('type') if self.map else None) or 'EXEC'
            return '%s %s' % (BINARY, self.name_binary(addr if typ == 'EXEC' else self.binary_addr(None, addr), ret))
        if path.lower().endswith(('.exe', '.dll')):     # Windows: the offset is the RVA
            return '%s(+0x%x) (PE module: names come from its .pdb in a debugger)' % (os.path.basename(path), off)
        named = self.name_lib(path, off, ret)
        return '%s(+0x%x) %s' % (os.path.basename(path), off,
                                 named or '(no copy of the library: --libs or --lib-dir)')

    def report(self):
        h, out = self.c['head'], []
        out.append('Crash %s, version %s, build %s, thread %s' % (h.get('Time', '?'), h.get('Version', '?'),
                                                                 h.get('Build', '(none)'), h.get('Thread', '?')))
        out.append(self.c['signal'] or 'no Signal line')
        if self.c['fault'] is not None:
            f = self.c['fault']
            out.append('Fault address 0x%08x%s%s' % (f, ' (NULL pointer + 0x%x)' % f if f < 0x1000 else '',
                                                    ' ' + self.c['access'] if self.c.get('access') else ''))
        out.append('Stack:')
        frames = self.c['frames']
        tramp = [self.trampoline(fr) for fr in frames]
        for i, fr in enumerate(frames):
            ret = not tramp[i] and not (i and tramp[i - 1])     # after the trampoline: the faulting instruction
            out.append('  #%d %s\n       -> %s' % (i, fr['line'], self.frame(fr, ret)))
        regs = self.c['regs']
        for r in ('pc', 'lr', 'rip'):
            if r in regs:
                a = regs[r] & self.thumb_mask()
                note = ' (return address, looked up at -1; Thumb bit cleared)' if r == 'lr' else ''
                out.append('%s 0x%08x -> %s%s' % (r, regs[r], self.address(a, r == 'lr'), note))
        if 'r0' in regs:
            out.append('r0 0x%08x' % regs['r0'])
        if self.c['scan']:
            out.append('Scan (stack words into the app\'s code: candidates, not a proven call chain):')
            for a in self.c['scan']:
                out.append('  0x%08x -> %s' % (a, self.address(a & self.thumb_mask(), True)))
        if self.c['ended']:
            out.append(self.c['ended'] + ' (the app came back)')
        if not self.map:
            if 'Build' not in h:
                out.append('note: no Build line - a crash from a build before; frames of the '
                           'binary cannot be resolved')
            else:
                out.append('note: no symbol map %s in %s or %s%s' % (
                    map_name(h.get('Version'), h['Build']), SYMBOLS, ARCHIVE,
                    '' if self.tv_tried else ', and the TV was not asked (--host)'))
        return '\n'.join(out)


def map_name(version, build):
    return 'shrugtv-%s-%s.sym' % (version, safe(build))


# ---- the TV ----


def ssh_cat(host, path):
    if '@' not in host:
        host = 'root@' + host      # the TV's developer login, as tools/tvdiag.py
    r = subprocess.run(['ssh', '-o', 'BatchMode=yes', '-o', 'ConnectTimeout=8', host, 'cat ' + shell_quote(path)],
                       capture_output=True)
    if r.returncode:
        raise OSError('ssh %s cat %s: %s' % (host, path, r.stderr.decode(errors='replace').strip()))
    return r.stdout


def shell_quote(s):
    return "'" + s.replace("'", "'\\''") + "'"


def tv_map(host, version, build, fetch=None, archive=None):
    """The map of this build from the TV (TV_SYMBOLS, laid there by tools/install.py), kept in the archive; None when
    the TV has none (another build is installed by now, or it was installed some other way)."""
    name, archive = map_name(version, build), archive or ARCHIVE
    try:
        data = (fetch or ssh_cat)(host, TV_SYMBOLS + '/' + name)
    except OSError as e:
        print('note: no map on the TV: %s' % e, file=sys.stderr)
        return None
    head = data.split(b'\n', 1)[0].decode('utf-8', 'replace')
    if 'build=%s ' % build not in head + ' ' or 'version=%s ' % version not in head + ' ':
        print('note: the TV\'s %s names another build: %s' % (name, head), file=sys.stderr)
        return None
    os.makedirs(archive, exist_ok=True)
    dst = os.path.join(archive, name)
    tmp = dst + '.tmp%d' % os.getpid()
    with open(tmp, 'wb') as f:
        f.write(data)
    os.replace(tmp, dst)
    print('note: map fetched from the TV into %s' % dst, file=sys.stderr)
    return dst


def tv_lib_loader(host):
    def load(path):
        cache = os.path.join(LIB_CACHE, safe(host), safe(path.strip('/')))
        if not os.path.exists(cache):
            try:
                data = ssh_cat(host, path)
            except OSError as e:
                print('note: %s' % e, file=sys.stderr)
                return None
            os.makedirs(os.path.dirname(cache), exist_ok=True)
            with open(cache, 'wb') as f:
                f.write(data)
        with open(cache, 'rb') as f:
            return Elf(f.read())
    return load


def lib_names(name):
    """libcurl.so.4.8.0 -> libcurl.so.4.8.0, libcurl.so.4.8, libcurl.so.4, libcurl.so: the Maps lines name the real
    file, the backtrace the soname."""
    out = [name]
    while re.search(r'\.so(\.[0-9]+)+$', out[-1]):
        out.append(out[-1].rsplit('.', 1)[0])
    return out


def dir_lib_loader(folder):
    def load(path):
        name = os.path.basename(path)
        hits = [os.path.join(folder, n) for n in lib_names(name)] + \
            sorted(glob.glob(os.path.join(folder, name + '*')))
        for h in hits:
            if os.path.isfile(h):
                with open(h, 'rb') as f:
                    return Elf(f.read())
        return None
    return load


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('file', nargs='?')
    ap.add_argument('--host')
    ap.add_argument('--sym')
    ap.add_argument('--libs', action='store_true')
    ap.add_argument('--lib-dir')
    ap.add_argument('--all', action='store_true')
    a = ap.parse_args(argv)
    if a.file:
        with open(a.file, encoding='utf-8', errors='replace') as f:
            text = f.read()
    elif a.host:
        text = ssh_cat(a.host, TV_CRASH).decode('utf-8', 'replace')
    else:
        ap.error('a crash file or --host')
    recs = split_records(text) or ['']
    loader = dir_lib_loader(a.lib_dir) if a.lib_dir else tv_lib_loader(a.host) if a.host and a.libs else None
    for i, rec in enumerate(recs if a.all else recs[-1:]):
        if a.all:
            print('%s== record %d of %d' % ('\n' if i else '', i + 1, len(recs)))
        crash = parse_crash(rec)
        version, build = crash['head'].get('Version'), crash['head'].get('Build')
        path = a.sym or find_map(version, build)
        if not path and a.host and version and build:
            path = tv_map(a.host, version, build)
        symmap = None
        if path:
            with open(path, encoding='utf-8') as f:
                symmap = SymMap.parse(f.read())
        r = Resolver(crash, symmap, loader)
        r.tv_tried = bool(a.host)
        print(r.report())
        if path:
            print('symbol map:', path)


if __name__ == '__main__':
    main()
