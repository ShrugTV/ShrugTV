#!/usr/bin/env python3
"""Tests of tools/crash_resolve.py, the strip/symbol-map step and the disk care of tools/build.py and the symbol
step of tools/install.py (P00a), stdlib only, no TV:
python tools/test_crash_resolve.py
Synthetic ELF files stand in for the binary and a TV library; the crash texts follow src/services/crash.c (the
2026-12-09 file of 0.6.0 without Build/Registers/Maps, the format of and the records of
: several per file, Scan lines, freezes, Android "?" frames, Windows modules)."""
import os
import struct
import sys
import hashlib
import subprocess
import tempfile
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import crash_resolve as cr  # noqa: E402
import build  # noqa: E402
import install  # noqa: E402


def make_elf(funcs, e_type=2, vaddr=0x10000, dynamic=False):
    """A 32-bit LE ARM ELF: one PT_LOAD (file 0..0x200 at vaddr), .text at +0x100, a symbol table (.symtab, or
    .dynsym for a library) with funcs = [(name, addr, size)], .comment and .shstrtab."""
    text = bytes(range(256))
    strtab = b'\0'
    syms = [b'\0' * 16]
    for name, addr, size in funcs:
        syms.append(struct.pack('<IIIBBH', len(strtab), addr, size, 0x12, 0, 1))   # GLOBAL FUNC in section 1
        strtab += name.encode() + b'\0'
    syms.append(struct.pack('<IIIBBH', len(strtab), vaddr + 0x100, 0, 0, 0, 1))      # $t mapping symbol, NOTYPE
    strtab += b'$t\0'
    symtab = b''.join(syms)
    comment = b'zig 0.17.1\0'
    names = [b'', b'.text', b'.dynsym' if dynamic else b'.symtab', b'.dynstr' if dynamic else b'.strtab',
             b'.comment', b'.shstrtab']
    shstr = b'\0'
    name_off = []
    for n in names:
        name_off.append(len(shstr) if n else 0)
        if n:
            shstr += n + b'\0'
    body = bytearray(0x200)
    body[0x100:0x200] = text
    off_sym = len(body); body += symtab
    off_str = len(body); body += strtab
    off_com = len(body); body += comment
    off_shs = len(body); body += shstr
    body += b'\0' * (-len(body) % 4)
    shoff = len(body)
    secs = [[0] * 10,
            [name_off[1], 1, 0x6, vaddr + 0x100, 0x100, 0x100, 0, 0, 4, 0],
            [name_off[2], 11 if dynamic else 2, 0x2 if dynamic else 0, 0, off_sym, len(symtab), 3, 1, 4, 16],
            [name_off[3], 3, 0x2 if dynamic else 0, 0, off_str, len(strtab), 0, 0, 1, 0],
            [name_off[4], 1, 0x30, 0, off_com, len(comment), 0, 0, 1, 1],
            [name_off[5], 3, 0, 0, off_shs, len(shstr), 0, 0, 1, 0]]
    for s in secs:
        body += struct.pack('<IIIIIIIIII', *s)
    hdr = b'\x7fELF' + bytes([1, 1, 1]) + b'\0' * 9 + struct.pack(
        '<HHIIIIIHHHHHH', e_type, 40, 1, vaddr + 0x100, 52, shoff, 0x5000000, 52, 32, 1, 40, len(secs), 5)
    body[:52] = hdr
    body[52:84] = struct.pack('<IIIIIIII', 1, 0, vaddr, vaddr, 0x200, 0x200, 5, 0x1000)
    return bytes(body)


BIN_FUNCS = [('main', 0x10101, 0x20), ('on_signal', 0x10121, 0x40), ('perform', 0x10181, 0x30)]
LIB_FUNCS = [('curl_multi_wakeup', 0x101, 0x5e), ('curl_multi_info_read', 0x174, 0x40)]

OLD = """Time: 2026-12-09T08:19:31Z
Version: 0.6.0
Device: LG webOS TV
Thread: worker

Signal 11 (SIGSEGV)
/media/developer/apps/usr/palm/applications/com.shrug.shrugtv.webos/shrugtv[0x24fa14]
/usr/lib/libc.so.6(+0x2df80)[0xf7981f80]
/usr/lib/libcurl.so.4(+0x32fe0)[0xf6e31fe0]
"""

