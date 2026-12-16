#!/usr/bin/env python3
r"""Builds the native (C) ShrugTV for LG webOS and packs it as an .ipk, on Windows, without the webOS CLI.

  python tools/build.py [tv]               build/native/shrugtv and dist/com.shrug.shrugtv.webos_<version>_arm.ipk,
                                           plus the symbol map dist/symbols/shrugtv-<version>-<build>.sym
  python tools/build.py tv --head          the same from the HEAD snapshot (build/snap/<commit>/): no working-tree
                                           file of anyone, for a TV test while agents have open edits
  python tools/build.py tv --no-client-id  build without the Twitch client ID (the app then only shows a hint);
                                           without it a TV build stops when the ID is missing
  python tools/build.py tv --legacy        the tagged 0.6.x tree (tag legacy-0.6) with its own build -> dist/legacy/
  python tools/build.py pc [--no-run]      the PC test build: build/pc/shrugtv.exe from the same sources, started at
                                           once (no picture: media_desktop.c checks the playlist instead)
  python tools/build.py test [--only test_x,test_y]   the unit tests (tests/test_*.c) as Windows programs, run at once
                                           and side by side, each linked with tests/timeres.c (1 ms timer)
                                           (SHRUG_PC_OUT=<dir> puts a plain pc/drive build there instead of build/pc;
                                           a running build/pc/shrugtv.exe stops a plain build before it deletes)
  python tools/build.py win [--no-run|--pack]  the Windows app: the PC build with a picture,
                                           media_windows.c over libmpv, into build/win/; --pack: also the Chocolatey
                                           package dist/windows/shrugtv.<version>.nupkg
  python tools/build.py pc|test --pkg P20  isolated build of one package (docs/arch/ARCHITECTURE.md 6, 8): the HEAD
                                           snapshot (build/snap/<commit>/) plus only P20's working-tree files in
                                           build/pc-P20/tree/, output, Zig cache and the compiled objects (obj/,
                                           one per file content, reused by pc and test) in build/pc-P20/
  python tools/build.py pc|test|drive --pkg integrator   the same on the bare HEAD snapshot (no working-tree file of
                                           anyone), for the integrator and verifiers while agents have open edits
  python tools/build.py drive --pkg P20 [script.td]   runs tests/drive/P20/*.td against that build (testdrive,
                                           software renderer, SHRUG_FAKE_NOW, net replay from tests/net/<folder of
                                           the script>/); shots in build/pc-P20/shots/

  python tools/build.py pc|test --pkg P00b+P24   a combination: the files of all of them, in build/pc-P00b+P24/
                                           (ids sorted, every combination its own tree and lock)
  python tools/build.py test --pkg X --with-pc   also "pc --no-run" from the same tree and generators (one call,
                                           the pre-commit hook)
  ... --pkg X --skip-passed                skips "pc --no-run" or "test" when the same tree passed already
                                           (build/pass/<key>.<cmd>; key: HEAD, the package's file contents, tools/),
                                           for the pre-commit hook

Parallel agents: a package build holds build/pc-<pkg>/.lock (a second build of the same package waits); snapshots
are exported to a .tmp folder and renamed (retried; an equal one published first wins) and pruned to the newest 8.

Disk: every run first deletes the regenerable parts (shots/ drawlog/ data/ obj/ tree/ .zig/ tests/)
of package trees build/pc-* idle for PKG_IDLE_DAYS (3) days, under their .lock, and stops with a message when the
drive keeps less than 2 GB free (SHRUG_MIN_FREE_GB); drive deletes a script's old shots/ and drawlog/ before its run.

Sources: every src/**/*.c (the flat 0.6.x layout and src/<area>/ alike) with -I for each folder and for the generated
files; two .c or .h files with the same name anywhere below src/ fail the build. dev_*.c only go into the PC build.
Stub rule: src/stubs/<h>_stub.c is compiled only while none of its implementing files (first lines
"IMPLEMENTED-BY: a.c b.c", default <h>.c) exists. A file starting with "NEEDS-CONTRACT: x.h" is compiled only once the
contract header x.h (with its "CONTRACT v" banner) is in the tree. Generators: tools/gen_all.py into build/<out>/gen/
(never committed), the registry included (tools/gen_registry.py).

The PC build needs the SDL2, SDL2_ttf and SDL2_image MinGW packages (libsdl-org releases, the versions of the SDK) in
%LOCALAPPDATA%\webos-sdk\desktop and takes libcurl from Git for Windows at run time.

Needs the webOS SDK of openlgtv/buildroot-nc4 (arm-webos-linux-gnueabi, for its headers and libraries) and Zig as the
cross compiler, both in %LOCALAPPDATA%\webos-sdk (or WEBOS_SDK). The target is ARMv7 soft-float with glibc 2.12, the
oldest the SDK carries, so the binary runs on old and new TVs alike.

The Twitch client ID comes from the environment (TWITCH_CLIENT_ID; your own application at dev.twitch.tv) or from
tools/private.py and is compiled into the binary only; it never lands in the source tree. Libraries the TV may lack (SDL2_ttf, SDL2_image and what they need)
go into lib/ next to the binary, found through the rpath $ORIGIN/lib. libcurl is opened at run time (src/net.c).

Crash symbols: the TV binary is linked unstripped (build/shrugtv.unstripped) and its functions go
to dist/symbols/shrugtv-<version>-<build>.sym; strip_elf32 drops the non-allocated sections in Python to make the
shipped binary, and the build fails if a loadable byte differs between the two. <build> is the commit
(git rev-parse --short=10), "+<UTC stamp>" when the working tree has any open edit (with --head: when tools/ has one,
the rest comes from the snapshot), "-noid" with --no-client-id; it is compiled in (SHRUG_BUILD_ID) and crash.c writes
it as "Build:" into last_crash.txt, so tools/crash_resolve.py finds the map. An existing map is never overwritten: if
its functions differ, the build stops before the .ipk is written (one build ID, two binaries).
"""
import glob
import hashlib
import io
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SDK = os.environ.get('WEBOS_SDK') or os.path.join(os.environ.get('LOCALAPPDATA', ''), 'webos-sdk')
SYSROOT = os.path.join(SDK, 'arm-webos-linux-gnueabi_sdk-buildroot', 'arm-webos-linux-gnueabi', 'sysroot')
LIB = os.path.join(SYSROOT, 'usr', 'lib')
OUT = os.path.join(ROOT, 'build', 'native')
# SHRUG_PC_OUT moves the plain PC build (pc/test/drive without --pkg) elsewhere, e.g. while the developer's own
# build/pc/shrugtv.exe is running: the integrator then builds the working tree into build/pc-wt.
PC_OUT = os.path.join(ROOT, os.environ.get('SHRUG_PC_OUT') or os.path.join('build', 'pc'))
DESKTOP = os.path.join(SDK, 'desktop')
# Headers of FFmpeg 6.1 (the TV's libavformat.so.60), only for the declarations; the library is the TV's own
FFMPEG_INC = os.path.join(SDK, 'ffmpeg', 'ffmpeg-6.1.2')
DIST = os.path.join(ROOT, 'dist')
SYMBOLS = os.path.join(DIST, 'symbols')
UNSTRIPPED = os.path.join(ROOT, 'build', 'shrugtv.unstripped')   # outside OUT: OUT is packed whole
# Libraries every webOS TV has; everything else the binary needs is shipped in lib/
ON_TV = ('libc.so', 'libm.so', 'libdl.so', 'libpthread.so', 'librt.so', 'libgcc_s.so', 'libstdc++.so', 'ld-linux',
         'libSDL2-2.0.so', 'libz.so', 'libglib-2.0.so', 'libluna-service2.so', 'libpbnjson_c.so', 'libGLESv2.so',
         'libEGL.so', 'libcurl.so', 'libpthread', 'libgthread', 'libgobject', 'libgio', 'libgmodule', 'libPmLogLib',
         'libpcre', 'libffi', 'libmount', 'libblkid', 'libselinux', 'libuuid', 'libcrypto', 'libssl')
CA_BUNDLES = ['C:/Program Files/Git/usr/ssl/certs/ca-bundle.crt', '/usr/ssl/certs/ca-bundle.crt',
              '/etc/ssl/certs/ca-certificates.crt']


def zig():
    found = glob.glob(os.path.join(SDK, 'zig-*', 'zig.exe')) + glob.glob(os.path.join(SDK, 'zig-*', 'zig'))
    if not found:
        sys.exit('zig not found in ' + SDK)
    return found[0]


def real(name):
    """The real file of a library: the tarball's symlinks are missing on Windows, so take the longest version."""
    hits = sorted(glob.glob(os.path.join(LIB, name + '*')), key=len)
    hits = [h for h in hits if not h.endswith('.la') and not h.endswith('.a')]
    if not hits:
        sys.exit('library missing in the SDK: ' + name)
    return hits[-1]