NEW = """Time: 2026-12-10T18:00:00Z
Version: 0.6.0
Build: 48177b816f
Device: LG webOS TV
Thread: worker

Signal 11 (SIGSEGV)
Fault address: 0x00000109
Registers: r0=0x00000000 r1=0x00000001 sp=0xbeff0000 lr=0xf6e00171 pc=0xf6e00160 cpsr=0x60000030
/media/developer/apps/usr/palm/applications/com.shrug.shrugtv.webos/shrugtv[0x1012c]
/usr/lib/libc.so.6(+0x2df80)[0xf7981f80]
/usr/lib/libcurl.so.4(+0x160)[0xf6e00160]

Maps:
00010000-00011000 r-xp 00000000 b3:16 1234       /media/developer/apps/usr/palm/applications/x/shrugtv
f6e00000-f6e01000 r-xp 00000000 b3:02 555        /usr/lib/libcurl.so.4.8.0
"""


class ElfAndMap(unittest.TestCase):
    def test_functions_and_round_trip(self):
        elf = cr.Elf(make_elf(BIN_FUNCS))
        self.assertEqual(elf.type, 2)
        self.assertTrue(elf.has_symtab)
        self.assertEqual(sorted(elf.funcs), [0x10100, 0x10120, 0x10180])   # Thumb bit cleared, $t dropped
        text = cr.map_text(elf, '0.6.0', 'abc+1', 'ff')
        self.assertTrue(text.startswith('# shrugtv symbols version=0.6.0 build=abc+1 type=EXEC sha256=ff '
                                        'loads=0:10000:200\n'))
        m = cr.SymMap.parse(text)
        self.assertEqual(m.meta['type'], 'EXEC')
        self.assertEqual(m.lookup(0x10130), ('on_signal', 0x10, True))
        self.assertEqual(m.lookup(0x101b8), ('perform', 0x38, False))
        self.assertIsNone(m.lookup(0x100ff))

    def test_strip_keeps_loadable_bytes(self):
        with tempfile.TemporaryDirectory() as t:
            full, out = os.path.join(t, 'full'), os.path.join(t, 'out')
            with open(full, 'wb') as f:
                f.write(make_elf(BIN_FUNCS))
            build.strip_elf32(full, out)
            build.same_load(full, out)                     # exits on a difference
            s = cr.Elf(build.read_bytes(out))
            self.assertFalse(s.has_symtab)
            self.assertEqual(s.funcs, {})
            self.assertEqual(s.loads, cr.Elf(build.read_bytes(full)).loads)
            self.assertLess(os.path.getsize(out), os.path.getsize(full))
            self.assertNotIn(b'zig 0.17.1', build.read_bytes(out))   # .comment is gone

    def test_write_symbols_never_overwrites(self):
        with tempfile.TemporaryDirectory() as t:
            full = os.path.join(t, 'full')
            with open(full, 'wb') as f:
                f.write(make_elf(BIN_FUNCS))
            old = build.SYMBOLS
            build.SYMBOLS = os.path.join(t, 'symbols')
            try:
                p = build.write_symbols(full, full, '0.6.0', 'abc')
                self.assertTrue(p.endswith('shrugtv-0.6.0-abc.sym'))
                self.assertEqual(build.write_symbols(full, full, '0.6.0', 'abc'), p)   # same functions: fine
                with open(p, 'w') as f:
                    f.write('# old\nkept\n')
                with self.assertRaises(SystemExit):                 # one build ID, two binaries: stop
                    build.write_symbols(full, full, '0.6.0', 'abc')
                with open(p) as f:
                    self.assertEqual(f.read(), '# old\nkept\n')
                self.assertEqual(cr.find_map('0.6.0', 'abc', build.SYMBOLS), p)
                self.assertIsNone(cr.find_map('0.6.0', None, build.SYMBOLS))
            finally:
                build.SYMBOLS = old

    def test_find_map_is_exact(self):
        with tempfile.TemporaryDirectory() as t:
            dirty = os.path.join(t, 'shrugtv-0.6.0-48177b816f+20261210170316.sym')
            open(dirty, 'w').close()
            self.assertIsNone(cr.find_map('0.6.0', '48177b816f', t))       # a clean build is another binary
            self.assertEqual(cr.find_map('0.6.0', '48177b816f+20261210170316', t), dirty)
            self.assertIsNone(cr.find_map('0.6.0', '48177b81', t))         # no prefix match
            clean = os.path.join(t, 'shrugtv-0.6.0-48177b816f.sym')
            open(clean, 'w').close()
            self.assertEqual(cr.find_map('0.6.0', '48177b816f', t), clean)

    def test_build_id(self):
        old = build.git
        try:
            build.git = lambda *a: {'rev-parse': '48177b816f\n'}.get(a[0], '')
            self.assertEqual(build.build_id(), '48177b816f')
            self.assertEqual(build.build_id(no_id=True), '48177b816f-noid')
            self.assertEqual(build.build_id('0123456789abcdef'), '0123456789')
            seen = []
            build.git = lambda *a: seen.append(a) or ('rev' if a[0] == 'rev-parse' else ' M tools/build.py\n')
            self.assertRegex(build.build_id(), r'^rev\+\d{14}$')            # an open edit in tools/ counts
            self.assertEqual(seen[-1], ('status', '--porcelain'))           # the whole tree, not src/ pkg/
            self.assertRegex(build.build_id('0123456789ab', True), r'^0123456789\+\d{14}-noid$')
            self.assertEqual(seen[-1], ('status', '--porcelain', '--', 'tools'))
        finally:
            build.git = old


class CrashFile(unittest.TestCase):
    def test_parse_old(self):
        c = cr.parse_crash(OLD)
        self.assertEqual(c['head']['Version'], '0.6.0')
        self.assertNotIn('Build', c['head'])
        self.assertEqual([f['mod'].rsplit('/', 1)[-1] for f in c['frames']], ['shrugtv', 'libc.so.6', 'libcurl.so.4'])
        self.assertEqual(c['frames'][0]['abs'], 0x24fa14)
        self.assertIsNone(c['frames'][0]['off'])
        self.assertEqual(c['frames'][2]['off'], 0x32fe0)

    def test_old_file_resolves_the_library_frame(self):
        with tempfile.TemporaryDirectory() as t:
            lib = make_elf([('curl_multi_wakeup', 0x32f80, 0x5e), ('curl_multi_info_read', 0x32ff4, 0x40)],
                           e_type=3, vaddr=0x32e00, dynamic=True)
            with open(os.path.join(t, 'libcurl.so.4'), 'wb') as f:
                f.write(lib)
            out = cr.Resolver(cr.parse_crash(OLD), None, cr.dir_lib_loader(t)).report()
        self.assertIn('after curl_multi_wakeup+0x60 (ends at +0x5e: a function without a symbol)', out)
        self.assertIn('no Build line', out)
        self.assertIn('library offset 0x2df80 (no copy of the library', out)     # libc not given

    def test_new_file(self):
        c = cr.parse_crash(NEW)
        self.assertEqual(c['fault'], 0x109)
        self.assertEqual(c['regs']['lr'], 0xf6e00171)
        self.assertEqual(len(c['maps']), 2)
        smap = cr.SymMap.parse(cr.map_text(cr.Elf(make_elf(BIN_FUNCS)), '0.6.0', '48177b816f', '-'))
        with tempfile.TemporaryDirectory() as t:
            with open(os.path.join(t, 'libcurl.so.4.8.0'), 'wb') as f:
                f.write(make_elf(LIB_FUNCS, e_type=3, vaddr=0, dynamic=True))
            out = cr.Resolver(c, smap, cr.dir_lib_loader(t)).report()
        self.assertIn('build 48177b816f', out)
        self.assertIn('(NULL pointer + 0x109)', out)
        self.assertIn('-> on_signal+0xc', out)
        self.assertIn('-> after curl_multi_wakeup+0x60', out)
        self.assertIn('pc 0xf6e00160 -> libcurl.so.4.8.0(+0x160) after curl_multi_wakeup+0x60', out)
        self.assertIn('lr 0xf6e00171 -> libcurl.so.4.8.0(+0x170) after curl_multi_wakeup+0x70', out)

    def test_lib_dir_finds_the_soname_of_a_maps_path(self):
        self.assertEqual(cr.lib_names('libcurl.so.4.8.0'),
                         ['libcurl.so.4.8.0', 'libcurl.so.4.8', 'libcurl.so.4', 'libcurl.so'])
        self.assertEqual(cr.lib_names('libc.so.6'), ['libc.so.6', 'libc.so'])
        with tempfile.TemporaryDirectory() as t:
            with open(os.path.join(t, 'libcurl.so.4'), 'wb') as f:
                f.write(make_elf(LIB_FUNCS, e_type=3, vaddr=0, dynamic=True))
            out = cr.Resolver(cr.parse_crash(NEW), None, cr.dir_lib_loader(t)).report()
        self.assertIn('pc 0xf6e00160 -> libcurl.so.4.8.0(+0x160) after curl_multi_wakeup+0x60', out)
        out = cr.Resolver(cr.parse_crash(NEW), None, None).report()
        self.assertIn('libcurl.so.4.8.0(+0x160) (no copy of the library', out)

    def test_return_addresses_look_up_one_byte_earlier(self):
        # perform ends at 0x10180 + 0x30; a call as its last instruction returns to 0x101b0, already past its end,
        # where the next function would start; the frame must still name perform
        funcs = [('main', 0x10101, 0x20), ('perform', 0x10181, 0x30), ('next_fn', 0x101b1, 0x10)]
        smap = cr.SymMap.parse(cr.map_text(cr.Elf(make_elf(funcs)), '0.6.0', 'b', '-'))
        libc = make_elf([('__default_sa_restorer', 0x2df80, 0x8)], e_type=3, vaddr=0x2de00, dynamic=True)
        text = NEW.replace('shrugtv[0x1012c]', 'shrugtv[0x101b0]\n/x/shrugtv[0x101b0]', 1)
        text = text.replace('/usr/lib/libcurl.so.4(+0x160)[0xf6e00160]', '/x/shrugtv[0x101b0]')
        with tempfile.TemporaryDirectory() as t:
            with open(os.path.join(t, 'libc.so.6'), 'wb') as f:
                f.write(libc)
            out = cr.Resolver(cr.parse_crash(text), smap, cr.dir_lib_loader(t)).report()
        lines = [l.strip() for l in out.splitlines() if l.strip().startswith('->')]
        self.assertEqual(lines[0], '-> perform+0x30')                        # return address
        self.assertEqual(lines[1], '-> perform+0x30')
        self.assertEqual(lines[2], '-> __default_sa_restorer+0x0 (nearest export)')   # trampoline: exact
        self.assertEqual(lines[3], '-> next_fn+0x0')                         # interrupted instruction: exact

    def test_pie_binary_through_maps(self):
        smap = cr.SymMap.parse(cr.map_text(cr.Elf(make_elf(BIN_FUNCS, e_type=3, vaddr=0)), '1', 'b', '-'))
        self.assertEqual(smap.meta['type'], 'DYN')
        text = NEW.replace('shrugtv[0x1012c]', 'shrugtv[0x55500124]').replace(
            '00010000-00011000 r-xp 00000000 b3:16 1234       /media/developer/apps/usr/palm/applications/x/shrugtv',
            '55500000-55501000 r-xp 00000000 b3:16 1234       /media/developer/apps/usr/palm/applications/x/shrugtv')
        smap = cr.SymMap.parse(cr.map_text(cr.Elf(make_elf([('main', 0x101, 0x20), ('on_signal', 0x121, 0x40)],
                                                            e_type=3, vaddr=0)), '1', 'b', '-'))
        out = cr.Resolver(cr.parse_crash(text), smap, None).report()
        self.assertIn('-> on_signal+0x4', out)
        # a text segment whose file offset and link address differ (lld: offset 0x15ee50 at 0x17ee50)
        shifted = cr.SymMap.parse('# x type=DYN loads=0:0:1000,15ee50:17ee50:1000\n0017ee50 40 f\n')
        c = cr.parse_crash(text.replace('55500000-55501000 r-xp 00000000', '55500000-55501000 r-xp 0015ee50'))
        self.assertEqual(cr.Resolver(c, shifted).binary_addr(None, 0x55500010), 0x17ee60)