def elf_info(path):
    """(soname, [needed]) of a 32-bit little-endian ELF shared object."""
    d = open(path, 'rb').read()
    shoff, = struct.unpack_from('<I', d, 0x20)
    shentsize, shnum = struct.unpack_from('<HH', d, 0x2E)
    secs = [struct.unpack_from('<IIIIIIIIII', d, shoff + i * shentsize) for i in range(shnum)]
    dyn = next((s for s in secs if s[1] == 6), None)  # SHT_DYNAMIC
    if not dyn:
        return None, []
    strtab = secs[dyn[6]]  # sh_link
    def s(off):
        start = strtab[4] + off
        return d[start:d.index(b'\0', start)].decode()
    soname, needed = None, []
    for i in range(dyn[5] // 8):
        tag, val = struct.unpack_from('<iI', d, dyn[4] + i * 8)
        if tag == 0:
            break
        if tag == 1:
            needed.append(s(val))
        elif tag == 14:
            soname = s(val)
    return soname, needed


def elf_symbols(path):
    """(undefined, defined) names of the dynamic symbol table of a 32-bit little-endian ELF file."""
    d = open(path, 'rb').read()
    shoff, = struct.unpack_from('<I', d, 0x20)
    shentsize, shnum = struct.unpack_from('<HH', d, 0x2E)
    secs = [struct.unpack_from('<IIIIIIIIII', d, shoff + i * shentsize) for i in range(shnum)]
    undefined, defined = set(), set()
    for sec in secs:
        if sec[1] != 11:  # SHT_DYNSYM
            continue
        strtab = secs[sec[6]]
        for off in range(sec[4], sec[4] + sec[5], 16):
            name, _, _, _, _, shndx = struct.unpack_from('<IIIBBH', d, off)
            if name:
                start = strtab[4] + name
                (undefined if shndx == 0 else defined).add(d[start:d.index(b'\0', start)].decode())
    return undefined, defined


# SDL functions newer than the TV's SDL 2.0.14 that a shipped library needs: the binary defines and exports them, so
# the dynamic linker finds them there first. No export flag is needed (Zig has none): the linker
# exports a definition of the binary that a linked library (here SDL2_image) refers to. check_tv_symbols() verifies it.
# Our own code avoids such functions instead.
TV_SDL_COMPAT = {
    'SDL_roundf': 'float SDL_roundf(float x) { return roundf(x); }',  # SDL_image 2.8 (nanosvg), SDL 2.0.16+
}
TV_SDL_EXPORTS = os.path.join(HERE, 'tv_exports', 'libSDL2.txt')


def check_tv_symbols():
    """Refuses the package if the binary or a shipped library needs an SDL_ symbol the TV's SDL 2.0.14 lacks and the
    binary does not export itself: the app would die before main() with 'undefined symbol'."""
    with open(TV_SDL_EXPORTS, encoding='utf-8') as f:
        on_tv = {l.strip() for l in f if l.strip() and not l.startswith('#')}
    own = elf_symbols(os.path.join(OUT, 'shrugtv'))[1]
    missing = []
    for path in [os.path.join(OUT, 'shrugtv')] + sorted(glob.glob(os.path.join(OUT, 'lib', '*'))):
        for name in sorted(elf_symbols(path)[0]):
            if name.startswith('SDL_') and name not in on_tv and name not in own:
                missing.append('%s needs %s' % (os.path.basename(path), name))
    if missing:
        sys.exit("the TV's SDL 2.0.14 lacks:\n  " + '\n  '.join(missing) +
                 '\navoid the call, or add it to TV_SDL_COMPAT in tools/build.py')


def client_id():
    if os.environ.get('TWITCH_CLIENT_ID'):
        return os.environ['TWITCH_CLIENT_ID']
    try:
        import private                  # the private workspace only
    except ImportError:
        return ''
    return private.secret('TWITCH_CLIENT_ID')


class Ctx:
    """One build: the source tree it compiles, where its output goes, the generated files, the package."""

    def __init__(self, target, pkg=None, tree=None, out=None):
        self.target, self.pkg = target, pkg
        self.windows = False                  # the Windows app (cmd win): the PC build with a picture
        self.tree = tree or ROOT
        self.out = out or (OUT if target == 'tv' else PC_OUT)
        self.gen = os.path.join(ROOT, 'build', 'tv-gen') if target == 'tv' and not pkg else \
            os.path.join(self.out, 'gen')
        self.src = os.path.join(self.tree, 'src')

    def env(self):
        env = dict(os.environ)
        if self.pkg:
            env['ZIG_LOCAL_CACHE_DIR'] = os.path.join(self.out, '.zig')
        return env


CC_TIMEOUT = 120              # s per compiler call (an object, a link); the TV binary in one call gets CC_TIMEOUT_TV
CC_TIMEOUT_TV = 400           # the whole TV binary took 34-40 s on this PC (2026-12-11)


def run_cc(cmd, env, timeout=CC_TIMEOUT):
    """subprocess.run for zig: a call that hangs is killed with its whole tree and tried once more. On 2026-12-11 a
    zig clang stood 17 minutes at 0 s CPU and the build waited without a word."""
    for attempt in (1, 2):
        p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
        try:
            out, err = p.communicate(timeout=timeout)
            return subprocess.CompletedProcess(cmd, p.returncode, out, err)
        except subprocess.TimeoutExpired:
            if os.name == 'nt':
                subprocess.run(['taskkill', '/F', '/T', '/PID', str(p.pid)], capture_output=True)
            else:
                p.kill()
            try:
                p.communicate(timeout=15)
            except subprocess.TimeoutExpired:
                pass
            src = next((a for a in cmd if a.endswith('.c')), cmd[-1])
            print('build: compiler call for %s hung for %d s, killed%s' % (os.path.basename(src), timeout,
                  ', trying once more' if attempt == 1 else ''), file=sys.stderr)
    return subprocess.CompletedProcess(cmd, 1, '', 'build: compiler call timed out twice\n')


def git(*args, binary=False):
    r = subprocess.run(['git', '-C', ROOT] + list(args), capture_output=True)
    if r.returncode:
        sys.exit('git %s: %s' % (' '.join(args), r.stderr.decode(errors='replace').strip()))
    return r.stdout if binary else r.stdout.decode('utf-8')


SNAP_KEEP = 8                 # newest snapshots kept in build/snap/
SNAP_MIN_AGE = 30 * 60        # s: an older one is deleted only when nobody can still be copying it


def publish_dir(tmp, final):
    """Moves the finished folder tmp to final. Several agents build at once (ARCHITECTURE.md 8.3): when another one
    published final first, os.replace fails on Windows (the target exists) - its copy is equal, so ours is dropped.
    A rename right after the extraction can also fail with "access denied" while a scanner still holds one of the new
    files (measured 2026-12-01 with a single build), so it is retried for up to 20 s."""
    for attempt in range(40):
        try:
            os.replace(tmp, final)
            return
        except OSError:
            if os.path.isdir(final):
                shutil.rmtree(tmp, ignore_errors=True)
                return
            if attempt == 39:
                raise
            time.sleep(0.5)


def prune_snapshots(keep):
    """Deletes all but the newest SNAP_KEEP snapshots (and left-over .tmp folders) once they are SNAP_MIN_AGE old;
    a snapshot is only read while a build copies it into its tree, which takes seconds."""
    base = os.path.join(ROOT, 'build', 'snap')
    try:
        entries = [os.path.join(base, n) for n in os.listdir(base)]
    except OSError:
        return
    entries.sort(key=lambda p: os.path.getmtime(p) if os.path.exists(p) else 0, reverse=True)
    now = time.time()
    done = [p for p in entries if '.tmp' not in os.path.basename(p)][:SNAP_KEEP]
    for p in entries:
        if p in done or os.path.basename(p) == keep:
            continue
        try:
            if now - os.path.getmtime(p) > SNAP_MIN_AGE:
                shutil.rmtree(p, ignore_errors=True)
        except OSError:
            pass


PKG_IDLE_DAYS = 3             # a package tree unused that long loses its regenerable parts
PKG_PRUNE = ('shots', 'drawlog', 'data', 'obj', 'tree', '.zig', 'tests')   # all rebuilt by the next build
MIN_FREE_GB = float(os.environ.get('SHRUG_MIN_FREE_GB') or 2)


def tree_used(out):
    """When a package tree was last built: the newest mtime of its top-level entries (a build recreates tree/ and
    the .exe, a drive run creates its shots/<script>). Not the folder's own mtime: deleting an entry sets it, and
    the hand cleanup of 2026-12-10 made trees of 2026-12-01 look fresh (measured on pc-P06)."""
    times = []
    for name in os.listdir(out):
        if name == '.lock':
            continue
        try:
            times.append(os.path.getmtime(os.path.join(out, name)))
        except OSError:
            pass
    return max(times) if times else os.path.getmtime(out)


def prune_pkg_trees(base=None, idle_days=PKG_IDLE_DAYS, now=None):
    """Deletes PKG_PRUNE in every build/pc-* idle for idle_days (45 trees grew to 15 GB, 2026-12-10,
). Each tree is taken under its own .lock (O_EXCL, never waiting): a running build of it is
    skipped. Returns the bytes freed."""
    base = base or os.path.join(ROOT, 'build')
    now = now or time.time()
    freed = 0
    for out in sorted(glob.glob(os.path.join(base, 'pc-*'))):
        try:
            if not os.path.isdir(out) or now - tree_used(out) < idle_days * 86400:
                continue
            parts = [os.path.join(out, n) for n in PKG_PRUNE if os.path.isdir(os.path.join(out, n))]
            if not parts:
                continue
            lock = os.path.join(out, '.lock')
            fd = os.open(lock, os.O_CREAT | os.O_EXCL | os.O_WRONLY)
        except OSError:
            continue                  # vanished, or locked by a build that runs (or died: PkgLock clears that)
        try:
            os.write(fd, ('%d %d\n' % (os.getpid(), now)).encode())
            os.close(fd)
            for p in parts:
                for folder, _, files in os.walk(p):
                    for f in files:
                        try:
                            freed += os.path.getsize(os.path.join(folder, f))
                        except OSError:
                            pass
                shutil.rmtree(p, ignore_errors=True)
        finally:
            try:
                os.remove(lock)
            except OSError:
                pass
    return freed


def check_disk(path=ROOT, min_gb=None):
    """Stops before building when the drive keeps less than min_gb free: on 2026-12-10 a commit died with
    "No space left on device" at 15 MB free."""
    min_gb = MIN_FREE_GB if min_gb is None else min_gb
    free = shutil.disk_usage(path).free
    if free < min_gb * 1024 ** 3:
        sys.exit('build: only %.2f GB free on the drive of %s, %g GB needed. Free space first (old build/pc-*/ '
                 'trees, dist/), or lower SHRUG_MIN_FREE_GB' % (free / 1024 ** 3, path, min_gb))
    return free


def snapshot(rev='HEAD'):
    """build/snap/<commit>/: the committed tree of rev, exported once per commit and only read afterwards. The commit
    is resolved once, so a commit of another agent in the meantime changes nothing for this build."""
    commit = git('rev-parse', rev + '^{commit}').strip()
    snap = os.path.join(ROOT, 'build', 'snap', commit)
    if not os.path.isdir(snap):
        tmp = snap + '.tmp%d' % os.getpid()
        shutil.rmtree(tmp, ignore_errors=True)
        data = git('archive', '--format=tar', commit, binary=True)
        try:
            with tarfile.open(fileobj=io.BytesIO(data)) as tar:
                tar.extractall(tmp)
            publish_dir(tmp, snap)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)      # nothing left when another build published first
        prune_snapshots(commit)
    os.utime(snap)            # newest use first for prune_snapshots
    return commit, snap