FREEZE = """Time: 2026-12-21T01:00:00Z
Version: 0.6.0
Build: 48177b816f
Device: LG webOS TV
Thread: main (shrugtv, tid 812)

Freeze: main thread busy for 5012 ms
Registers: r0=0x00000000 sp=0xbeff0000 lr=0x00010185 pc=0xf6e00160 cpsr=0x60000030
Scan: 0x00010125 0x000101a1 0x00010001

Maps:
00010000-00011000 r-xp 00000000 b3:16 1234       /media/developer/apps/usr/palm/applications/x/shrugtv
f6e00000-f6e01000 r-xp 00000000 b3:02 555        /usr/lib/libcurl.so.4.8.0
Freeze ended after 7300 ms
"""

ANDROID = """Time: 2026-12-21T02:00:00Z
Version: 0.6.0
Build: abc
Device: Android TV
Thread: worker (img, tid 4711)

Signal 11 (SIGSEGV)
Fault address: 0x00000000
Registers: r0=0x00000000 sp=0xbeff0000 lr=0xc0001131 pc=0xc0001100 cpsr=0x60000030
?[0xc0001131]
Scan: 0xc0001131

Maps:
c0000000-c0002000 r-xp 00000000 fd:00 99         /data/app/com.shrug.shrugtv.c/lib/arm/libmain.so
"""

WINDOWS = """Time: 2026-12-21T03:00:00Z
Version: 1.0.0
Build: w
Device: Windows PC
Thread: main (tid 9000)

Exception 0xc0000005 (ACCESS_VIOLATION)
Fault address: 0x00000000 (write)
Registers: rax=0x00000000 rsp=0x0000ba39ffeeb8 rip=0x7ff636b631e5
shrugtv.exe(+0x000b31e5) [0x7ff636b631e5]
Scan: 0x7ff636b631e5

Maps:
7ff636ab0000-7ff6371d5000 r-xp 00000000 00:00 0 shrugtv.exe
"""


class Records(unittest.TestCase):
    """: the file collects records; freezes, scans, Android and Windows."""

    def test_split_and_newest(self):
        text = '\n' + NEW + '\n' + FREEZE
        recs = cr.split_records(text)
        self.assertEqual(len(recs), 2)
        self.assertTrue(recs[0].startswith('Time: 2026-12-10'))
        c = cr.parse_crash(text)                    # the newest record
        self.assertEqual(c['signal'], 'Freeze: main thread busy for 5012 ms')
        self.assertEqual(c['scan'], [0x10125, 0x101a1, 0x10001])
        self.assertEqual(c['ended'], 'Freeze ended after 7300 ms')
        self.assertEqual(c['head']['Thread'], 'main (shrugtv, tid 812)')
        self.assertEqual(len(cr.split_records(OLD)), 1)
        self.assertEqual(cr.split_records(''), [])

    def test_freeze_scan_names_candidates(self):
        smap = cr.SymMap.parse(cr.map_text(cr.Elf(make_elf(BIN_FUNCS)), '0.6.0', '48177b816f', '-'))
        out = cr.Resolver(cr.parse_crash(FREEZE), smap).report()
        self.assertIn('Scan (stack words into the app\'s code: candidates', out)
        self.assertIn('0x00010125 -> shrugtv on_signal+0x4', out)       # Thumb bit cleared, looked up at -1
        self.assertIn('0x000101a1 -> shrugtv perform+0x20', out)
        self.assertIn('Freeze ended after 7300 ms (the app came back)', out)

    def test_android_bare_frame_through_maps(self):
        with tempfile.TemporaryDirectory() as t:
            with open(os.path.join(t, 'libmain.so'), 'wb') as f:
                f.write(make_elf([('on_click', 0x1101, 0x40)], e_type=3, vaddr=0, dynamic=True))
            out = cr.Resolver(cr.parse_crash(ANDROID), None, cr.dir_lib_loader(t)).report()
        self.assertIn('-> libmain.so(+0x1130) on_click+0x30 (nearest export)', out)
        self.assertIn('0xc0001131 -> libmain.so(+0x1130) on_click+0x30', out)

    def test_windows_modules(self):
        out = cr.Resolver(cr.parse_crash(WINDOWS)).report()
        self.assertIn('Exception 0xc0000005 (ACCESS_VIOLATION)', out)
        self.assertIn('Fault address 0x00000000 (NULL pointer + 0x0) (write)', out)
        self.assertIn('-> shrugtv.exe(+0xb31e5) (PE module', out)
        self.assertIn('rip 0x7ff636b631e5 -> shrugtv.exe(+0xb31e5) (PE module', out)
        self.assertIn('0x7ff636b631e5 -> shrugtv.exe(+0xb31e5)', out)        # no Thumb bit on x86-64

    def test_main_all(self):
        import contextlib
        import io
        with tempfile.TemporaryDirectory() as t:
            p = os.path.join(t, 'last_crash.txt')
            with open(p, 'w', encoding='utf-8') as f:
                f.write(NEW + '\n' + WINDOWS)
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                cr.main([p, '--all'])
            self.assertIn('== record 2 of 2', buf.getvalue())
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                cr.main([p])
            self.assertNotIn('== record', buf.getvalue())
            self.assertIn('ACCESS_VIOLATION', buf.getvalue())