def pid_alive(pid):
    """True while a process with that id runs (or cannot be asked). Never os.kill(pid, 0): on Windows that ends it."""
    if pid <= 0:
        return False
    if os.name == 'nt':
        import ctypes
        k = ctypes.windll.kernel32
        h = k.OpenProcess(0x1000, False, pid)          # PROCESS_QUERY_LIMITED_INFORMATION
        if not h:
            return ctypes.GetLastError() == 5            # access denied: it exists
        code = ctypes.c_ulong()
        ok = k.GetExitCodeProcess(h, ctypes.byref(code))
        k.CloseHandle(h)
        return not ok or code.value == 259              # STILL_ACTIVE
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


def lock_owner(path):
    try:
        with open(path, encoding='ascii', errors='replace') as f:
            return int(f.read().split()[0])
    except (OSError, ValueError, IndexError):
        return 0


def pkg_ids(pkg):
    """The package ids of "P24+P00b" in a fixed order, so both spellings share one tree and one lock."""
    return sorted(set(pkg.split('+')))


def pkg_out(pkg):
    """build/pc-<pkg>, for a combination build/pc-<ids sorted>+...: every combination has its own tree and lock. All of
    them shared build/pc-multi, so five parallel agents waited for each other's pre-commit run
    (2-3 min each, 2026-12-11). Lock and tree must sit in the same folder: when they did not, two
    combinations emptied each other's tree mid-build. Idle trees are pruned like the package trees (prune_pkg_trees)."""
    return os.path.join(ROOT, 'build', 'pc-' + '+'.join(pkg_ids(pkg)))


PASS_DIR = os.path.join(ROOT, 'build', 'pass')
PASS_KEEP_DAYS = 3


def tools_digest():
    """The generators and build scripts in tools/ shape the binary and the tests, and they come from the working tree
    in every build (gen_all.py, build.py itself)."""
    h = hashlib.sha256()
    for f in sorted(glob.glob(os.path.join(HERE, '*.py')) + [os.path.join(HERE, 'packages.json')]):
        h.update(os.path.basename(f).encode() + b'\0')
        with open(f, 'rb') as fh:
            h.update(hashlib.sha256(fh.read()).digest())
    return h.hexdigest()


def tree_key(commit, pkg, files, removed):
    """The key of one package build: HEAD, the package, the bytes of every overlaid file (files: rel -> path to read),
    the removed paths and tools/. Same key, same tree, same result."""
    h = hashlib.sha256(('%s\0%s\0%s\0' % (commit, '+'.join(pkg_ids(pkg)), tools_digest())).encode())
    for rel in sorted(files):
        with open(files[rel], 'rb') as fh:
            h.update(rel.encode() + b'\0' + hashlib.sha256(fh.read()).digest())
    for rel in sorted(removed):
        h.update(b'-' + rel.encode() + b'\0')
    return h.hexdigest()[:32]


def pkg_overlay(pkg, commit):
    """The working-tree files of pkg that go over the HEAD snapshot (rel paths), and its committed files that are gone."""
    mine = pkg_matcher(pkg)
    files = [rel for rel in git('ls-files', '-co', '--exclude-standard').splitlines()
             if mine(rel) and os.path.isfile(os.path.join(ROOT, rel))]
    removed = [rel for rel in git('ls-tree', '-r', '--name-only', commit).splitlines()
               if mine(rel) and not os.path.exists(os.path.join(ROOT, rel))]
    return files, removed


def current_key(pkg):
    """tree_key of what a build of pkg would take right now, without copying anything."""
    commit = git('rev-parse', 'HEAD').strip()
    files, removed = pkg_overlay(pkg, commit)
    return tree_key(commit, pkg, {rel: os.path.join(ROOT, rel) for rel in files}, removed)


def pass_mark(key, cmd):
    return os.path.join(PASS_DIR, '%s.%s' % (key, cmd))


def record_pass(key, cmd):
    """Marks a passed "pc --no-run" or "test" of a package tree. The pre-commit hook asks for it (--skip-passed): an
    agent tests its package and commits right after, and the hook built and tested the same tree a second time, about
    3 min per commit. Marks older than PASS_KEEP_DAYS are deleted."""
    os.makedirs(PASS_DIR, exist_ok=True)
    with open(pass_mark(key, cmd), 'w', encoding='ascii') as f:
        f.write('%d\n' % time.time())
    now = time.time()
    for m in os.listdir(PASS_DIR):
        try:
            if now - os.path.getmtime(os.path.join(PASS_DIR, m)) > PASS_KEEP_DAYS * 86400:
                os.remove(os.path.join(PASS_DIR, m))
        except OSError:
            pass


class PkgLock:
    """build/pc-<pkg>/.lock: one build per package output at a time. The agent, its verifier and the pre-commit hook
    may build the same package at once; both would delete and refill build/pc-<pkg>/tree. The second one waits."""

    def __init__(self, out, wait_s=900, stale_s=1800):
        self.path = os.path.join(out, '.lock')
        self.wait_s, self.stale_s = wait_s, stale_s
        os.makedirs(out, exist_ok=True)

    def __enter__(self):
        t0, said = time.time(), False
        while True:
            try:
                fd = os.open(self.path, os.O_CREAT | os.O_EXCL | os.O_WRONLY)
                os.write(fd, ('%d %d\n' % (os.getpid(), time.time())).encode())
                os.close(fd)
                return self
            except FileExistsError:
                try:
                    age = time.time() - os.path.getmtime(self.path)
                except OSError:
                    continue
                owner = lock_owner(self.path)
                # an aborted build leaves its lock behind: a dead owner frees it at once; a
                # lock without a readable pid yet (being written) waits as before
                dead = owner and not pid_alive(owner)
                if dead:
                    print('build: removing the lock of a build that ended (pid %d): %s' % (owner, shown(self.path, ROOT)))
                    try:
                        os.remove(self.path)
                    except OSError:
                        pass
                    continue
                if age > self.stale_s:
                    print('build: removing a stale lock (%d s old): %s' % (age, shown(self.path, ROOT)))
                    try:
                        os.remove(self.path)
                    except OSError:
                        pass
                    continue
                if time.time() - t0 > self.wait_s:
                    sys.exit('build: %s is held by another build for %d s' % (shown(self.path, ROOT), age))
                if not said:
                    print('build: another build of this package is running, waiting (%s)' % shown(self.path, ROOT))
                    said = True
                time.sleep(2)

    def __exit__(self, *exc):
        try:
            os.remove(self.path)
        except OSError:
            pass


def pkg_matcher(pkg):
    """rel -> True for the paths owned by pkg ("P00b+P24": by any of them); the integrator owns none."""
    if pkg == 'integrator':
        # The integrator owns no package files; its build is the bare HEAD snapshot, i.e. what is committed, without
        # any agent's working-tree files (owners.py and precommit.py know "integrator" as well).
        return lambda rel: False
    sys.path.insert(0, HERE)
    import owners
    # "P00b+P24": one build for a commit across packages, the files of all of them
    pkgs = owners.load()
    ids = pkg_ids(pkg)
    for i in ids:
        if i not in pkgs:
            sys.exit('unknown package %s (tools/packages.json)' % i)
    found = [owners.matcher(sum(owners.patterns(pkgs, i), [])) for i in ids]
    return lambda rel: any(m(rel) for m in found)


def package_tree(pkg):
    """build/pc-<pkg>/tree: the HEAD snapshot plus only <pkg>'s working-tree files (added, changed, deleted), so a
    half-written file of another agent never enters this build. ctx.key is tree_key of the copies, i.e. of exactly
    what is built."""
    commit, snap = snapshot()
    out = pkg_out(pkg)
    tree = os.path.join(out, 'tree')
    if os.path.exists(tree):
        shutil.rmtree(tree)
    shutil.copytree(snap, tree)
    files, removed = pkg_overlay(pkg, commit)
    for rel in files:
        dst = os.path.join(tree, rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(os.path.join(ROOT, rel), dst)
    for rel in removed:
        os.remove(os.path.join(tree, rel))
    print('tree %s: HEAD %s + %d file(s) of %s, %d removed' % (os.path.relpath(tree, ROOT), commit[:8], len(files),
                                                              pkg, len(removed)))
    ctx = Ctx('pc', pkg, tree, out)
    ctx.key = tree_key(commit, pkg, {rel: os.path.join(tree, rel) for rel in files}, removed)
    return ctx


def shown(path, base):
    """path relative to base for messages; as given when it lies on another drive (relpath raises ValueError)."""
    try:
        return os.path.relpath(path, base)
    except ValueError:
        return path


def all_sources(src):
    """Every .c below src (the flat src/*.c of 0.6.x and the src/<area>/ layout alike). Basenames of .c and .h files
    must be unique, so "#include \"theme.h\"" and the tests/test_<m>.c -> <m>.c rule keep working."""
    files, seen = [], {}
    for f in sorted(glob.glob(os.path.join(src, '**', '*.[ch]'), recursive=True)):
        b = os.path.basename(f)
        if b in seen:
            sys.exit('duplicate source file name %s: %s and %s' % (b, os.path.relpath(seen[b], src),
                                                                    os.path.relpath(f, src)))
        seen[b] = f
        if f.endswith('.c'):
            files.append(f)
    return files


def head_lines(path, n=4):
    with open(path, encoding='utf-8', errors='replace') as f:
        return ''.join(f.readline() for _ in range(n))


def contracts(src):
    """Headers below src that carry a frozen contract banner ("CONTRACT v<n>"), by basename."""
    out = set()
    for h in glob.glob(os.path.join(src, '**', '*.h'), recursive=True):
        if re.search(r'CONTRACT v\d', head_lines(h, 3)):
            out.add(os.path.basename(h))
    return out


def needs_met(path, have):
    """A file starting with "NEEDS-CONTRACT: a.h b.h" is built only once those contract headers are in the tree
    (generated tables, netreplay.c, tests of contract modules) - the stub rule applied to the other side."""
    m = re.search(r'NEEDS-CONTRACT:[ \t]*([\w. ]+?)[ \t]*(?:\*/|$)', head_lines(path), re.M)
    return not m or all(h in have for h in m.group(1).split())


def select_sources(ctx):
    """The .c files of a build: src/**/*.c without the other target's files, with the stub rule (src/stubs/<h>_stub.c
    only while none of its implementing files exists; they are named in its first lines as
    "IMPLEMENTED-BY: a.c b.c", default <h>.c) and the NEEDS-CONTRACT rule, plus the generated .c files."""
    leave = ('media_webos.c', 'hlsbridge.c') if ctx.target == 'pc' else ('media_desktop.c',)
    if ctx.windows:
        leave += ('media_desktop.c',)         # media_windows.c plays (it is empty in every other build)
    else:
        leave += ('hlsbridge_windows.c',)     # or the stub would give way to an empty file
    files = [f for f in all_sources(ctx.src) if os.path.basename(f) not in leave and
             (ctx.target == 'pc' or not os.path.basename(f).startswith('dev_'))]
    stubs = [f for f in files if f.endswith('_stub.c')]
    real = {os.path.basename(f) for f in files if f not in stubs}
    keep = []
    for f in files:
        if f in stubs:
            m = re.search(r'IMPLEMENTED-BY:\s*([\w. ]+?)\s*\*/', head_lines(f))
            impl = m.group(1).split() if m else [os.path.basename(f)[:-len('_stub.c')] + '.c']
            if any(i in real for i in impl):
                continue
        keep.append(f)
    have = contracts(ctx.src)
    keep += sorted(glob.glob(os.path.join(ctx.gen, '*.c')))
    return [f for f in keep if needs_met(f, have)]


def generate(ctx, files):
    """Runs the generators (gen_all.py of the tree) into ctx.gen; build/<out>/gen is never committed."""
    os.makedirs(ctx.gen, exist_ok=True)
    listing = os.path.join(ctx.gen, '.sources')
    with open(listing, 'w', encoding='utf-8') as f:
        f.write('\n'.join(x for x in files if not x.startswith(ctx.gen)) + '\n')
    r = subprocess.run([sys.executable, os.path.join(ctx.tree, 'tools', 'gen_all.py'), '--tree', ctx.tree,
                        '--out', ctx.gen, '--target', ctx.target, '--sources', listing], cwd=ctx.tree)
    if r.returncode:
        sys.exit('generators failed')


def prepare(ctx):
    """Generated files first (the registry scans the final source list), then the list with the gen/*.c. Once per ctx:
    test --with-pc builds the program and the tests from one tree."""
    if getattr(ctx, 'prepared', None) is not None:
        return ctx.prepared
    # A generator that left the tree must not leave its output behind. The stamps go too: gen_all.py skips a group
    # whose stamp matches its inputs, and would then not write the .c files deleted here (2026-12-01: every second
    # build of a kept gen dir - tv-gen, pc-<pkg>/gen - failed to link once the contract headers made them compile).
    # Only then: wiping on every run threw the stamps away and ran all generators each time, 3.4 s per call, twice
    # per commit.
    tools = os.path.join(ctx.tree, 'tools')
    names = '\n'.join(sorted(n for n in os.listdir(tools) if n.startswith('gen_') and n.endswith('.py')))
    manifest = os.path.join(ctx.gen, '.generators')
    if read_bytes(manifest) != names.encode():
        for f in glob.glob(os.path.join(ctx.gen, '*.c')) + glob.glob(os.path.join(ctx.gen, '.stamp_*')):
            os.remove(f)
        os.makedirs(ctx.gen, exist_ok=True)
        with open(manifest, 'w', encoding='utf-8', newline='') as f:
            f.write(names)
    generate(ctx, select_sources(ctx))
    ctx.prepared = select_sources(ctx)
    return ctx.prepared


def include_flags(ctx):
    """-I for src/ and every folder below it (headers are included by their bare name), then the generated files."""
    dirs = [ctx.src] + sorted(d for d, _, _ in os.walk(ctx.src) if d != ctx.src)
    flags = []
    for d in dirs + [ctx.gen]:
        flags += ['-I', d]
    return flags


def tv_compat(ctx):
    """gen/tv_compat.c with the TV_SDL_COMPAT functions, written after prepare(). prepare() keeps gen/*.c since
, so the one of the last TV build is still there: the link line leaves that one out, or
    SDL_roundf is defined twice."""
    path = os.path.join(ctx.gen, 'tv_compat.c')
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write("/* generated by tools/build.py: SDL functions the TV's SDL 2.0.14 lacks */\n"
                '#include <math.h>\n' + ''.join(c + '\n' for c in TV_SDL_COMPAT.values()))
    return path


def build_id(commit=None, no_id=False):
    """The commit (10 hex digits); "+<UTC stamp>" when an open edit can reach the binary, so two such builds of one
    commit keep apart; "-noid" for a build without the client ID (its strings, and so .text, sit elsewhere).
    Any open or untracked file counts, not only src/ and pkg/: tools/build.py (TV_SDL_COMPAT, flags) and the
    generators in tools/ shape the binary as well. commit: a snapshot's commit (--head: src/ and pkg/ come from the
    snapshot, tools/ still from the working tree)."""
    head = commit[:10] if commit else git('rev-parse', '--short=10', 'HEAD').strip()
    dirty = git('status', '--porcelain', *(('--', 'tools') if commit else ())).strip()
    return head + ('+' + time.strftime('%Y%m%d%H%M%S', time.gmtime()) if dirty else '') + ('-noid' if no_id else '')


def strip_elf32(full, out):
    """Strips a 32-bit little-endian ELF in Python: keeps every allocated section (and .ARM.attributes) byte for byte
    and drops the rest (.symtab, .strtab, debug info, .comment), with a new .shstrtab and section table at the end.
    Neither `zig objcopy --strip-all` ("unimplemented" for this ARM ELF, Zig 0.17.1) nor a second link with -s
    (its .text came out 12 bytes shorter, every address behind it moved; measured 2026-12-10) gives the binary the
    symbol map was read from."""
    d = read_bytes(full)
    shoff, = struct.unpack_from('<I', d, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', d, 0x2E)
    secs = [list(struct.unpack_from('<IIIIIIIIII', d, shoff + i * shentsize)) for i in range(shnum)]
    names = secs[shstrndx]

    def name(sec):
        start = names[4] + sec[0]
        return d[start:d.index(b'\0', start)]
    keep = [0] + [i for i in range(1, shnum) if secs[i][2] & 0x2 or secs[i][1] == 0x70000003]  # SHF_ALLOC, ARM attrs
    new_index = {old: new for new, old in enumerate(keep)}
    end = max([0x34 + 0x20 * struct.unpack_from('<H', d, 0x2C)[0]] +
              [secs[i][4] + secs[i][5] for i in keep if i and secs[i][1] != 8])   # SHT_NOBITS takes no file bytes
    body = bytearray(d[:end])
    strtab, table = bytearray(b'\0'), []
    for i in keep:
        sec = list(secs[i])
        if i:
            sec[0] = len(strtab)
            strtab += name(secs[i]) + b'\0'
            sec[6] = new_index.get(sec[6], 0)                       # sh_link
            if sec[1] in (4, 9) or sec[2] & 0x40:                  # REL/RELA or SHF_INFO_LINK: sh_info is an index
                sec[7] = new_index.get(sec[7], 0)
        table.append(sec)
    table.append([len(strtab), 3, 0, 0, 0, 0, 0, 0, 1, 0])        # the new .shstrtab
    strtab += b'.shstrtab\0'
    table[-1][4], table[-1][5] = len(body), len(strtab)
    body += strtab
    body += b'\0' * (-len(body) % 4)
    struct.pack_into('<I', body, 0x20, len(body))
    struct.pack_into('<HH', body, 0x30, len(table), len(table) - 1)
    for sec in table:
        body += struct.pack('<IIIIIIIIII', *sec)
    with open(out, 'wb') as f:
        f.write(bytes(body))
    os.chmod(out, 0o755)


def same_load(full, out):
    """Refuses a stripped binary whose loadable bytes differ from the unstripped one: the map's addresses must hold
    for the shipped binary."""
    sys.path.insert(0, HERE)
    import crash_resolve
    a, b = bytearray(read_bytes(full)), bytearray(read_bytes(out))
    for x in (a, b):                    # the section table's place and size (e_shoff, e_shnum, e_shstrndx) may differ
        x[0x20:0x24] = x[0x30:0x34] = b'\0' * 4
    ea, eb = crash_resolve.Elf(a), crash_resolve.Elf(b)
    if [(v, n) for _, v, n in ea.loads] != [(v, n) for _, v, n in eb.loads] or \
            any(a[oa:oa + n] != b[ob:ob + n] for (oa, _, n), (ob, _, _) in zip(ea.loads, eb.loads)):
        sys.exit('strip changed a loadable segment of the binary')


def write_symbols(full, stripped, version, bid):
    """dist/symbols/shrugtv-<version>-<build>.sym from the unstripped binary. An existing map stays untouched; if its
    functions differ, two binaries share one build ID and a crash would resolve to wrong names: the build stops."""
    sys.path.insert(0, HERE)
    import crash_resolve
    os.makedirs(SYMBOLS, exist_ok=True)
    path = os.path.join(SYMBOLS, crash_resolve.map_name(version, bid))
    elf = crash_resolve.Elf(read_bytes(full))
    sha = hashlib.sha256(read_bytes(stripped)).hexdigest()
    text = crash_resolve.map_text(elf, version, bid, sha)
    if os.path.exists(path):
        with open(path, encoding='utf-8') as f:
            if f.read().split('\n', 1)[1:] != text.split('\n', 1)[1:]:
                sys.exit('%s exists with other functions: build %s names two binaries. Commit the open edits '
                         '(or move the old map away if its build never reached a TV) and build again' % (path, bid))
        return path
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    return path


def version_code(version):
    """"1.2.3" as Android's version code (10203), shown under Settings > App."""
    major, minor, patch = (int(x) for x in version.split('.'))
    return major * 10000 + minor * 100 + patch


def app_version(root=ROOT):
    with open(os.path.join(root, 'pkg', 'appinfo.json'), encoding='utf-8') as f:
        return json.load(f)['version']


def compile_binary(ctx, allow_no_id=False, bid='unknown'):
    cid = client_id()
    if not cid and not allow_no_id:
        # a package without the ID refuses the token refresh and signs the TV out (2026-12-09)
        sys.exit('TWITCH_CLIENT_ID not found (tools/private.py or the environment); '
                 'build with --no-client-id to go on without it')
    if not cid:
        print('note: TWITCH_CLIENT_ID not found, the app will only show a hint', file=sys.stderr)
    inc = os.path.join(SYSROOT, 'usr', 'include')
    libs = [real('libSDL2-2.0.so'), real('libSDL2_ttf-2.0.so'),
            real('libSDL2_image-2.0.so'), real('libluna-service2.so'), real('libglib-2.0.so')]
    base = [zig(), 'cc', '-target', 'arm-linux-gnueabi.2.12', '-mcpu=cortex_a9', '-mfloat-abi=softfp', '-O2',
           '-std=gnu11', '-Wall', '-Werror=format', '-Wno-unused-function',
           '-isystem', inc, '-isystem', os.path.join(inc, 'glib-2.0'),
           '-isystem', os.path.join(LIB, 'glib-2.0', 'include'),
           '-isystem', FFMPEG_INC,
           '-DSHRUG_CLIENT_ID="%s"' % cid, '-DSHRUG_BUILD_ID="%s"' % bid,
           '-DSHRUG_VERSION="%s"' % app_version(os.path.dirname(ctx.src)),   # log, HA, companion
           '-DSHRUG_VERSION_CODE=%d' % version_code(app_version(os.path.dirname(ctx.src)))] + include_flags(ctx) + \
          [c for c in prepare(ctx) if os.path.basename(c) != 'tv_compat.c'] + [tv_compat(ctx)] + libs + \
          ['-ldl', '-lpthread', '-Wl,--allow-shlib-undefined',
           '-Wl,-rpath,$ORIGIN/lib']
    r = run_cc(base + ['-o', UNSTRIPPED], ctx.env(), CC_TIMEOUT_TV)
    sys.stderr.write(r.stderr.replace(cid, '<client id>') if cid else r.stderr)
    if r.returncode:
        sys.exit('compile failed')
    strip_elf32(UNSTRIPPED, os.path.join(ctx.out, 'shrugtv'))
    same_load(UNSTRIPPED, os.path.join(ctx.out, 'shrugtv'))
    runpath_to_rpath(os.path.join(ctx.out, 'shrugtv'))


def sdl_dir(name):
    hits = glob.glob(os.path.join(DESKTOP, name + '-2.*', 'x86_64-w64-mingw32'))
    if not hits:
        sys.exit('missing in %s: %s (MinGW devel package)' % (DESKTOP, name))
    return hits[0]


def pc_flags():
    """Include and library flags of the PC build; curl's headers come from the SDK (only the declarations are used)."""
    inc = os.path.join(ROOT, 'build', 'pc-include')
    if not os.path.exists(os.path.join(inc, 'curl')):
        os.makedirs(inc, exist_ok=True)
        tmp = os.path.join(inc, 'curl.tmp%d' % os.getpid())
        shutil.copytree(os.path.join(SYSROOT, 'usr', 'include', 'curl'), tmp)
        publish_dir(tmp, os.path.join(inc, 'curl'))
    flags = ['-isystem', inc]
    for name in ('SDL2', 'SDL2_ttf', 'SDL2_image'):
        d = sdl_dir(name)
        # SDL_ttf and SDL_image include "SDL.h" without the SDL2/ prefix
        flags += ['-isystem', os.path.join(d, 'include'), '-isystem', os.path.join(d, 'include', 'SDL2'),
                  '-L', os.path.join(d, 'lib')]
    return flags


def compile_pc(ctx, out_exe, files, extra=()):
    os.makedirs(os.path.dirname(out_exe), exist_ok=True)
    cid = client_id()
    cmd = [zig(), 'cc', '-target', 'x86_64-windows-gnu', '-O1', '-g', '-std=gnu11', '-Wall', '-Werror=format',
           '-DSHRUG_DESKTOP', '-DSHRUG_CLIENT_ID="%s"' % cid] + pc_flags() + include_flags(ctx) + list(files) + \
        list(extra) + ['-o', out_exe]
    r = run_cc(cmd, ctx.env(), CC_TIMEOUT_TV)
    sys.stderr.write(r.stderr.replace(cid, '<client id>') if cid else r.stderr)
    return r.returncode == 0


def compile_objects(ctx, files):
    """Each C file once to an object in <out>/obj/, keyed on its content, its tree path, the flags and every header of
    the tree: a test run used to compile 132 files 362 times (544 s of compiler time, measured 2026-12-08), now each
    file once and, while nothing it may include changed, not again. Returns {source: object} or None on an error."""
    cid = client_id()
    base = [zig(), 'cc', '-target', 'x86_64-windows-gnu', '-O2' if ctx.windows else '-O1', '-g', '-std=gnu11', '-Wall',
            '-Werror=format', '-DSHRUG_DESKTOP', '-DSHRUG_CLIENT_ID="%s"' % cid] + \
        (['-DSHRUG_WINDOWS'] if ctx.windows else []) + pc_flags() + include_flags(ctx)
    h = hashlib.sha1('\0'.join(base).encode('utf-8'))
    for root in (ctx.src, ctx.gen, os.path.join(ctx.tree, 'tests')):
        for d, _, names in sorted(os.walk(root)):
            for n in sorted(names):
                if n.endswith('.h') or n.endswith('.inc'):
                    h.update(n.encode() + b'\0' + read_bytes(os.path.join(d, n)))
    headers = h.hexdigest()
    # a plain build wipes its output folder, so its objects live beside it
    obj_dir = os.path.join(ctx.out, 'obj') if ctx.pkg else os.path.join(ROOT, 'build', 'obj-' + os.path.basename(ctx.out))
    os.makedirs(obj_dir, exist_ok=True)
    objs, todo = {}, []
    for f in files:
        rel = os.path.relpath(f, ctx.out).replace(os.sep, '/')
        key = hashlib.sha1((headers + rel).encode() + b'\0' + read_bytes(f)).hexdigest()[:20]
        objs[f] = os.path.join(obj_dir, os.path.basename(f)[:-2] + '-' + key + '.o')
        if not os.path.exists(objs[f]):
            todo.append(f)

    def one(f):
        tmp = objs[f] + '.tmp%d' % threading.get_ident()
        r = run_cc(base + ['-c', f, '-o', tmp], ctx.env())
        if r.returncode == 0:
            os.replace(tmp, objs[f])
        return r.returncode == 0, r.stderr.replace(cid, '<client id>') if cid else r.stderr

    with ThreadPoolExecutor(max(1, min(len(todo), (os.cpu_count() or 4) - 2))) as pool:
        results = list(pool.map(one, todo))
    # objects of older file versions: gone after a day unused
    keep = set(objs.values())
    for n in os.listdir(obj_dir):
        p = os.path.join(obj_dir, n)
        try:
            if p not in keep and time.time() - os.path.getmtime(p) > 86400:
                os.remove(p)
        except OSError:
            pass
    for p in keep - set(objs[f] for f in todo):
        try:
            os.utime(p)
        except OSError:
            pass
    ok = True
    for good, err in results:
        sys.stderr.write(err)
        ok = ok and good
    return objs if ok else None


def link_pc(ctx, out_exe, objs, extra=()):
    os.makedirs(os.path.dirname(out_exe), exist_ok=True)
    objs = list(objs)
    # Windows caps a command line at 32767 characters: with many packages in --pkg the object paths alone passed that
    # (WinError 206, 2026-12-16, about 190 objects). Then the objects go into a response file, which zig cc (clang)
    # reads; forward slashes, because a backslash escapes in that file.
    if sum(len(o) + 3 for o in objs) > 24000:
        rsp = out_exe + '.objs.rsp'
        with open(rsp, 'w', encoding='utf-8', newline='\n') as fh:
            fh.write('\n'.join('"%s"' % o.replace('\\', '/') for o in objs) + '\n')
        objs = ['@' + rsp.replace('\\', '/')]
    cmd = [zig(), 'cc', '-target', 'x86_64-windows-gnu', '-g'] + pc_flags() + objs + list(extra) + ['-o', out_exe]
    r = run_cc(cmd, ctx.env())
    sys.stderr.write(r.stderr)
    return r.returncode == 0


def pack_windows(ctx):
    """dist/windows/shrugtv.<version>.nupkg, a Chocolatey package of build/win/ (windows/choco/)."""
    ver = app_version(ctx.tree)
    stage, dist = os.path.join(ROOT, 'build', 'win-pkg'), os.path.join(ROOT, 'dist', 'windows')
    shutil.rmtree(stage, ignore_errors=True)
    shutil.copytree(os.path.join(ctx.tree, 'windows', 'choco'), stage)
    shutil.copytree(ctx.out, os.path.join(stage, 'tools', 'app'), ignore=shutil.ignore_patterns('gen', '*.pdb'))
    spec = os.path.join(stage, 'shrugtv.nuspec')
    with open(spec, encoding='utf-8') as fh:
        text = fh.read().replace('@VERSION@', ver)
    with open(spec, 'w', encoding='utf-8', newline='') as fh:
        fh.write(text)
    os.makedirs(dist, exist_ok=True)
    r = subprocess.run(['choco', 'pack', spec, '--output-directory', dist, '--limit-output'], capture_output=True, text=True)
    out = os.path.join(dist, 'shrugtv.%s.nupkg' % ver)
    if r.returncode or not os.path.exists(out):
        sys.exit('choco pack: %s%s' % (r.stdout, r.stderr))
    print('packed', os.path.relpath(out, ROOT), '(%.1f MB)' % (os.path.getsize(out) / 1e6))


def find_mpv():
    """libmpv-2.dll for the Windows app: SHRUG_MPV, the desktop folder of the SDK, or the one of an
    installed Jellyfin Media Player."""
    for p in (os.environ.get('SHRUG_MPV', ''), os.path.join(DESKTOP, 'mpv', 'libmpv-2.dll'),
              os.path.join(os.environ.get('ProgramFiles', ''), 'Jellyfin', 'Jellyfin Media Player', 'libmpv-2.dll')):
        if p and os.path.exists(p):
            return p
    sys.exit('libmpv-2.dll not found: put one into %s or name it in SHRUG_MPV' % os.path.join(DESKTOP, 'mpv'))


def windows_resource(ctx):
    """The icon and version block of shrugtv.exe (windows/shrugtv.rc), as zig compiles .rc files itself."""
    ver = app_version(ctx.tree)
    nums = (re.findall(r'\d+', ver) + ['0'] * 4)[:4]
    rc = os.path.join(ctx.gen, 'shrugtv.rc')
    text = open(os.path.join(ctx.tree, 'windows', 'shrugtv.rc'), encoding='utf-8').read()
    ico = os.path.join(ctx.tree, 'windows', 'shrugtv.ico').replace('\\', '/')
    with open(rc, 'w', encoding='utf-8', newline='') as fh:
        fh.write(text.replace('@NUMS@', ','.join(nums)).replace('@VERSION@', ver).replace('@ICON@', ico))
    res = os.path.join(ctx.gen, 'shrugtv.res')
    r = subprocess.run([zig(), 'rc', '/:auto-includes', 'gnu', '/fo', res, rc], capture_output=True, text=True, env=ctx.env())
    if r.returncode:
        sys.exit('zig rc: %s' % r.stderr)
    return res


def build_pc(ctx, run):
    if ctx.pkg:
        for name in os.listdir(ctx.out) if os.path.isdir(ctx.out) else []:
            if name not in ('tree', 'gen', '.zig', 'shots', 'drawlog', 'tests', '.lock', 'obj'):
                p = os.path.join(ctx.out, name)
                shutil.rmtree(p) if os.path.isdir(p) else os.remove(p)
    else:
        running = os.path.join(ctx.out, 'shrugtv.exe')
        if os.path.exists(running):
            # Windows locks a running program against writing; rmtree would delete the unlocked files (assets,
            # cacert.pem) under the running app and then fail (2026-12-01, integrator after wave 2).
            try:
                open(running, 'r+b').close()
            except PermissionError:
                sys.exit('build: %s is running; close it, or build elsewhere with SHRUG_PC_OUT=build/pc-wt '
                         '(or --pkg <id>)' % shown(running, ROOT))
        if os.path.exists(ctx.out):
            shutil.rmtree(ctx.out)
    exe = os.path.join(ctx.out, 'shrugtv.exe')
    # The import libraries of the DLLs, named in full: -lSDL2 would take the static libSDL2.a and miss gdi32 & co.
    implibs = [os.path.join(sdl_dir(n), 'lib', 'lib%s.dll.a' % n) for n in ('SDL2', 'SDL2_ttf', 'SDL2_image')]
    objs = compile_objects(ctx, prepare(ctx))         # each file once, cached by content
    if ctx.windows:
        implibs.append(windows_resource(ctx))
    # the Windows app opens no console window; its stderr goes to shrugtv.log in the data folder (app.c)
    if objs is None or not link_pc(ctx, exe, list(objs.values()), implibs +
                                   (['-Wl,--subsystem,windows', '-lws2_32'] if ctx.windows else [])):
        sys.exit('compile failed')
    if ctx.windows:
        shutil.copyfile(find_mpv(), os.path.join(ctx.out, 'libmpv-2.dll'))
        curl = os.path.join(DESKTOP, 'curl')
        if not os.path.exists(os.path.join(curl, 'libcurl-4.dll')):
            sys.exit('libcurl-4.dll and the DLLs it needs not found in %s (README, "Windows app")' % curl)
        shutil.copytree(curl, os.path.join(ctx.out, 'lib'))
    for name in ('SDL2', 'SDL2_ttf', 'SDL2_image'):
        for dll in glob.glob(os.path.join(sdl_dir(name), 'bin', '*.dll')):
            shutil.copy(dll, ctx.out)
    shutil.copytree(os.path.join(ctx.tree, 'assets'), os.path.join(ctx.out, 'assets'))
    ca = next((c for c in CA_BUNDLES if os.path.exists(c)), None)
    if ca:
        shutil.copyfile(ca, os.path.join(ctx.out, 'assets', 'cacert.pem'))
    print('built', shown(exe, ROOT))   # SHRUG_PC_OUT may lie on another drive
    if run:
        subprocess.Popen([exe], cwd=ctx.out)
    return exe


def run_tests(ctx, only=None):
    """tests/test_<m>.c + <m>.c (found anywhere below src/) + sj.c + the modules named in a first-line
    "/* LINK: jw.c utf.c */"; a test whose first lines say "NEEDS-CONTRACT: x.h" waits for that header."""
    files = prepare(ctx)
    by_name = {os.path.basename(f): f for f in files}
    # A module named in LINK that is not in this build while its stub stands in links the stub (cr_P02.md 2): a test
    # can then name jw.c in the wave in which P06 replaces jw_stub.c, and keeps working when jw.c lands.
    for f in files:
        if f.endswith('_stub.c'):
            m = re.search(r'IMPLEMENTED-BY:\s*([\w. ]+?)\s*\*/', head_lines(f))
            for impl in (m.group(1).split() if m else [os.path.basename(f)[:-len('_stub.c')] + '.c']):
                by_name.setdefault(impl, f)
    have = contracts(ctx.src)
    out_dir = os.path.join(ctx.out, 'tests') if ctx.pkg else os.path.join(ROOT, 'build', 'tests')
    failed, ran, skipped = 0, 0, 0
    jobs = []
    for test in sorted(glob.glob(os.path.join(ctx.tree, 'tests', 'test_*.c'))):
        name = os.path.splitext(os.path.basename(test))[0]
        if only and name not in only:
            continue
        if not needs_met(test, have):
            print(name, 'skipped (needs a contract header not in the tree yet)')
            skipped += 1
            continue
        link = [test]
        m = re.search(r'LINK:\s*([\w. ]+?)\s*\*/', head_lines(test))
        for mod in ['sj.c', name[5:] + '.c'] + (m.group(1).split() if m else []):
            if mod in by_name and by_name[mod] not in link:
                link.append(by_name[mod])
            elif m and mod in m.group(1).split() and mod not in by_name:
                sys.exit('%s: LINK names %s, which is not in the build' % (name, mod))
        # tests/timeres.c: timer resolution 1 ms, Sleep(1) waited 15.6 ms
        res = os.path.join(ctx.tree, 'tests', 'timeres.c')
        if os.path.exists(res):
            link.append(res)
        jobs.append((name, os.path.join(out_dir, name + '.exe'), link))
    # Every source compiles once (compile_objects), the programs link side by side. 246 s before (measured
    # 2026-12-08).
    objs = compile_objects(ctx, sorted({f for _, _, link in jobs for f in link}))
    if objs is None:
        sys.exit('test compile failed')
    with ThreadPoolExecutor(max(1, min(len(jobs), (os.cpu_count() or 4) - 2))) as pool:
        built = list(pool.map(lambda j: link_pc(ctx, j[1], [objs[f] for f in j[2]], ['-lws2_32', '-lwinmm']), jobs))
    # The programs run side by side (one after the other 68 s, now about the slowest one). Each
    # keeps its files apart: temp folders named by pid or time, the servers probe their own port ranges (test_httpd
    # 28765+, test_ws 28785+) or take one from the system (test_mqtt); only test_crash writes into the tree.
    # The slowest of the last run start first; the output keeps the order of the names.
    times_path = os.path.join(out_dir, 'times.json')
    try:
        with open(times_path, encoding='utf-8') as f:
            last = json.load(f)
    except (OSError, ValueError):
        last = {}

    def run_one(job):
        t = time.time()
        r = subprocess.run([job[1]], capture_output=True, text=True, encoding='utf-8', errors='replace', cwd=ctx.tree)
        return r, time.time() - t

    todo = [j for j, ok in zip(jobs, built) if ok]
    results = {}
    with ThreadPoolExecutor(max(1, min(len(todo), (os.cpu_count() or 4) - 2))) as pool:
        futs = {j[0]: pool.submit(run_one, j) for j in sorted(todo, key=lambda j: -last.get(j[0], 0))}
        for name, fut in futs.items():
            results[name] = fut.result()
    for (name, exe, _), ok in zip(jobs, built):
        if not ok:
            print(name, '-> COMPILE FAILED')
            failed += 1
            continue
        # UTF-8, not the console code page: one Japanese check name ended the reader in UnicodeDecodeError
        # (cr_P01.md 2)
        r, _ = results[name]
        print(r.stdout.strip() or name, '' if r.returncode == 0 else '-> FAILED')
        if r.returncode:
            sys.stdout.write(r.stderr)
        failed += r.returncode != 0
        ran += 1
    last.update({name: round(results[name][1], 2) for name in results})
    try:
        with open(times_path, 'w', encoding='utf-8') as f:
            json.dump(last, f)
    except OSError:
        pass
    print('%d test program(s), %d failed, %d skipped' % (ran, failed, skipped))
    if failed:
        sys.exit('%d test program(s) failed' % failed)


def net_dir(tree, script):
    """tests/net/<folder of the script>/: the recordings of the package that wrote the script, whichever package's
    build runs it (cr_P01.md 2: P07's img.td run with --pkg P01 looked in tests/net/P01/). The tree's copy first,
    then the one next to the script's own tests/drive/ (a script outside the tree)."""
    folder = os.path.basename(os.path.dirname(script))
    cands = [os.path.join(tree, 'tests', 'net', folder),
             os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(script))), 'net', folder)]
    return next((c for c in cands if os.path.isdir(c)), cands[0])