def make_ipk(t, binary, app_id=cr.APP_ID):
    """A real .ipk through build.package() with OUT holding only the binary."""
    out, dist = os.path.join(t, 'native'), os.path.join(t, 'dist')
    os.makedirs(out)
    with open(os.path.join(out, 'shrugtv'), 'wb') as f:
        f.write(binary)
    old = build.OUT, build.DIST
    build.OUT, build.DIST = out, dist
    try:
        return build.package({'id': app_id, 'version': '0.6.0', 'main': 'shrugtv'})
    finally:
        build.OUT, build.DIST = old


def write_map(folder, build_id, sha, version='0.6.0'):
    os.makedirs(folder, exist_ok=True)
    path = os.path.join(folder, cr.map_name(version, build_id))
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(cr.map_text(cr.Elf(make_elf(BIN_FUNCS)), version, build_id, sha))
    return path


class LastingMaps(unittest.TestCase):
    """: the installed build's map outlives dist/."""

    def test_find_map_looks_in_dist_then_archive(self):
        with tempfile.TemporaryDirectory() as t:
            dist, arch = os.path.join(t, 'dist'), os.path.join(t, 'arch')
            a = write_map(arch, 'abc', 'ff')
            self.assertEqual(cr.find_map('0.6.0', 'abc', (dist, arch)), a)
            d = write_map(dist, 'abc', 'ff')
            self.assertEqual(cr.find_map('0.6.0', 'abc', (dist, arch)), d)
            self.assertIsNone(cr.find_map('0.6.0', 'abd', (dist, arch)))

    def test_ipk_binary_and_map_by_sha(self):
        with tempfile.TemporaryDirectory() as t:
            binary = make_elf(BIN_FUNCS) + b'shipped'
            ipk = make_ipk(t, binary)
            with open(ipk, 'rb') as f:
                self.assertEqual(cr.ipk_binary(f.read()), binary)
            sha = hashlib.sha256(binary).hexdigest()
            syms = os.path.join(t, 'symbols')
            write_map(syms, 'other', '00' * 32)
            mine = write_map(syms, 'mine+20261211', sha)
            self.assertEqual(cr.map_for_sha(sha, (syms,)), mine)
            self.assertIsNone(cr.map_for_sha('11' * 32, (syms,)))
            old = cr.SYMBOLS, cr.ARCHIVE
            cr.SYMBOLS, cr.ARCHIVE = syms, os.path.join(t, 'arch')
            try:
                self.assertEqual(install.find_symbols(ipk), (mine, sha))
            finally:
                cr.SYMBOLS, cr.ARCHIVE = old
            with self.assertRaises(ValueError):
                cr.ipk_binary(b'not an ar file')

    def test_archive_map_keeps_an_existing_copy(self):
        with tempfile.TemporaryDirectory() as t:
            src = write_map(os.path.join(t, 'dist'), 'abc', 'ff')
            arch = os.path.join(t, 'arch')
            dst = cr.archive_map(src, arch)
            self.assertEqual(build.read_bytes(dst), build.read_bytes(src))
            with open(dst, 'w') as f:
                f.write('kept')
            self.assertEqual(cr.archive_map(src, arch), dst)
            self.assertEqual(build.read_bytes(dst), b'kept')
            self.assertEqual(os.listdir(arch), [os.path.basename(src)])       # no .tmp left

    def test_tv_map_fetched_into_the_archive(self):
        with tempfile.TemporaryDirectory() as t:
            text = build.read_bytes(write_map(os.path.join(t, 'dist'), 'abc+1', 'ff'))
            arch, asked = os.path.join(t, 'arch'), []
            got = cr.tv_map('root@tv', '0.6.0', 'abc+1', lambda h, p: asked.append(p) or text, arch)
            self.assertEqual(asked, [cr.TV_SYMBOLS + '/shrugtv-0.6.0-abc+1.sym'])
            self.assertEqual(build.read_bytes(got), text)
            self.assertEqual(cr.find_map('0.6.0', 'abc+1', (arch,)), got)
            # a map of another build under that name, or none on the TV: nothing kept
            self.assertIsNone(cr.tv_map('root@tv', '0.6.0', 'abc', lambda h, p: text, os.path.join(t, 'a2')))

            def missing(h, p):
                raise OSError('no such file')
            self.assertIsNone(cr.tv_map('root@tv', '0.6.0', 'abc+1', missing, os.path.join(t, 'a3')))
            self.assertFalse(os.path.exists(os.path.join(t, 'a2')) or os.path.exists(os.path.join(t, 'a3')))

    def test_tv_put_map_command(self):
        with tempfile.TemporaryDirectory() as t:
            path = write_map(t, 'abc+20261211', 'ff')
            data = build.read_bytes(path)
            calls = []

            def run(argv, **kw):
                calls.append((argv, kw))
                return subprocess.CompletedProcess(argv, 0, ('%d\n' % len(kw['input'])).encode(), b'')
            self.assertEqual(install.tv_put_map('root@tv', path, run), len(data))
            argv, kw = calls[0]
            self.assertEqual(argv[:5], ['ssh', '-o', 'BatchMode=yes', '-o', 'ConnectTimeout=8'])
            self.assertEqual(argv[5], 'root@tv')
            self.assertEqual(kw['input'], data)
            cmd = argv[6]
            d = "'%s'" % cr.TV_SYMBOLS
            self.assertIn('mkdir -p %s && cat > %s/.shrugtv-0.6.0-abc+20261211.sym.tmp && mv -f' % (d, d), cmd)
            self.assertIn('rm -f "$f"', cmd)                                 # older maps go
            short = lambda argv, **kw: subprocess.CompletedProcess(argv, 0, b'12\n', b'')
            with self.assertRaises(OSError):                                 # a short copy is an error
                install.tv_put_map('root@tv', path, short)
            fail = lambda argv, **kw: subprocess.CompletedProcess(argv, 255, b'', b'refused')
            with self.assertRaises(OSError):
                install.tv_put_map('root@tv', path, fail)
            bad = os.path.join(t, "shrugtv-0.6.0-a'b.sym")
            open(bad, 'w').close()
            with self.assertRaises(ValueError):
                install.tv_put_map('root@tv', bad, run)