def read_bytes(path):
    try:
        with open(path, 'rb') as f:
            return f.read()
    except OSError:
        return None


AUTH_FILES = ('auth.json', os.path.join('priv', 'auth.json'))


def sync_auth(user, data, before):
    """After a "# DATA-DIR: user" walk: hands a token the walk refreshed in its copy back to the developer's folder.
    The app signs in as a public client (no client secret), and Twitch accepts such a refresh token only once: a
    walk that refreshes in its copy consumes the token the original still holds, and the next start from the
    original is refused and signs out. before = the bytes of AUTH_FILES when the copy was made. The PC build keeps
    the plain auth.json as a mirror of priv/auth.json (account.c) only while signed in, so the mirror decides: it is
    written only when the copy's differs and the original still holds what was copied (nobody signed in meanwhile);
    a copy that lost it (refresh refused, signed out) leaves the original alone. priv/auth.json (obfuscated, cr_P13.md
    3) follows under the same rule, and only together with the mirror, so a signed-out copy never reaches the
    original. Nothing is ever deleted in the original."""
    after = [read_bytes(os.path.join(data, f)) for f in AUTH_FILES]
    if not after[0] or after[0] == before[0] or read_bytes(os.path.join(user, AUTH_FILES[0])) != before[0]:
        return
    done = []
    for f, a, b in zip(AUTH_FILES, after, before):
        dst = os.path.join(user, f)
        if not a or a == b or read_bytes(dst) != b:
            continue
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        tmp = dst + '.tmp%d' % os.getpid()
        with open(tmp, 'wb') as fh:
            fh.write(a)
        os.replace(tmp, dst)
        done.append(f.replace(os.sep, '/'))
    print('drive: the walk refreshed the sign-in; %s handed back to %s' % (' and '.join(done), user))


def run_drive(ctx, scripts):
    """Runs drive scripts against the package's PC build: hidden window, software renderer, fake wall clock, net
    replay from tests/net/<folder of the script>/ ("net <scenario>"), a fresh data dir build/pc-<pkg>/data/<script>/ (seeded by a
    "# DATA-DIR:" line) unless SHRUG_DATA_DIR is set; shots in build/pc-<pkg>/shots/<script>/. Exit code per script."""
    exe = build_pc(ctx, run=False)
    if not scripts:
        pat = os.path.join(ctx.tree, 'tests', 'drive', ctx.pkg or '*', '*.td')
        scripts = sorted(glob.glob(pat))
    if not scripts:
        sys.exit('no drive script in tests/drive/%s/' % (ctx.pkg or '*'))
    failed = 0
    have = contracts(ctx.src)
    for s in scripts:
        hits = [c for c in (s, os.path.join(ctx.tree, s), os.path.join(ctx.tree, 'tests', 'drive', ctx.pkg or '', s))
                if os.path.isfile(c)]
        if not hits:
            sys.exit('no drive script %s (a path, or a name in tests/drive/%s/)' % (s, ctx.pkg or '<pkg>'))
        s = os.path.abspath(hits[0])
        if not needs_met(s, have):
            print('%-40s skipped (needs a contract header not in the tree yet)' % shown(s, ctx.tree))
            continue
        stem = os.path.splitext(os.path.basename(s))[0]
        env = ctx.env()
        env.update({'SHRUG_SCRIPT_FILE': s,
                    'SHRUG_SHOT_DIR': os.path.join(ctx.out, 'shots', stem),
                    'SHRUG_DRAWLOG_DIR': os.path.join(ctx.out, 'drawlog', stem),
                    'SHRUG_NET_DIR': net_dir(ctx.tree, s),
                    'SDL_RENDER_DRIVER': os.environ.get('SHRUG_RENDERER', 'software')})
        env.setdefault('SHRUG_FAKE_NOW', '2026-12-01T12:00:00Z')
        seed = re.search(r'^#\s*DATA-DIR:\s*(\S+)', head_lines(s, 6), re.M)
        auth_seed = None
        if 'SHRUG_DATA_DIR' not in env:
            # A fresh data dir per script, so a run never writes the developer's own sign-in
            # (%APPDATA%/ShrugTV/shrugtv-webos, docs/arch/cr_P00a.md 3) and starts from the same state every time.
            # "# DATA-DIR: <folder of the tree>" seeds it with a fixture (tests/fixtures/<pkg>/...); "# DATA-DIR: user"
            # seeds it with a copy of the developer's folder for walks against the live network that need a real
            # sign-in. The original is only read, except auth.json afterwards (sync_auth): on 2026-12-01 a full
            # "drive" run let walk_06.td rewrite it.
            data = os.path.join(ctx.out, 'data', stem)
            shutil.rmtree(data, ignore_errors=True)
            user = os.path.join(os.environ.get('APPDATA', ''), 'ShrugTV', 'shrugtv-webos')
            if seed and seed.group(1) == 'user':
                if os.path.isdir(user):
                    shutil.copytree(user, data)
                    auth_seed = (user, data, [read_bytes(os.path.join(user, f)) for f in AUTH_FILES])
                else:
                    os.makedirs(data)
            elif seed:
                shutil.copytree(os.path.join(ctx.tree, seed.group(1)), data)
            else:
                os.makedirs(data)
            env['SHRUG_DATA_DIR'] = data
        for d in ('SHRUG_SHOT_DIR', 'SHRUG_DRAWLOG_DIR'):
            shutil.rmtree(env[d], ignore_errors=True)    # only this script's old run
            os.makedirs(env[d], exist_ok=True)
        t0 = time.time()
        try:
            # UTF-8: testdrive echoes every command, a CJK "until text" included (cr_P01.md 2)
            p = subprocess.Popen([exe], cwd=ctx.out, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                 text=True, encoding='utf-8', errors='replace')
            out, err = p.communicate(timeout=600)
            code, log = p.returncode, (out or '') + (err or '')
        except subprocess.TimeoutExpired:
            # subprocess.run's own timeout waited for the pipes after its kill and a run hung for 15 h
            #: kill the whole tree, then wait a bounded time for what it wrote.
            if os.name == 'nt':
                subprocess.run(['taskkill', '/F', '/T', '/PID', str(p.pid)], capture_output=True)
            else:
                p.kill()
            try:
                out, err = p.communicate(timeout=15)
            except subprocess.TimeoutExpired:
                out, err = '', ''
            code, log = -1, (out or '') + (err or '') + '\ntestdrive FAIL: timeout after 600 s\n'
        if auth_seed:
            sync_auth(*auth_seed)
        with open(os.path.join(env['SHRUG_SHOT_DIR'], 'log.txt'), 'w', encoding='utf-8') as f:
            f.write(log)
        fails = [l for l in log.splitlines() if 'testdrive FAIL' in l]
        print('%-40s %s (%.1f s)%s' % (shown(s, ctx.tree), 'ok' if code == 0 else 'FAILED %s' % code,
                                       time.time() - t0, ''.join('\n    ' + l for l in fails)))
        failed += code != 0
    if failed:
        sys.exit('%d drive script(s) failed' % failed)