class DiskCare(unittest.TestCase):
    """: build/pc-* trees and a full drive."""

    def tree(self, base, name, age_days):
        out = os.path.join(base, name)
        for part in ('shots/walk', 'obj', 'tree/src', 'drawlog', '.zig', 'tests'):
            os.makedirs(os.path.join(out, part))
        with open(os.path.join(out, 'shots', 'walk', 'a.png'), 'wb') as f:
            f.write(b'x' * 1000)
        with open(os.path.join(out, 'shrugtv.exe'), 'wb') as f:
            f.write(b'exe')
        old = time.time() - age_days * 86400
        for folder, dirs, files in os.walk(out):
            for n in dirs + files:
                os.utime(os.path.join(folder, n), (old, old))
        os.utime(out, (old, old))
        return out

    def test_prune_only_idle_unlocked_trees(self):
        with tempfile.TemporaryDirectory() as t:
            idle = self.tree(t, 'pc-P40', 4)
            fresh = self.tree(t, 'pc-P20', 1)
            locked = self.tree(t, 'pc-P26', 5)
            lock = os.path.join(locked, '.lock')
            open(lock, 'w').close()
            then = time.time() - 5 * 86400
            os.utime(lock, (then, then))
            os.utime(locked, (then, then))                                  # idle too: only the lock keeps it
            other = self.tree(t, 'snap', 9)                                  # not a package tree
            touched = self.tree(t, 'pc-P06', 9)
            os.utime(touched)            # a hand cleanup set the folder's mtime: the entries still count
            freed = build.prune_pkg_trees(t)
            self.assertEqual(freed, 2000)
            self.assertEqual(os.listdir(touched), ['shrugtv.exe'])
            self.assertEqual(os.listdir(idle), ['shrugtv.exe'])               # no .lock left behind
            for kept in (fresh, locked, other):
                self.assertTrue(os.path.isfile(os.path.join(kept, 'shots', 'walk', 'a.png')), kept)
            self.assertEqual(build.prune_pkg_trees(t), 0)                     # nothing left to free

    def test_check_disk(self):
        self.assertGreater(build.check_disk(HERE, 0), 0)
        with self.assertRaises(SystemExit) as e:
            build.check_disk(HERE, 10 ** 9)
        self.assertIn('GB free', str(e.exception))


if __name__ == '__main__':
    unittest.main()