def runpath_to_rpath(path):
    """Turns DT_RUNPATH into DT_RPATH: only RPATH also serves the needs of the libraries themselves (SDL2_ttf ->
    freetype in lib/), and Zig's linker writes RUNPATH even with --disable-new-dtags (measured 2026-11-30)."""
    d = bytearray(open(path, 'rb').read())
    shoff, = struct.unpack_from('<I', d, 0x20)
    shentsize, shnum = struct.unpack_from('<HH', d, 0x2E)
    for i in range(shnum):
        sec = struct.unpack_from('<IIIIIIIIII', d, shoff + i * shentsize)
        if sec[1] != 6:
            continue
        for j in range(sec[5] // 8):
            off = sec[4] + j * 8
            if struct.unpack_from('<i', d, off)[0] == 29:
                struct.pack_into('<i', d, off, 15)
    # the program header's PT_DYNAMIC points at the same bytes, so the loader sees the change too
    open(path, 'wb').write(bytes(d))


def bundle_libs():
    """Copies the shared libraries the binary needs and the TV lacks into lib/, under their soname."""
    os.makedirs(os.path.join(OUT, 'lib'), exist_ok=True)
    todo = list(elf_info(os.path.join(OUT, 'shrugtv'))[1])
    seen = set()
    while todo:
        name = todo.pop()
        if name in seen or name.startswith(ON_TV):
            continue
        seen.add(name)
        src = real(name.split('.so')[0] + '.so')
        soname, needed = elf_info(src)
        shutil.copyfile(src, os.path.join(OUT, 'lib', soname or name))
        todo += needed
    return sorted(seen)


def assemble(tree=ROOT, allow_no_id=False, bid='unknown'):
    if os.path.exists(OUT):
        shutil.rmtree(OUT)
    os.makedirs(OUT)
    compile_binary(Ctx('tv', tree=tree), allow_no_id, bid)
    shipped = bundle_libs()
    check_tv_symbols()
    shutil.copytree(os.path.join(tree, 'assets'), os.path.join(OUT, 'assets'))
    ca = next((c for c in CA_BUNDLES if os.path.exists(c)), None)
    if ca:
        shutil.copyfile(ca, os.path.join(OUT, 'assets', 'cacert.pem'))
    else:
        print('note: no CA bundle found, the TV\'s own is used', file=sys.stderr)
    # every file of pkg/ (appinfo.json, icon.png, largeIcon.png, splash.png, ...) next to the binary (cr_P05.md 2)
    for f in sorted(os.listdir(os.path.join(tree, 'pkg'))):
        if os.path.isfile(os.path.join(tree, 'pkg', f)):
            shutil.copyfile(os.path.join(tree, 'pkg', f), os.path.join(OUT, f))
    with open(os.path.join(tree, 'pkg', 'appinfo.json'), encoding='utf-8') as f:
        return json.load(f), shipped


def add(tar, name, data=None, mode=0o644, directory=False, dir_mode=0o755):
    info = tarfile.TarInfo(name)
    info.mtime = int(time.time())
    if directory:
        info.type, info.mode = tarfile.DIRTYPE, dir_mode
        tar.addfile(info)
        return
    info.size, info.mode = len(data), mode
    tar.addfile(info, io.BytesIO(data))


def targz(fill):
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode='w:gz', format=tarfile.GNU_FORMAT) as tar:
        fill(tar)
    return buf.getvalue()


def ar_member(name, data):
    # Member names without the GNU trailing slash, as dpkg-deb and ares-package write them
    header = name.ljust(16) + str(int(time.time())).ljust(12) + '0'.ljust(6) + '0'.ljust(6) + \
        '100644'.ljust(8) + str(len(data)).ljust(10) + '`\n'
    return header.encode('ascii') + data + (b'\n' if len(data) % 2 else b'')


def package(info):
    app_id, version = info['id'], info['version']
    base = 'usr/palm/applications/' + app_id

    def data(tar):
        for d in ('usr', 'usr/palm', 'usr/palm/applications', 'usr/palm/packages', 'usr/palm/packages/' + app_id):
            add(tar, './' + d, directory=True)
        # The app's folder is its HOME in the jail and must be writable for the jailed user (sign-in, log), as with
        # other native homebrew apps; with 755 the sign-in was lost on every start (measured on the C3, 2026-11-30)
        add(tar, './' + base, directory=True, dir_mode=0o777)
        for folder, dirs, files in os.walk(OUT):
            dirs.sort()
            rel = os.path.relpath(folder, OUT).replace('\\', '/')
            if rel != '.':
                add(tar, './' + base + '/' + rel, directory=True)
            for name in sorted(files):
                arc = base + '/' + (name if rel == '.' else rel + '/' + name)
                with open(os.path.join(folder, name), 'rb') as f:
                    add(tar, './' + arc, f.read(), 0o755 if name == info['main'] else 0o644)
        pkg = {'app': [app_id], 'id': app_id, 'version': version, 'loc_name': info.get('title', app_id)}
        add(tar, './usr/palm/packages/' + app_id + '/packageinfo.json', json.dumps(pkg, indent=2).encode())

    data_gz = targz(data)
    size = sum(os.path.getsize(os.path.join(f, n)) for f, _, ns in os.walk(OUT) for n in ns)
    control = ('Package: {id}\nVersion: {v}\nSection: misc\nPriority: optional\nArchitecture: arm\n'
               'Installed-Size: {s}\nMaintainer: ShrugTV\nDescription: {t}\n'
               'webOS-Package-Format-Version: 2\nwebOS-Packager-Version: x.y.x\n').format(
        id=app_id, v=version, s=size, t=info.get('title', app_id))
    control_gz = targz(lambda tar: add(tar, './control', control.encode()))
    os.makedirs(DIST, exist_ok=True)
    out = os.path.join(DIST, '{}_{}_arm.ipk'.format(app_id, version))
    with open(out, 'wb') as f:
        f.write(b'!<arch>\n' + ar_member('debian-binary', b'2.0\n') + ar_member('control.tar.gz', control_gz) +
                ar_member('data.tar.gz', data_gz))
    return out


def build_legacy():
    """The 0.6.x tree (tag legacy-0.6) with its own build.py, until the new build reaches parity (ARCHITECTURE.md 6)."""
    if not git('tag', '--list', 'legacy-0.6').strip():
        sys.exit('tag legacy-0.6 missing (git tag legacy-0.6 <last 0.6.x commit>)')
    _, snap = snapshot('legacy-0.6')
    work = os.path.join(ROOT, 'build', 'legacy')
    if os.path.exists(work):
        shutil.rmtree(work)
    shutil.copytree(snap, work)
    # The copy sits in build/legacy/, so its build.py cannot reach the workspace's secrets (two folders up
    # from its tools/): without the client id from here the legacy IPK would only show the sign-in hint.
    env = dict(os.environ)
    cid = client_id()
    if cid:
        env['TWITCH_CLIENT_ID'] = cid
    else:
        print('note: TWITCH_CLIENT_ID not found, the legacy app will only show a hint', file=sys.stderr)
    r = subprocess.run([sys.executable, os.path.join(work, 'tools', 'build.py')], cwd=work, env=env)
    if r.returncode:
        sys.exit('legacy build failed')
    os.makedirs(os.path.join(DIST, 'legacy'), exist_ok=True)
    for ipk in glob.glob(os.path.join(work, 'dist', '*.ipk')):
        shutil.copy(ipk, os.path.join(DIST, 'legacy'))
        print('built', os.path.relpath(os.path.join(DIST, 'legacy', os.path.basename(ipk)), ROOT))


def main(argv):
    if argv and argv[0] in ('-h', '--help', 'help'):
        print(__doc__)                # not a TV build: "--help" used to fall through to "tv"
        return
    cmd = argv[0] if argv and not argv[0].startswith('-') else 'tv'
    rest = argv[1:] if argv and not argv[0].startswith('-') else argv
    opts, args, i = {}, [], 0
    while i < len(rest):
        a = rest[i]
        if a in ('--pkg', '--only'):
            if i + 1 >= len(rest):
                sys.exit(a + ' needs a value')
            opts[a] = rest[i + 1]
            i += 2
            continue
        if a.startswith('--'):
            opts[a] = True
        else:
            args.append(a)
        i += 1
    pkg = opts.get('--pkg') or None
    if cmd not in ('tv', 'pc', 'win', 'test', 'drive'):
        sys.exit(__doc__)
    freed = prune_pkg_trees()
    if freed:
        print('build: freed %.2f GB in package trees idle for %d days' % (freed / 1024 ** 3, PKG_IDLE_DAYS))
    check_disk()
    if cmd == 'tv':
        if opts.get('--legacy'):
            build_legacy()
            return
        if pkg:
            sys.exit('the TV build is for the integrator: python tools/build.py (no --pkg)')
        tree, commit = ROOT, None
        if opts.get('--head'):
            commit, tree = snapshot('HEAD')
            print('tree: HEAD %s (no working-tree files)' % commit[:8])
        bid = build_id(commit, bool(opts.get('--no-client-id')))
        info, shipped = assemble(tree, bool(opts.get('--no-client-id')), bid)
        sym = write_symbols(UNSTRIPPED, os.path.join(OUT, 'shrugtv'), info['version'], bid)   # before the .ipk
        out = package(info)
        print('built', os.path.relpath(out, ROOT), '(%d KB), shipped libraries: %s' %
              (os.path.getsize(out) // 1024, ', '.join(shipped) or 'none'))
        print('symbols', os.path.relpath(sym, ROOT), '(%d KB), build %s' % (os.path.getsize(sym) // 1024, bid))
        return
    if cmd == 'win':
        if pkg:
            sys.exit('the Windows app is built from the whole tree (no --pkg)')
        if not os.path.isdir(os.path.join(ROOT, 'windows')):
            sys.exit('the Windows app is a prototype and not part of this edition (no windows/ folder)')
        ctx = Ctx('pc', out=os.path.join(ROOT, 'build', 'win'))
        ctx.windows = True
        pack = '--pack' in sys.argv
        build_pc(ctx, run=not opts.get('--no-run') and not pack)
        if pack:
            pack_windows(ctx)
        return
    if pkg:
        # "pc --no-run" and "test" of a package record a pass; --skip-passed (the pre-commit hook) skips one whose
        # tree already passed. "test --with-pc" also builds the program from the same tree and
        # generators, one call instead of two.
        # (a "test --only" ran a part of the tests and records nothing)
        with_pc = cmd == 'test' and bool(opts.get('--with-pc'))
        marks = (['pc'] if (cmd == 'pc' and opts.get('--no-run')) or with_pc else []) + \
            (['test'] if cmd == 'test' and '--only' not in opts else [])
        done = []
        if marks and opts.get('--skip-passed'):
            key = current_key(pkg)
            done = [m for m in marks if os.path.exists(pass_mark(key, m))]
            for m in done:
                print('build: %s --pkg %s skipped, this tree passed already (%s)' % (m, pkg, key[:12]))
        run_pc = with_pc and 'pc' not in done
        run_main = cmd not in done
        if not run_pc and not run_main:
            return
        with PkgLock(pkg_out(pkg)):
            ctx = package_tree(pkg)
            if run_pc:
                build_pc(ctx, run=False)
                record_pass(ctx.key, 'pc')
            if run_main:
                run_cmd(cmd, ctx, opts, args)
                if cmd in marks:
                    record_pass(ctx.key, cmd)
    else:
        run_cmd(cmd, Ctx('pc'), opts, args)


def run_cmd(cmd, ctx, opts, args):
    if cmd == 'pc':
        build_pc(ctx, run=not opts.get('--no-run'))
    elif cmd == 'test':
        run_tests(ctx, opts['--only'].split(',') if '--only' in opts else None)
    elif cmd == 'drive':
        run_drive(ctx, args)


if __name__ == '__main__':
    main(sys.argv[1:])
