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
                                           a plain pc/win build goes into <out>.new and replaces <out> when complete;
                                           a running <out>/shrugtv.exe or an open file in <out> leaves the build in
                                           <out>.new, said on stderr. Any abort ends in "build failed: <reason>", exit 1)
  python tools/build.py win [--no-run|--pack|--zip|--setup]  the Windows app: the PC build with a picture,
                                           media_windows.c over libmpv, into build/win/ (-O2, SHRUG_WINDOWS, no dev_*.c
                                           galleries, version and build ID compiled in, THIRD-PARTY.txt beside the exe);
                                           stops without the client ID (--no-client-id goes on, but never with --pack)
                                           and without a CA bundle. --pack: also the Chocolatey package
                                           dist/windows/shrugtv.<version>.nupkg and the debug symbols
                                           dist/symbols/shrugtv-<version>-<build>-win.pdb. --zip: the portable copy
                                           dist/windows/shrugtv-portable-<version>.zip (build/win/ without .pdb, with
                                           windows/portable.txt), never started; with --pack both.
                                           --setup: the installer dist/windows/shrugtv-setup-<version>.exe
                                           (windows/setup.iss, needs Inno Setup 7); the
                                           options can be combined, the app is built once
  python tools/build.py pc|test --pkg screens   isolated build of one area (docs/arch/ARCHITECTURE.md 6, 8; the areas
                                           are in tools/packages.json, P20 stands for the area of tests/drive/P20): the
                                           HEAD snapshot (build/snap/<commit>/) plus only the area's working-tree files
                                           in build/pc-screens/tree/, output and Zig cache beside it. The objects of
                                           every build lie in build/objects/ of the main checkout, by content: only
                                           what an edit touches is compiled, in whichever worktree (class Objects)
  python tools/build.py pc|test|drive --pkg integrator   the same on the bare HEAD snapshot (no working-tree file of
                                           anyone), for the integrator and verifiers while agents have open edits
  python tools/build.py drive --pkg P20 [script.td]   runs tests/drive/P20/*.td (an area: all its folders)
                                           against that build (testdrive, software renderer, SHRUG_FAKE_NOW, net replay from tests/net/<folder of
                                           the script>/); shots in build/pc-P20/shots/. --baseline: then compares every
                                           picture with the last accepted one and writes an overview of what changed;
                                           --accept: takes the pictures over (tools/shotbase.py).
                                           Without names ten of the twelve language sweeps run only with --languages;
                                           --real-time sleeps through every wait instead of moving the app's clock on
. Scripts with "# DATA-DIR: user" use the real sign-in of
                                           the portable test app and run only with --user

An option or argument a command does not know stops it before anything is built, --help anywhere shows this text.

  python tools/build.py pc|test --pkg kernel+screens   a combination: the files of all of them,
                                           in build/pc-kernel+screens/
                                           (ids sorted, every combination its own tree and lock)
  python tools/build.py test --pkg X --with-pc   also "pc --no-run" from the same tree and generators (one call,
                                           the pre-commit hook)
  ... --pkg X --skip-passed                skips "pc --no-run" or "test" when the same tree passed already
                                           (build/pass/<key>.<cmd>; key: HEAD, the package's file contents, tools/),
                                           for the pre-commit hook; else "test" runs only the
                                           programs whose code or files changed since they passed
  ... --pkg X --rev <commit>               another commit than HEAD as the base (tools/prepush.py)
  python tools/compile_check.py            do the programs for the TV, the Fire TV and Windows still compile and link


Parallel agents: a package build holds build/pc-<pkg>/.lock (a second build of the same package waits); snapshots
are exported to a .tmp folder and renamed (retried; an equal one published first wins) and pruned to the newest 8.

Disk: every run first deletes the regenerable parts (shots/ compare/ drawlog/ data/ tree/ .zig/
tests/) of package trees build/pc-* idle for PKG_IDLE_DAYS (3) days, under their .lock, and stops with a message when the
drive keeps less than 2 GB free (SHRUG_MIN_FREE_GB); drive deletes a script's old shots/ and drawlog/ before its run.

Sources: every src/**/*.c (the flat 0.6.x layout and src/<area>/ alike) with -I for each folder and for the generated
files; two .c or .h files with the same name anywhere below src/ fail the build. dev_*.c only go into the PC build.
Stub rule: src/stubs/<h>_stub.c is compiled only while none of its implementing files (first lines
"IMPLEMENTED-BY: a.c b.c", default <h>.c) exists. A file starting with "NEEDS-CONTRACT: x.h" is compiled only once the
contract header x.h (with its "CONTRACT v" banner) is in the tree. Generators: tools/gen_all.py into build/<out>/gen/
(never committed), the registry included (tools/gen_registry.py).

The PC build needs the SDL2, SDL2_ttf and SDL2_image MinGW packages (libsdl-org releases, the versions of the SDK) in
%LOCALAPPDATA%\webos-sdk\desktop and takes libcurl from Git for Windows at run time. The Windows app brings its own.
Which file each library is, on every platform, stands in third_party/libs.json with version and SHA-256; "python
tools/libs.py fetch" loads them. A package with another file stops the build, a library without its licence and source
in windows/THIRD-PARTY.txt too.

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
the rest comes from the snapshot), "-noid" with --no-client-id; it is compiled in (gen/shrug_buildid.c, SHRUG_BUILD_ID
through the -include'd gen/shrug_buildid.h, so the other objects stay in Zig's cache) and crash.c writes
it as "Build:" into last_crash.txt, so tools/crash_resolve.py finds the map. An existing map is never overwritten: if
its functions differ, the build stops before the .ipk is written (one build ID, two binaries).
"""
import glob
import gzip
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
import tempfile
import threading
import time
import zipfile
from concurrent.futures import ThreadPoolExecutor

import libs

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SDK = os.environ.get('WEBOS_SDK') or os.path.join(os.environ.get('LOCALAPPDATA', ''), 'webos-sdk')
SYSROOT = os.path.join(libs.folder('webos-sdk', 'webos'), 'arm-webos-linux-gnueabi', 'sysroot')
LIB = os.path.join(SYSROOT, 'usr', 'lib')
OUT = os.path.join(ROOT, 'build', 'native')
# SHRUG_PC_OUT moves the plain PC build (pc/test/drive without --pkg) elsewhere, e.g. while the developer's own
# build/pc/shrugtv.exe is running: the integrator then builds the working tree into build/pc-wt.
PC_OUT = os.path.join(ROOT, os.environ.get('SHRUG_PC_OUT') or os.path.join('build', 'pc'))
DESKTOP = os.path.join(SDK, 'desktop')
# Headers of FFmpeg 6.1 (the TV's libavformat.so.60), only for the declarations; they fit the app's own newer 6.1 too
FFMPEG_INC = os.path.join(SDK, 'ffmpeg', 'ffmpeg-6.1.2')
DIST = os.path.join(ROOT, 'dist')
SYMBOLS = os.path.join(DIST, 'symbols')
UNSTRIPPED = os.path.join(ROOT, 'build', 'shrugtv.unstripped')   # outside OUT: OUT is packed whole
# Libraries every webOS TV has; everything else the binary needs is shipped in lib/
ON_TV = ('libc.so', 'libm.so', 'libdl.so', 'libpthread.so', 'librt.so', 'libgcc_s.so', 'libstdc++.so', 'ld-linux',
         'libSDL2-2.0.so', 'libz.so', 'libglib-2.0.so', 'libluna-service2.so', 'libpbnjson_c.so', 'libGLESv2.so',
         'libEGL.so', 'libcurl.so', 'libpthread', 'libgthread', 'libgobject', 'libgio', 'libgmodule', 'libPmLogLib',
         'libpcre', 'libffi', 'libmount', 'libblkid', 'libselinux', 'libuuid', 'libcrypto', 'libssl')
CA_BUNDLES = [os.path.join(libs.folder('cacert', 'all'), 'cacert.pem'),
              'C:/Program Files/Git/usr/ssl/certs/ca-bundle.crt', '/usr/ssl/certs/ca-bundle.crt',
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


_CLIENT_ID = []


def client_id():
    """TWITCH_CLIENT_ID from the environment, else from tools/private.py; asked once per run: a build called it up to
    five times, each a separate lookup."""
    if os.environ.get('TWITCH_CLIENT_ID'):
        return os.environ['TWITCH_CLIENT_ID']
    if not _CLIENT_ID:
        try:
            import private                  # the private workspace only
            _CLIENT_ID.append(private.secret('TWITCH_CLIENT_ID'))
        except ImportError:
            _CLIENT_ID.append('')
    return _CLIENT_ID[0]


class Ctx:
    """One build: the source tree it compiles, where its output goes, the generated files, the package."""

    def __init__(self, target, pkg=None, tree=None, out=None):
        self.target, self.pkg = target, pkg
        self.windows = False                  # the Windows app (cmd win): the PC build with a picture
        self.bid = 'unknown'                  # its build ID (build_id), compiled into crash.c and naming the .pdb
        self.commit = 'worktree'              # what a package tree was made from, for the drive runs' run.json
        self.select = select_sources          # compile_check.py: build_android.select for the Fire TV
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
CC_TIMEOUT_TV = 400           # the whole TV binary took 34-40 s on this PC (2026-12-11); 5-6 s after a one-file edit
                              # once the build ID left the flags (2026-12-21)


def run_cc(cmd, env, timeout=CC_TIMEOUT):
    """run_cc_once, with the sources and objects in a response file where the command line would be too long: Windows
    caps it at 32767 characters. The PC link passed that with about 190 objects (WinError 206, 2026-12-16), the TV
    build, all sources in one call, with 199 (2026-12-23)."""
    if os.name != 'nt' or len(subprocess.list2cmdline(cmd)) < 32000:
        return run_cc_once(cmd, env, timeout)
    files = [a for a in cmd[2:] if a.endswith(('.c', '.o')) and not a.startswith('-')]
    fd, rsp = tempfile.mkstemp(suffix='.rsp')
    with os.fdopen(fd, 'w', encoding='utf-8', newline='\n') as fh:      # forward slashes: a backslash escapes in there
        fh.write('\n'.join('"%s"' % f.replace('\\', '/') for f in files) + '\n')
    at = cmd.index(files[0])                   # in their place: the libraries stay behind them
    try:
        return run_cc_once(cmd[:at] + ['@' + rsp.replace('\\', '/')] + [a for a in cmd[at:] if a not in files], env, timeout)
    finally:
        os.remove(rsp)


def run_cc_once(cmd, env, timeout):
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
PKG_PRUNE = ('shots', 'compare', 'drawlog', 'data', 'obj', 'tree', '.zig', 'tests')   # all rebuilt by the next build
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


def current_key(pkg, rev='HEAD'):
    """tree_key of what a build of pkg would take right now, without copying anything."""
    commit = git('rev-parse', rev + '^{commit}').strip()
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
    """rel -> True for the paths of an area ("kernel+screens": of any of them); the integrator owns none."""
    if pkg == 'integrator':
        # The integrator owns no package files; its build is the bare HEAD snapshot, i.e. what is committed, without
        # any agent's working-tree files (owners.py and precommit.py know "integrator" as well).
        return lambda rel: False
    sys.path.insert(0, HERE)
    import owners
    # "kernel+screens": one build for a commit across areas, the files of all of them
    pkgs = owners.load()
    ids = [owners.area_of(pkgs, i) for i in pkg_ids(pkg)]
    if None in ids:
        sys.exit('unknown area in %s (tools/packages.json)' % pkg)
    found = owners.sets(pkgs)
    return lambda rel: owners.is_text(rel) or any(i in ids for i in owners.owners_of(pkgs, rel, found))


def drive_folders(pkg):
    """The folders of tests/drive/ a name stands for: P24 itself, or all of an area's."""
    sys.path.insert(0, HERE)
    import owners
    pkgs = owners.load()
    return [f for i in pkg_ids(pkg) for f in owners.folders(pkgs, i)]


def package_tree(pkg, rev='HEAD'):
    """build/pc-<pkg>/tree: the HEAD snapshot plus only <pkg>'s working-tree files (added, changed, deleted), so a
    half-written file of another agent never enters this build. ctx.key is tree_key of the copies, i.e. of exactly
    what is built."""
    commit, snap = snapshot(rev)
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
    print('tree %s: %s %s + %d file(s) of %s, %d removed' % (os.path.relpath(tree, ROOT), rev if rev == 'HEAD' else 'commit',
                                                            commit[:8], len(files), pkg, len(removed)))
    ctx = Ctx('pc', pkg, tree, out)
    ctx.commit = commit[:8]
    ctx.blobs = tree_blobs(commit, tree, files, removed)
    ctx.key = tree_key(commit, pkg, {rel: os.path.join(tree, rel) for rel in files}, removed)
    return ctx


def tree_blobs(commit, tree, files, removed):
    """{path: Git's checksum of the content} of a package tree: the commit's, and those of the overlaid files."""
    blobs = {}
    for line in git('ls-tree', '-r', commit).splitlines():
        what, rel = line.split('\t', 1)
        blobs[rel] = what.split()[2]
    for rel in removed:
        blobs.pop(rel, None)
    for rel in files:
        data = read_bytes(os.path.join(tree, rel))
        blobs[rel] = hashlib.sha1(b'blob %d\0' % len(data) + data).hexdigest()
    return blobs


def shown(path, base):
    """path relative to base for messages, or to the checkout when it lies there and not below base (a drive script given
    by its path is read from the working tree); as given when it lies on another drive (relpath raises ValueError)."""
    for b in (base, ROOT):
        try:
            rel = os.path.relpath(path, b)
        except ValueError:
            return path
        if not rel.startswith(os.pardir):
            return rel
    return os.path.relpath(path, base)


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


# dev_*.c the Windows app cannot leave out: playervod.c reads pv_dbg_bridged, defined in dev_playervod.c (2026-12-20)
WIN_DEV_KEEP = ('dev_playervod.c',)


def select_sources(ctx):
    """The .c files of a build: src/**/*.c without the other target's files, with the stub rule (src/stubs/<h>_stub.c
    only while none of its implementing files exists; they are named in its first lines as
    "IMPLEMENTED-BY: a.c b.c", default <h>.c) and the NEEDS-CONTRACT rule, plus the generated .c files."""
    leave = ('media_webos.c', 'hlsbridge.c') if ctx.target == 'pc' else ('media_desktop.c',)
    if ctx.windows:
        leave += ('media_desktop.c',)         # media_windows.c plays (it is empty in every other build)
    else:
        leave += ('hlsbridge_windows.c',)     # or the stub would give way to an empty file
    # dev_*.c (the galleries of the PC tests) neither go to the TV nor into the Windows app the users get; WIN_DEV_KEEP
    # names the ones a real file still links against
    files = [f for f in all_sources(ctx.src) if os.path.basename(f) not in leave and
             ((ctx.target == 'pc' and (not ctx.windows or os.path.basename(f) in WIN_DEV_KEEP)) or
              not os.path.basename(f).startswith('dev_'))]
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
    generate(ctx, ctx.select(ctx))
    ctx.prepared = ctx.select(ctx)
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


def write_if_changed(path, text):
    """Writes text to path only when it differs: an unchanged file keeps its mtime (ndk-build rebuilds by mtime)."""
    data = text.encode('utf-8')
    if read_bytes(path) == data:
        return False
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f:
        f.write(data)
    return True


BUILDID_H = """/* generated by tools/build.py: the build identity lives in shrug_buildid.c */
#ifndef SHRUG_BUILDID_H
#define SHRUG_BUILDID_H
extern const char shrug_build_id[];
extern const int shrug_version_code;
#define SHRUG_BUILD_ID shrug_build_id
#define SHRUG_VERSION_CODE shrug_version_code
#endif
"""


def buildid_files(gen, bid, code):
    """gen/shrug_buildid.h (always the same text, put in front of every file with -include) and gen/shrug_buildid.c
    (the build ID and the version code). Before, both came as -D to every file: the build ID changes with every commit
    and with every build of an open tree, so the flags of all files changed and Zig's object cache never hit; a TV
    build after a one-file edit took 18-28 s (measured 2026-12-21). Now only shrug_buildid.c changes. Returns
    (header, source); the source is written only when its text changes."""
    h, c = os.path.join(gen, 'shrug_buildid.h'), os.path.join(gen, 'shrug_buildid.c')
    write_if_changed(h, BUILDID_H)
    write_if_changed(c, '/* generated by tools/build.py */\n'
                        'const char shrug_build_id[] = "%s";\nconst int shrug_version_code = %d;\n' % (bid, code))
    return h, c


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


# Every C file of every platform and the tests; a warning stops the build. Two of -Wextra's are
# left out: a parameter a callback has to take but does not need, and an initialiser that leaves the last fields 0,
# which this code does on purpose (NetReq, skins, tour cards): a new optional field would touch every one of them.
WARNINGS = ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-missing-field-initializers']


def tv_flags(ctx, cid, ver, idh):
    """What every C file of the TV binary is compiled with (compile_check.py uses the same)."""
    inc = os.path.join(SYSROOT, 'usr', 'include')
    return ['-target', 'arm-linux-gnueabi.2.12', '-mcpu=cortex_a9', '-mfloat-abi=softfp', '-O2',
            '-std=gnu11', *WARNINGS,
            '-isystem', inc, '-isystem', os.path.join(inc, 'glib-2.0'),
            '-isystem', os.path.join(LIB, 'glib-2.0', 'include'),
            '-isystem', FFMPEG_INC,
            '-DSHRUG_CLIENT_ID="%s"' % cid,
            '-DSHRUG_VERSION="%s"' % ver,   # log, HA, companion
            '-include', idh] + include_flags(ctx)


def tv_link():
    """The libraries and link flags of the TV binary."""
    return [real('libSDL2-2.0.so'), real('libSDL2_ttf-2.0.so'),
            real('libSDL2_image-2.0.so'), real('libluna-service2.so'), real('libglib-2.0.so'),
            '-ldl', '-lpthread', '-Wl,--allow-shlib-undefined', '-Wl,-rpath,$ORIGIN/lib']


def compile_binary(ctx, allow_no_id=False, bid='unknown'):
    cid = client_id()
    if not cid and not allow_no_id:
        # a package without the ID refuses the token refresh and signs the TV out (2026-12-09)
        sys.exit('TWITCH_CLIENT_ID not found (tools/private.py or the environment); '
                 'build with --no-client-id to go on without it')
    if not cid:
        print('note: TWITCH_CLIENT_ID not found, the app will only show a hint', file=sys.stderr)
    ver = app_version(os.path.dirname(ctx.src))
    files = prepare(ctx)                # first: it may clear gen/*.c
    idh, idc = buildid_files(ctx.gen, bid, version_code(ver))   # not as -D: the object cache
    base = [zig(), 'cc'] + tv_flags(ctx, cid, ver, idh) + \
           [c for c in files if os.path.basename(c) not in ('tv_compat.c', 'shrug_buildid.c')] + \
           [tv_compat(ctx), idc] + tv_link()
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
    cmd = [zig(), 'cc', '-target', 'x86_64-windows-gnu', '-O1', '-g', '-std=gnu11', *WARNINGS,
           '-DSHRUG_DESKTOP', '-DSHRUG_CLIENT_ID="%s"' % cid] + pc_flags() + include_flags(ctx) + list(files) + \
        list(extra) + ['-o', out_exe]
    r = run_cc(cmd, ctx.env(), CC_TIMEOUT_TV)
    sys.stderr.write(r.stderr.replace(cid, '<client id>') if cid else r.stderr)
    return r.returncode == 0


def pc_cflags(ctx, cid):
    """What every C file of the PC build, the tests and the Windows app is compiled with."""
    base = ['-target', 'x86_64-windows-gnu', '-O2' if ctx.windows else '-O1', '-g', '-std=gnu11', *WARNINGS,
            '-DSHRUG_DESKTOP', '-DSHRUG_CLIENT_ID="%s"' % cid] + \
        (['-DSHRUG_WINDOWS', '-DSHRUG_VERSION="%s"' % app_version(ctx.tree)] if ctx.windows else []) + \
        pc_flags() + include_flags(ctx)
    if ctx.windows:
        # __FILE__ would put this computer's folder and user name into the released exe (publish.py check_windows found it)
        base += ['-ffile-prefix-map=%s=.' % d for r in sorted({ctx.tree, ROOT}) for d in (r, r.replace('\\', '/'))]
    else:
        # the objects are shared: a failed check names "tests/test_x.c", not the worktree that compiled it first
        base += ['-fmacro-prefix-map=%s=.' % d for d in (ctx.tree, ctx.tree.replace('\\', '/'))]
        base += ['-DSHRUG_TEST_CLOCK', '-DSDL_GetTicks=clock_ticks']        # testdrive.c, "the test clock"
    return base


def pc_libs(ctx):
    """The libraries of the PC build and the Windows app: the import libraries of the DLLs, named in full, because
    -lSDL2 would take the static libSDL2.a and miss gdi32 & co."""
    return [os.path.join(sdl_dir(n), 'lib', 'lib%s.dll.a' % n) for n in ('SDL2', 'SDL2_ttf', 'SDL2_image')] + \
        ([windows_resource(ctx), '-Wl,--subsystem,windows', '-lws2_32'] if ctx.windows else [])


def shared_dir(name):
    """build/<name> of the main checkout, one for all worktrees: objects, the pictures of the last accepted run."""
    # (relative in the main checkout itself; Git before 2.31 knows no --path-format=absolute and echoes it)
    r = subprocess.run(['git', 'rev-parse', '--git-common-dir'], cwd=ROOT, capture_output=True, text=True)
    git = r.stdout.strip() if r.returncode == 0 else ''
    top = os.path.dirname(os.path.abspath(os.path.join(ROOT, git))) if git else ROOT
    return os.path.join(top, 'build', name)


OBJ_KEEP_DAYS = 4


def object_store(kind):
    """The folder of the objects of one kind of build (pc, win, tv, android); SHRUG_OBJECTS puts all of them elsewhere."""
    d = os.path.join(os.environ.get('SHRUG_OBJECTS') or shared_dir('objects'), kind)
    os.makedirs(d, exist_ok=True)
    return d


def digest(*parts):
    h = hashlib.sha1()
    for p in parts:
        h.update((p if isinstance(p, bytes) else p.encode('utf-8')) + b'\0')
    return h.hexdigest()


class Objects:
    """The compiled objects of one kind of build, shared by all worktrees and package trees. An
    object belongs to the compiler call, the C file and the headers of the tree that file really includes (the
    compiler's own list, -MD), all by content. So an edit compiles what it touches: until 2026-12-23 every build folder
    had its own objects under a checksum over all headers, and one line in any header compiled 190 files again.
    <name>-<checksum of the C file and the call>.json lists the known header states with their object."""

    def __init__(self, kind, ctx, cc):
        self.ctx, self.cc, self.dir = ctx, cc, object_store(kind)
        self.shas = {}
        self.places = sorted({p for d in (ctx.gen, ctx.tree, ctx.out, ROOT) for p in (d, d.replace('\\', '/'))},
                             key=len, reverse=True)
        # the folders differ per commit and worktree, the objects do not depend on them (PC debug info names the tree
        # that compiled first)
        self.call = digest(*[self.plain(a) for a in cc if not re.match(r'-f(file|macro)-prefix-map=', a)])
        self.copies = [os.path.normcase(os.path.abspath(d)) + os.sep for d in    # headers copied from the toolchain
                       (os.path.join(ROOT, 'build', 'pc-include'), os.path.join(ctx.out, 'inc'))]
        # the toolchains by their last two folders: Windows keeps the AppData of a packaged app in a folder of its own
        # (Packages/<app>/LocalCache/Local/webos-sdk), and Zig names its files by that real path
        android = os.environ.get('ANDROID_HOME') or os.path.join(os.environ.get('LOCALAPPDATA', ''), 'Android', 'Sdk')
        self.tools = [os.sep + os.path.join(*os.path.normcase(os.path.abspath(d)).split(os.sep)[-2:]) + os.sep
                      for d in (SDK, android)]

    def plain(self, text):
        for p in self.places:
            text = text.replace(p, '<tree>')
        return text.replace('\\', '/')

    def name(self, path):
        """"gen/x.c" or the path in the tree; None for a file of the toolchain; '' for any other place."""
        p = os.path.abspath(path)
        low = os.path.normcase(p)
        if any(low.startswith(c) for c in self.copies):
            return None
        for base, prefix in ((self.ctx.gen, 'gen/'), (self.ctx.tree, '')):
            b = os.path.abspath(base) + os.sep
            if low.startswith(os.path.normcase(b)):
                return prefix + p[len(b):].replace(os.sep, '/')
        return None if any(t in low for t in self.tools) else ''

    def content(self, name):
        """The checksum of a file by its name(); '' when it is not there."""
        if name not in self.shas:
            base, rel = (self.ctx.gen, name[4:]) if name.startswith('gen/') else (self.ctx.tree, name)
            data = read_bytes(os.path.join(base, rel))
            self.shas[name] = hashlib.sha1(data).hexdigest() if data else ''    # at once: threads share the table
        return self.shas[name]

    def get(self, f, extra=()):
        """(object or None, compiled now, the compiler's messages) of one C file; extra: flags of this file only."""
        me = self.name(f)
        key = digest(self.call, me, self.content(me), *extra)
        stem = os.path.basename(f)[:-2]
        listing = os.path.join(self.dir, '%s-%s.json' % (stem, key[:20]))
        for v in read_json(listing, []):
            obj = os.path.join(self.dir, v['obj'])
            if os.path.exists(obj) and all(self.content(h) == s for h, s in v['headers'].items()):
                touch(listing)
                touch(obj)
                return obj, False, ''
        tmp = os.path.join(self.dir, '%s-%d-%d.tmp' % (stem, os.getpid(), threading.get_ident()))
        r = run_cc(self.cc + list(extra) + ['-MD', '-MF', tmp + '.d', '-c', f, '-o', tmp], self.ctx.env())
        said = r.stderr
        for p in self.places:
            said = said.replace(p + os.sep, '').replace(p + '/', '')
        if r.returncode:
            remove_quiet(tmp, tmp + '.d')
            return None, True, said
        named = [self.name(p) for p in dep_files(tmp + '.d')]
        headers = {n: self.content(n) for n in named if n and n != me}
        obj = '%s-%s.o' % (stem, digest(key, *['%s %s' % x for x in sorted(headers.items())])[:20])
        put(tmp, os.path.join(self.dir, obj))
        if '' in named:                     # it would change unnoticed: compiled every time
            print('build: %s includes a header outside the tree and the toolchains, its object is not reused' % me,
                  file=sys.stderr)
        else:
            known = [v for v in read_json(listing, []) if v['obj'] != obj][-7:]
            with open(tmp + '.json', 'w', encoding='utf-8') as fh:
                json.dump(known + [{'obj': obj, 'headers': headers}], fh)
            put(tmp + '.json', listing)
        remove_quiet(tmp, tmp + '.d')
        return os.path.join(self.dir, obj), True, said

    def prune(self):
        """Deletes what nobody used for OBJ_KEEP_DAYS days."""
        old = time.time() - OBJ_KEEP_DAYS * 86400
        for e in os.scandir(self.dir):
            try:
                if e.is_file() and e.stat().st_mtime < old:
                    os.remove(e.path)
            except OSError:
                pass


def read_json(path, default):
    try:
        with open(path, encoding='utf-8') as f:
            return json.load(f)
    except (OSError, ValueError):
        return default


def touch(path):
    try:
        os.utime(path)
    except OSError:
        pass


def put(src, dst):
    """os.replace; when another build has the same file open right now, it stays as it is (same name, same content)."""
    try:
        os.replace(src, dst)
    except PermissionError:
        if not os.path.exists(dst):
            raise


def remove_quiet(*paths):
    for p in paths:
        try:
            os.remove(p)
        except OSError:
            pass


def dep_files(path):
    """The files a compiler's -MD list names, the C file itself included."""
    with open(path, encoding='utf-8', errors='replace') as f:
        text = re.sub(r'\\\r?\n', ' ', f.read())
    m = re.search(r':\s', text)
    return [w.replace('\\ ', ' ').replace('\\#', '#').replace('$$', '$')
            for w in re.findall(r'(?:\\[ #]|\S)+', text[m.end():] if m else '')]


def compile_objects(ctx, files):
    """Each C file once to an object (Objects), the compiler's warnings of the ones compiled now on stderr. Returns
    {source: object} or None on an error."""
    cid = client_id()
    # the build ID changes with every build that has open edits: only crash.c gets it
    per_file = {'crash.c': ['-DSHRUG_BUILD_ID="%s"' % ctx.bid]} if ctx.windows else {}
    store = Objects('win' if ctx.windows else 'pc', ctx, [zig(), 'cc'] + pc_cflags(ctx, cid))
    with ThreadPoolExecutor(max(1, min(len(files), (os.cpu_count() or 4) - 2))) as pool:
        done = list(pool.map(lambda f: store.get(f, per_file.get(os.path.basename(f), [])), files))
    store.prune()
    for _, _, said in done:
        sys.stderr.write(said.replace(cid, '<client id>') if cid else said)
    return dict(zip(files, [o for o, _, _ in done])) if all(o for o, _, _ in done) else None


def link_pc(ctx, out_exe, objs, extra=()):
    os.makedirs(os.path.dirname(out_exe), exist_ok=True)
    cmd = [zig(), 'cc', '-target', 'x86_64-windows-gnu', '-g'] + pc_flags() + list(objs) + list(extra) + ['-o', out_exe]
    r = run_cc(cmd, ctx.env())
    sys.stderr.write(r.stderr)
    return r.returncode == 0


def pack_windows(ctx):
    """dist/windows/shrugtv.<version>.nupkg, a Chocolatey package of build/win/ (windows/choco/), and the debug symbols
    of its shrugtv.exe as dist/symbols/shrugtv-<version>-<build>-win.pdb (the next build overwrites build/win/)."""
    if not client_id():
        sys.exit('no package without TWITCH_CLIENT_ID: the app would sign every user out at the first token refresh')
    if not os.path.isdir(os.path.join(ctx.tree, 'windows', 'choco')):
        sys.exit('no Chocolatey package in this edition (no windows/choco folder): use --setup or --zip')
    ver = app_version(ctx.tree)
    archive_pdb(ctx, ver)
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


def zip_windows(ctx):
    """dist/windows/shrugtv-portable-<version>.zip: build/win/ without the debug symbols and the
    generated sources, at the top of the archive (unpacked over an older copy it replaces the program and keeps the data folder),
    and windows/portable.txt, which switches the app to its data folder beside shrugtv.exe (src/sys/winapp.c)."""
    if not client_id():
        sys.exit('no portable ZIP without TWITCH_CLIENT_ID: the app would sign every user out at the first token refresh')
    ver = app_version(ctx.tree)
    dist = os.path.join(ROOT, 'dist', 'windows')
    os.makedirs(dist, exist_ok=True)
    out = os.path.join(dist, 'shrugtv-portable-%s.zip' % ver)
    tmp = out + '.tmp'
    files = windows_files(ctx)
    with zipfile.ZipFile(tmp, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for path, arc in files:
            z.write(path, arc)
        z.write(os.path.join(ctx.tree, 'windows', 'portable.txt'), 'portable.txt')
    os.replace(tmp, out)
    print('zipped', os.path.relpath(out, ROOT), '(%.1f MB, %d files)' % (os.path.getsize(out) / 1e6, len(files) + 1))


def windows_files(ctx):
    """What the ZIP and the installer ship: [(path, name in the package)] of build/win/ without the debug symbols and the
    generated sources, and without a portable.txt or data folder someone put there."""
    files = []
    for top, dirs, names in os.walk(ctx.out):
        rel_top = os.path.relpath(top, ctx.out)
        dirs[:] = sorted(d for d in dirs if not (rel_top == '.' and d in ('gen', 'data')))
        for n in sorted(names):
            if n.lower().endswith(('.pdb', '.rsp')) or (rel_top == '.' and n.lower() == 'portable.txt'):
                continue
            files.append((os.path.join(top, n), os.path.normpath(os.path.join(rel_top, n)).replace(os.sep, '/')))
    if not any(a == 'shrugtv.exe' for _, a in files):
        sys.exit('%s has no shrugtv.exe' % shown(ctx.out, ROOT))
    return files


def find_iscc():
    """The compiler of Inno Setup 7 (https://jrsoftware.org): SHRUG_ISCC, innosetup/ in the SDK folder, or an installed one."""
    for p in (os.environ.get('SHRUG_ISCC', ''), os.path.join(os.path.dirname(DESKTOP), 'innosetup', 'ISCC.exe'),
              os.path.join(os.environ.get('LOCALAPPDATA', ''), 'Programs', 'Inno Setup 7', 'ISCC.exe'),
              os.path.join(os.environ.get('ProgramFiles', ''), 'Inno Setup 7', 'ISCC.exe'),
              os.path.join(os.environ.get('ProgramFiles(x86)', ''), 'Inno Setup 7', 'ISCC.exe')):
        if p and os.path.exists(p):
            return p
    sys.exit('ISCC.exe not found: install Inno Setup 7 (https://jrsoftware.org) or name its ISCC.exe in SHRUG_ISCC')


def setup_windows(ctx):
    """dist/windows/shrugtv-setup-<version>.exe: the files of the ZIP without portable.txt, so sign-in
    and settings are in the user's profile, as an installer for the current user (windows/setup.iss)."""
    if not client_id():
        sys.exit('no installer without TWITCH_CLIENT_ID: the app would sign every user out at the first token refresh')
    iscc = find_iscc()
    ver = app_version(ctx.tree)
    stage, dist = os.path.join(ROOT, 'build', 'win-setup'), os.path.join(ROOT, 'dist', 'windows')
    shutil.rmtree(stage, ignore_errors=True)
    for path, arc in windows_files(ctx):
        dest = os.path.join(stage, arc)
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        shutil.copyfile(path, dest)
    os.makedirs(dist, exist_ok=True)
    out = os.path.join(dist, 'shrugtv-setup-%s.exe' % ver)
    if os.path.exists(out):
        os.remove(out)
    nums = '.'.join((re.findall(r'\d+', ver) + ['0'] * 4)[:4])
    r = subprocess.run([iscc, '/Q', '/DVersion=' + ver, '/DNums=' + nums, '/DSrc=' + stage, '/DOut=' + dist,
                        '/DIcon=' + os.path.join(ctx.tree, 'windows', 'shrugtv.ico'),
                        os.path.join(ctx.tree, 'windows', 'setup.iss')],
                       capture_output=True, text=True, encoding='utf-8', errors='replace')
    if r.returncode or not os.path.exists(out):
        sys.exit('ISCC: %s%s' % (r.stdout, r.stderr))
    shutil.rmtree(stage, ignore_errors=True)
    print('installer', os.path.relpath(out, ROOT), '(%.1f MB)' % (os.path.getsize(out) / 1e6))


def archive_pdb(ctx, ver):
    """build/win/shrugtv.pdb -> dist/symbols/shrugtv-<version>-<build>-win.pdb, so a minidump or crash address of a
    packed build can be resolved later. An existing file of the same name stays: a different one would mean two
    binaries under one build ID (as write_symbols refuses for the TV)."""
    pdb = os.path.join(ctx.out, 'shrugtv.pdb')
    if not os.path.exists(pdb):
        sys.exit('%s missing: the linker wrote no debug symbols' % shown(pdb, ROOT))
    os.makedirs(SYMBOLS, exist_ok=True)
    dest = os.path.join(SYMBOLS, 'shrugtv-%s-%s-win.pdb' % (ver, ctx.bid))
    if os.path.exists(dest):
        if read_bytes(dest) != read_bytes(pdb):
            sys.exit('%s exists and differs: build %s names two binaries. Commit the open edits (or move the old file '
                     'away if its package was never installed) and pack again' % (shown(dest, ROOT), ctx.bid))
    else:
        shutil.copyfile(pdb, dest)
    print('symbols', os.path.relpath(dest, ROOT), '(%.1f MB), build %s' % (os.path.getsize(dest) / 1e6, ctx.bid))


def check_third_party(ctx):
    """Every DLL of the app must be the file third_party/libs.json names, and every library in it
    must stand in windows/THIRD-PARTY.txt with licence and source. That text goes beside
    shrugtv.exe, with the versions and checksums at its end."""
    with open(os.path.join(ctx.tree, 'windows', 'THIRD-PARTY.txt'), encoding='utf-8') as fh:
        text = fh.read()
    check_libs('windows', glob.glob(os.path.join(ctx.out, '*.dll')) + glob.glob(os.path.join(ctx.out, 'lib', '*.dll')), ctx.tree)
    check_libs('all', [os.path.join(ctx.out, 'assets', 'cacert.pem')], ctx.tree)
    missing = [n for p in libs.parts('windows', ctx.tree) for n in p['libs'] if n not in text]
    if missing:
        sys.exit('windows/THIRD-PARTY.txt does not name %s: add licence and source of each' % ', '.join(missing))
    with open(os.path.join(ctx.out, 'THIRD-PARTY.txt'), 'w', encoding='utf-8', newline='') as fh:
        fh.write(text + libs.notice('windows', ctx.tree))
    shutil.copytree(os.path.join(ctx.tree, 'windows', 'licenses'), os.path.join(ctx.out, 'licenses'))


def build_novulkan(ctx):
    """lib/novulkan/vulkan-1.dll for PCs without one (windows/novulkan.c): libmpv does not load
    without that name, and without any function it takes from it."""
    src = os.path.join(ctx.tree, 'windows', 'novulkan.c')
    text = read_bytes(src).decode()
    gone = [f for f in libs.imports(os.path.join(ctx.out, 'libmpv-2.dll'), 'vulkan-1.dll') if not re.search(r'\b%s\b' % f, text)]
    if gone:
        sys.exit('windows/novulkan.c lacks %s, which libmpv-2.dll imports' % ', '.join(gone))
    dll = os.path.join(ctx.out, 'lib', 'novulkan', 'vulkan-1.dll')
    os.makedirs(os.path.dirname(dll))
    r = run_cc([zig(), 'cc', '-target', 'x86_64-windows-gnu', '-shared', '-nostdlib', '-O2', '-s', '-Wl,-e,DllMain', src,
                '-o', dll], ctx.env())
    if r.returncode:
        sys.exit('windows/novulkan.c: ' + r.stderr)
    for n in os.listdir(os.path.dirname(dll)):      # the import library beside it
        if not n.endswith('.dll'):
            os.remove(os.path.join(os.path.dirname(dll), n))


def check_libs(platform, paths, tree):
    """Stops when a file that ships is not the one third_party/libs.json names."""
    bad = libs.wrong(platform, {os.path.basename(p): read_bytes(p) for p in paths}, tree)
    if bad:
        sys.exit('%s. "python tools/libs.py fetch" loads the listed files' % '; '.join(bad))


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


# ---- a build folder that another process holds ----
# Measured 2026-12-20: build/win could not be deleted for hours although no shrugtv.exe ran from it. An adb server held a
# handle to the folder itself (access 0x100020: the current directory it inherited from the adb client that started it);
# a folder that is a process's current directory can be emptied but neither deleted nor renamed. Defender and the
# indexer hold a new file only for moments, which the retries cover. A plain build therefore goes into <out>.new and
# replaces <out> only when complete (publish_out); lock_holders names who holds a folder, without admin rights.

LOCK_RETRIES = 6           # tries per rename/delete, 0.1 s, 0.2 s ... apart (2.1 s in all): Defender scans a new exe briefly


def _lock_scan(prefix, result):
    import ctypes
    from ctypes import wintypes as w
    k = ctypes.WinDLL('kernel32', use_last_error=True)
    nt = ctypes.WinDLL('ntdll')
    k.OpenProcess.restype = w.HANDLE
    k.GetCurrentProcess.restype = w.HANDLE
    k.DuplicateHandle.argtypes = [w.HANDLE, w.HANDLE, w.HANDLE, ctypes.POINTER(w.HANDLE), w.DWORD, w.BOOL, w.DWORD]
    k.GetFinalPathNameByHandleW.argtypes = [w.HANDLE, w.LPWSTR, w.DWORD, w.DWORD]
    k.GetFileType.argtypes = [w.HANDLE]
    k.CloseHandle.argtypes = [w.HANDLE]

    class Entry(ctypes.Structure):   # SYSTEM_HANDLE_TABLE_ENTRY_INFO_EX
        _fields_ = [('obj', ctypes.c_void_p), ('pid', ctypes.c_size_t), ('handle', ctypes.c_size_t),
                    ('access', ctypes.c_ulong), ('bt', ctypes.c_ushort), ('type', ctypes.c_ushort),
                    ('attr', ctypes.c_ulong), ('res', ctypes.c_ulong)]

    # a handle of our own to a file tells the type index of "File" (it differs between Windows builds)
    me_pid = os.getpid()
    with open(__file__, 'rb') as own:
        import msvcrt
        own_handle = msvcrt.get_osfhandle(own.fileno())
        size = 1 << 24
        while True:
            buf = ctypes.create_string_buffer(size)
            st = nt.NtQuerySystemInformation(64, buf, size, None) & 0xffffffff     # SystemExtendedHandleInformation
            if st == 0xC0000004:                                                    # STATUS_INFO_LENGTH_MISMATCH
                size *= 2
                continue
            if st:
                return
            break
    count = ctypes.c_size_t.from_buffer(buf).value
    entries = (Entry * count).from_buffer(buf, 2 * ctypes.sizeof(ctypes.c_size_t))
    ftype = next((e.type for e in entries if e.pid == me_pid and e.handle == own_handle), None)
    if ftype is None:
        return
    me, procs, name = k.GetCurrentProcess(), {}, ctypes.create_unicode_buffer(1024)
    for e in entries:
        if e.type != ftype or e.pid in (0, 4, me_pid):
            continue
        ph = procs.get(e.pid)
        if ph is None:
            ph = procs[e.pid] = k.OpenProcess(0x40, False, e.pid) or 0     # PROCESS_DUP_HANDLE
        if not ph:
            continue
        dup = w.HANDLE()
        if not k.DuplicateHandle(ph, e.handle, me, ctypes.byref(dup), 0, False, 2):   # DUPLICATE_SAME_ACCESS
            continue
        try:
            if k.GetFileType(dup) == 1 and k.GetFinalPathNameByHandleW(dup, name, 1024, 0):   # FILE_TYPE_DISK
                p = name.value[4:] if name.value.startswith('\\\\?\\') else name.value
                if os.path.normcase(p).startswith(prefix):
                    result.append((e.pid, p))
        finally:
            k.CloseHandle(dup)
    for ph in procs.values():
        if ph:
            k.CloseHandle(ph)


def lock_holders(path, timeout=20):
    if os.name != 'nt':
        return []
    full = os.path.normcase(os.path.abspath(path))
    found = []
    t = threading.Thread(target=lambda: _lock_try_scan(full, found), daemon=True)
    t.start()
    t.join(timeout)            # a handle that blocks the query must not hang the build; then nobody is named
    if t.is_alive():
        return []
    names = _process_names()
    seen, out = set(), []
    for pid, p in found:
        if (pid, p) not in seen:
            seen.add((pid, p))
            out.append((pid, names.get(pid, '?'), p))
    return out


def _lock_try_scan(prefix, found):
    try:
        _lock_scan(prefix, found)
    except Exception:          # the table layout or an API differs: naming the holder is a help, not a must
        pass


def _process_names():
    import csv
    try:
        out = subprocess.run(['tasklist', '/fo', 'csv', '/nh'], capture_output=True, text=True, timeout=10).stdout
    except (OSError, subprocess.TimeoutExpired):
        return {}
    names = {}
    for row in csv.reader(io.StringIO(out)):
        if len(row) > 1 and row[1].isdigit():
            names[int(row[1])] = row[0]
    return names


def lock_describe(path):
    hs = lock_holders(path)
    return ', '.join(sorted({'%s (pid %d)' % (n, pid) for pid, n, _ in hs}))


def _lock_retry(fn, *args):
    for i in range(LOCK_RETRIES):
        try:
            return fn(*args)
        except OSError:
            if i == LOCK_RETRIES - 1:
                raise
            time.sleep(0.1 * (i + 1))


def remove_tree_retry(path):
    """rmtree with retries; True when path is gone."""
    if not os.path.lexists(path):
        return True
    try:
        _lock_retry(shutil.rmtree, path)
        return True
    except OSError:
        return False


def prune_old_outs(out):
    """Removes <out>.old-* left by an earlier publish that could not delete them at once."""
    parent, base = os.path.split(out)
    for name in os.listdir(parent) if os.path.isdir(parent) else []:
        if name.startswith(base + '.old-'):
            shutil.rmtree(os.path.join(parent, name), ignore_errors=True)


def fresh_dir(path):
    """An empty folder at path, or at path-2, path-3 ... when path is held; returns the one made."""
    for n in range(1, 10):
        p = path if n == 1 else '%s-%d' % (path, n)
        if remove_tree_retry(p):
            os.makedirs(p)
            return p
    sys.exit('no free build folder at %s (held by %s)' % (path, lock_describe(path) or 'an unknown process'))


def _exe_locked(exe):
    try:
        open(exe, 'r+b').close()
        return False
    except PermissionError:
        return True
    except OSError:
        return False


def publish_out(stage, out, warn=None):
    """Puts the build in stage at out: renames out aside and stage in its place, or, when out itself is held (a
    process's current directory), swaps the entries inside it. A running out/shrugtv.exe, or a file in out that cannot
    be moved, leaves out untouched and the build in stage; the reason goes to warn."""
    warn = warn or (lambda m: print(m, file=sys.stderr, flush=True))
    rel = lambda p: shown(p, ROOT)            # SHRUG_PC_OUT may lie on another drive
    if not os.path.exists(out):
        _lock_retry(os.rename, stage, out)
        return out
    exe = os.path.join(out, 'shrugtv.exe')
    if os.path.exists(exe) and _exe_locked(exe):
        # the old behaviour refused to build; deleting under a running app would break it (2026-12-01)
        warn('build: %s is running, it stays; this build is in %s' % (rel(exe), rel(stage)))
        return stage
    trash = '%s.old-%d-%d' % (out, int(time.time()), os.getpid())
    try:
        _lock_retry(os.rename, out, trash)
    except OSError:
        return _publish_inside(stage, out, trash, warn)
    try:
        _lock_retry(os.rename, stage, out)
    except OSError as e:
        warn('build: %s could not take the new build (%s); this build is in %s' % (rel(out), e, rel(stage)))
        return stage
    shutil.rmtree(trash, ignore_errors=True)       # what stays held goes at the next build (prune)
    return out


def _publish_inside(stage, out, trash, warn):
    who = lock_describe(out)
    os.makedirs(trash)
    moved = []
    for name in sorted(os.listdir(out)):
        try:
            _lock_retry(os.rename, os.path.join(out, name), os.path.join(trash, name))
            moved.append(name)
        except OSError as e:
            for m in reversed(moved):             # the old build stays whole rather than half gone
                try:
                    os.rename(os.path.join(trash, m), os.path.join(out, m))
                except OSError:
                    pass
            shutil.rmtree(trash, ignore_errors=True)
            warn('build: %s is held%s (%s: %s); this build is in %s' %
                 (shown(out, ROOT), ' by ' + who if who else '', name, e.strerror or e, shown(stage, ROOT)))
            return stage
    for name in sorted(os.listdir(stage)):
        _lock_retry(os.rename, os.path.join(stage, name), os.path.join(out, name))
    remove_tree_retry(stage)
    shutil.rmtree(trash, ignore_errors=True)
    print('build: %s is held%s, its contents were swapped in place' % (shown(out, ROOT), ' by ' + who if who else ''))
    return out


def build_pc(ctx, run):
    final = None
    if ctx.pkg:
        for name in os.listdir(ctx.out) if os.path.isdir(ctx.out) else []:
            # drive_times.json: run_drive builds first, so until 2026-12-22 it never found the last run's times
            if name not in ('tree', 'gen', '.zig', 'shots', 'compare', 'drawlog', 'tests', '.lock', 'drive_times.json'):
                p = os.path.join(ctx.out, name)
                shutil.rmtree(p) if os.path.isdir(p) else os.remove(p)
    else:
        # A plain build goes into a fresh <out>.new and replaces <out> only when it is complete (publish_out): a
        # handle on <out> (an adb server whose current directory it was, Defender, a running app) used to stop the
        # build at rmtree with WinError 32.
        final = ctx.out
        prune_old_outs(final)
        ctx.out = fresh_dir(final + '.new')
        ctx.gen = os.path.join(ctx.out, 'gen')
    exe = os.path.join(ctx.out, 'shrugtv.exe')
    objs = compile_objects(ctx, prepare(ctx))         # each file once, cached by content
    # the Windows app opens no console window; its stderr goes to shrugtv.log in the data folder (app.c)
    if objs is None or not link_pc(ctx, exe, list(objs.values()), pc_libs(ctx)):
        sys.exit('compile failed')
    if ctx.windows:
        libs.copy('windows', ctx.out, ctx.tree)
        build_novulkan(ctx)
    for name in ('SDL2', 'SDL2_ttf', 'SDL2_image'):
        for dll in glob.glob(os.path.join(sdl_dir(name), 'bin', '*.dll')):
            shutil.copy(dll, ctx.out)
    shutil.copytree(os.path.join(ctx.tree, 'assets'), os.path.join(ctx.out, 'assets'))
    ca = next((c for c in CA_BUNDLES if os.path.exists(c)), None)
    if ca:
        shutil.copyfile(ca, os.path.join(ctx.out, 'assets', 'cacert.pem'))
    elif ctx.windows:
        # the bundled libcurl uses OpenSSL, which does not read the Windows certificate store: every HTTPS call
        # of the package would fail
        sys.exit('no CA bundle found (%s): install Git for Windows or put one there' % ', '.join(CA_BUNDLES[:1]))
    if ctx.windows:
        check_third_party(ctx)
    if final:
        ctx.out = publish_out(ctx.out, final, warn=lambda m: print(m, file=sys.stderr, flush=True))
        ctx.gen = os.path.join(ctx.out, 'gen')
        exe = os.path.join(ctx.out, 'shrugtv.exe')
    print('built', shown(exe, ROOT))   # SHRUG_PC_OUT may lie on another drive
    if run:
        subprocess.Popen([exe], cwd=ctx.out)
    return exe


def test_marks(ctx, jobs, objs):
    """{test: path of its pass mark}: the objects it is linked from (their names hold the contents, Objects) and the
    files it may read. Those are the tree without code, texts and drive scripts; a test that names "src" reads that
    too (test_logscan.c). Only for a package tree, whose files are known."""
    blobs = getattr(ctx, 'blobs', None)
    if not blobs:
        return {}

    def key(pred):
        return digest(*['%s %s' % x for x in sorted(blobs.items()) if pred(x[0])])
    data = key(lambda r: not r.startswith(('src/', 'docs/', 'tests/test_')) and not r.endswith(('.md', '.td')))
    code = key(lambda r: r.startswith('src/'))
    folder = object_store('passed')
    return {name: os.path.join(folder, '%s-%s' % (name, digest(
        data, code if b'"src' in read_bytes(link[0]) else '', *[os.path.basename(objs[f]) for f in link])[:20]))
        for name, _, link in jobs}


def run_tests(ctx, only=None, skip_passed=False):
    """tests/test_<m>.c + <m>.c (found anywhere below src/) + sj.c + the modules named in a first-line
    "/* LINK: jw.c utf.c */"; a test whose first lines say "NEEDS-CONTRACT: x.h" waits for that header.
    skip_passed leaves out the programs that passed with the same objects and files before."""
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
    marks = test_marks(ctx, jobs, objs)
    known = {n for n, m in marks.items() if skip_passed and os.path.exists(m)}
    if known:
        for n in known:
            touch(marks[n])
        jobs = [j for j in jobs if j[0] not in known]
        print('%d test program(s) passed before with the same code and files' % len(known))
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
        elif name in marks:
            with open(marks[name], 'w', encoding='ascii'):
                pass
        failed += r.returncode != 0
        ran += 1
    last.update({name: round(results[name][1], 2) for name in results})
    try:
        with open(times_path, 'w', encoding='utf-8') as f:
            json.dump(last, f)
    except OSError:
        pass
    if not only:
        # README.md and CLAUDE.md name only files that exist, the drive runs' ports and sign-in copies
        #; not in the public repository, which has no tools/test_*.py of ours
        for name in ('test_docs.py', 'test_drive_run.py'):
            path = os.path.join(ctx.tree, 'tools', name)
            if os.path.isfile(path):
                r = subprocess.run([sys.executable, path], capture_output=True, text=True, encoding='utf-8',
                                   errors='replace', env=dict(os.environ, PYTHONIOENCODING='utf-8'))
                print((r.stdout + r.stderr).strip() or name, '' if r.returncode == 0 else '-> FAILED')
                failed += r.returncode != 0
                ran += 1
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


def drive_words(script):
    """The words of a drive script, one list per line, comments and empty lines left out."""
    with open(script, encoding='utf-8', errors='replace') as f:
        return [l.split() for l in f if l.strip() and not l.lstrip().startswith('#')]


def user_seed(script):
    """"# DATA-DIR: user": the script runs on a copy of the portable test app's sign-in, against the real network."""
    return bool(re.search(r'^#\s*DATA-DIR:\s*user\s*$', head_lines(script, 6), re.M))


def net_start(tree, script):
    """(folder, offline): what the app of a drive script starts with. The folder is the recording
    it replays from its first request on: "# NET: <scenario>" in the script's head (written as after the word "net"),
    else its first "net" word, else tests/net itself, which holds no recording. Until 2026-12-22 the app was up before
    the first "net" and asked Twitch with the fixtures' fake token: 467 refused and 189 real calls in a full run.
    Not offline: "# NET: real", "# DATA-DIR: user" and scripts that record."""
    said = re.search(r'^#\s*NET:\s*(\S+)', head_lines(script, 6), re.M)
    nets = [w[1:] for w in drive_words(script) if w[0] == 'net' and len(w) > 1]
    if (said and said.group(1) == 'real') or user_seed(script) or any(n[0] == 'record' for n in nets):
        return '', False
    name = said.group(1) if said else nets[0][0] if nets else ''
    if not name:
        return os.path.join(tree, 'tests', 'net'), True
    if name.startswith('tree/'):
        return os.path.join(tree, *name[5:].split('/')), True
    return (name if '/' in name else os.path.join(net_dir(tree, script), name)), True


def start_lang(script):
    """The language a script says right at its start ("lang de" after nothing but "net" and "until idle"), else None.
    run_drive puts it into the data folder's prefs.json, so the first home is already in it and the word changes
    nothing. A "lang" further down still restarts the UI: some scripts need that, to load home again with a preference
    or a slow network they set before (clip_lane.td, img_lead.td)."""
    for w in drive_words(script):
        if w[0] == 'lang' and len(w) == 2:
            return w[1]
        if w[0] != 'net' and w[:2] != ['until', 'idle']:
            return None
    return None


def seed_pref(data, key, value):
    """Sets a preference in the prefs.json of a fresh data folder, unless the fixture says something else."""
    path = os.path.join(data, 'prefs.json')
    prefs = json.loads(read_bytes(path) or b'{}')
    if key not in prefs:
        prefs[key] = value
        with open(path, 'w', encoding='utf-8', newline='\n') as f:
            json.dump(prefs, f)


def extra_language(script):
    """True for a language sweep (P40/sweep_<lang>.td) that runs only before a version: all but en and de, which are shot
    in every skin. The twelve took 900 of the 4,500 s of all scripts."""
    import parity_sweep
    m = re.match(r'sweep_(\w+)\.td$', os.path.basename(script))
    return bool(m) and m.group(1) in parity_sweep.LANGS and m.group(1) not in parity_sweep.FULL_LANGS


def script_namer(tree):
    """script path -> its folder name under shots/, drawlog/ and data/: the file name, with the package in front where
    two scripts share one. Until the two memory.td (P24, P36), the four selftest.td and the two
    signed_out.td wrote into one folder, side by side at the same time."""
    stems = {}
    for f in glob.glob(os.path.join(tree, 'tests', '**', '*.td'), recursive=True):
        stems.setdefault(os.path.basename(f), []).append(f)

    def name(s):
        parts = os.path.normpath(s).split(os.sep)
        stem = os.path.splitext(parts[-1])[0]
        if len(stems.get(parts[-1], ())) < 2:
            return stem
        return '-'.join((['net'] if 'net' in parts[-4:-1] else []) + [parts[-2], stem])
    return name


def read_bytes(path):
    try:
        with open(path, 'rb') as f:
            return f.read()
    except OSError:
        return None


ports_given = set()
ports_lock = threading.Lock()


def free_port():
    """A port nothing on this PC listens on, for the companion of one app instance, another one at every call. Until
    2026-12-24 pair.td needed the shipped app's 8765, which another program held on the developer's PC, and two runs
    side by side both used 28901 and up. Below Windows' dynamic range (49152 up), above the ports
    of test_httpd and test_ws; every process starts elsewhere, so two runs do not probe the same port at once."""
    import socket
    first, count = 28900, 2000
    with ports_lock:
        for i in range(count):
            port = first + (os.getpid() * 37 + i) % count
            if port in ports_given:
                continue
            with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
                if hasattr(socket, 'SO_EXCLUSIVEADDRUSE'):
                    s.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)      # as httpd.c binds
                try:
                    s.bind(('127.0.0.1', port))
                except OSError:
                    continue
            ports_given.add(port)
            return port
    sys.exit('drive: no free port between %d and %d' % (first, first + count - 1))


PRIV_AUTH = os.path.join('priv', 'auth.json')


def auth_state(raw):
    """The sign-in in the bytes of a priv/auth.json (account.c acc__obfuscate: XOR with SHA-256(key | nonce | block
    counter), base64), or None when it does not decode. Both the PC test build and the Windows app write this one
    format with the same key; only the PC build also keeps a plain auth.json mirror, the Windows app does not."""
    import base64
    try:
        o = json.loads(raw)
        if o.get('v') != 1:
            return None
        nonce, d = base64.b64decode(o['n']), bytearray(base64.b64decode(o['d']))
        key = b'ShrugTV/webOS/auth/v1'
        for blk in range((len(d) + 31) // 32):
            ks = hashlib.sha256(key + nonce + blk.to_bytes(4, 'big')).digest()
            for i in range(min(32, len(d) - blk * 32)):
                d[blk * 32 + i] ^= ks[i]
        return json.loads(bytes(d))
    except (ValueError, KeyError, TypeError, AttributeError):    # AttributeError: JSON that is no object
        return None


def sync_auth(user, data, before):
    """After a "# DATA-DIR: user" walk: hands a token the walk refreshed in its copy back to the portable test app's
    data folder. The app signs in as a public client (no client secret), and Twitch accepts a
    refresh token only once: a walk that refreshes in its copy consumes the token the original still holds, and the
    next start of the test app would be refused and sign out. before = the bytes of priv/auth.json when the copy was
    made. Only priv/auth.json goes back, and only when the copy's still decodes as signed in (tokens, not loggedOut)
    with a refresh token other than the copied one, and the original still holds what was copied. The PC build's
    plain auth.json mirror stays in the copy: the Windows app keeps none. Nothing is ever deleted in the original.
    True when the copy holds nothing the original lacks, so it can go (drop_copy)."""
    after = read_bytes(os.path.join(data, PRIV_AUTH))
    if not after or after == before:
        return True
    dst = os.path.join(user, PRIV_AUTH)
    a, b = auth_state(after), auth_state(before) if before else None
    if not a or a.get('loggedOut') or not a.get('access') or not a.get('refresh'):
        print('drive: the walk ended signed out in its copy; %s left alone' % dst)
        return True
    if b and a.get('refresh') == b.get('refresh'):
        return True                                     # rewritten (profile, savedAt), same token: nothing to hand back
    if read_bytes(dst) != before:
        print('drive: %s changed during the walk; the refreshed token of the copy is NOT handed back, it stays in %s'
              % (dst, data))
        return False
    tmp = dst + '.tmp%d' % os.getpid()
    with open(tmp, 'wb') as fh:
        fh.write(after)
    os.replace(tmp, dst)
    print('drive: the walk refreshed the sign-in; priv/auth.json handed back to %s' % user)
    return True


def drop_copy(data):
    """Deletes the copy of the test app's data folder after a "# DATA-DIR: user" walk: until 2026-12-24 every such run
    left a working sign-in in build/pc-<pkg>/data/<script>/."""
    for _ in range(10):
        shutil.rmtree(data, ignore_errors=True)
        if not os.path.exists(data):
            return
        time.sleep(0.2)                                 # the killed app or a virus scanner still holds a file
    print('drive: the copy of the sign-in could not be deleted, please do: %s' % data)


def portable_test_mod():
    """tools/portable_test.py: the folder of the portable test app (target()), its sign-in, its lock test.lock and the
    check for a running copy, shared so that drive walks and portable_test runs never use the sign-in at once."""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import portable_test
    return portable_test


def run_drive(ctx, scripts, opts=None):
    """Runs drive scripts against the package's PC build: hidden window, software renderer, fake wall clock, net
    replay from tests/net/<folder of the script>/ ("net <scenario>"), a fresh data dir build/pc-<pkg>/data/<script>/ (seeded by a
    "# DATA-DIR:" line) unless SHRUG_DATA_DIR is set; shots in build/pc-<pkg>/shots/<script>/ (script_namer). Exit code
    per script. After the run the draw logs of the language sweeps are checked (parity_sweep.check_run), and
    --baseline compares all pictures with the last accepted ones, --accept takes them over (tools/shotbase.py)."""
    opts = opts or {}
    every = sorted(glob.glob(os.path.join(ctx.tree, 'tests', 'drive', '*', '*.td')))
    left_out, named = [], bool(scripts)
    if not scripts:
        scripts = every if ctx.pkg in (None, 'integrator') else \
            [s for s in every if os.path.basename(os.path.dirname(s)) in drive_folders(ctx.pkg)]
        if not opts.get('--languages'):
            left_out = [s for s in scripts if extra_language(s)]
            scripts = [s for s in scripts if s not in left_out]
            if left_out:
                print('drive: %d language sweeps left out, --languages runs them too (before a version)' % len(left_out))
    if not scripts:
        sys.exit('no drive script in tests/drive/%s/' % (ctx.pkg or '*'))
    near = drive_folders(ctx.pkg) if ctx.pkg not in (None, 'integrator') else []
    found = []
    for s in scripts:
        hits = [c for c in [s, os.path.join(ctx.tree, s), os.path.join(ctx.tree, 'tests', 'drive', s)] +
                [os.path.join(ctx.tree, 'tests', 'drive', d, s) for d in near]
                if os.path.isfile(c)]
        if not hits:
            sys.exit('no drive script %s (a path, or a name in tests/drive/%s/)' % (s, ctx.pkg or '<pkg>'))
        found.append(os.path.abspath(hits[0]))
    # A script on the developer's sign-in refreshes the token: without the client ID Twitch refuses it (400), the
    # start page is the sign-in and the script fails late and unclear. Stop before building.
    user = [shown(s, ctx.tree) for s in found if user_seed(s)]
    if user and not opts.get('--user'):
        # on 2026-12-23 three runs of other agents used the real sign-in without meaning to
        if named:
            sys.exit('drive: "# DATA-DIR: user" uses the real sign-in of the portable test app, only with --user: %s'
                     % ', '.join(user))
        print('drive: %d script(s) on the real sign-in left out, --user runs them too' % len(user))
        unasked = [s for s in found if user_seed(s)]
        left_out += unasked
        found = [s for s in found if s not in unasked]
        user = []
        if not found:
            sys.exit('drive: nothing left to run without --user')
    if user and not client_id():
        sys.exit('TWITCH_CLIENT_ID not found (tools/private.py or the environment), needed by "# DATA-DIR: user" '
                 'in %s: set it in the environment'
                 % ', '.join(user))
    pt = portable_test_mod()
    if user and 'SHRUG_DATA_DIR' not in os.environ:
        # The sign-in of these walks is the portable test app's: stop before building if it has
        # none or is open by hand (two processes on one sign-in use up each other's refresh token).
        if not pt.signed_in(pt.target()):
            sys.exit('drive: the portable test app %s is not signed in (no data\\priv\\auth.json), needed by '
                     '"# DATA-DIR: user" in %s: python tools/portable_test.py status' % (pt.target(), ', '.join(user)))
        if pt.running_here(pt.target()):
            sys.exit('drive: shrugtv.exe in %s is open, close it first ("# DATA-DIR: user" uses its sign-in)'
                     % pt.target())
    exe = build_pc(ctx, run=False)
    have = contracts(ctx.src)
    # Side by side, one instance per two CPU threads: with the test clock nobody sleeps through a
    # wait, an instance keeps its core busy (40 scripts, eight at a time: 163 CPU s in 227 s). Measured 2026-12-23 with
    # 16 threads: all 163 offline scripts eight at a time 197 s, sixteen at a time 205 s, and eleven instead of one
    # missed a budget. Each gets its own data, shot and drawlog dirs (by script) and its own free companion
    # port (free_port); the frame budgets count the thread's own CPU cycles (SHRUG_FRAME_CLOCK=cpu, app.c), not wall
    # time, and are 25 % wider (SHRUG_FRAME_SLACK, testdrive.c: shared caches and cores, up to +13 % measured). One
    # lane stays serial: the walks on the test app's sign-in (one refresh token, test.lock). Longest first, from the
    # times of the last run (drive_times.json).
    # SHRUG_DRIVE_JOBS=1 or --serial runs one at a time with wall-clock budgets as before.
    import threading
    from concurrent.futures import ThreadPoolExecutor
    jobs = 1 if opts.get('--serial') else int(os.environ.get('SHRUG_DRIVE_JOBS') or max(3, (os.cpu_count() or 4) // 2))
    tpath = os.path.join(ctx.out, 'drive_times.json')
    try:
        times = json.load(open(tpath, encoding='utf-8'))
    except (OSError, ValueError):
        times = {}
    out_lock = threading.Lock()

    def emit(line):
        with out_lock:
            print(line, flush=True)

    # Repeated at the end: slow = failed with the test clock, once more in real time; then alone = missed only a time
    # budget side by side, once more with nothing beside it. What fails there has failed.
    alone, slow, again_lock = [], [], threading.Lock()
    budget_line = re.compile(r'\(assert (?:frame_us|key_frame_ms|fade_capture_us)\b')
    name_of, ran = script_namer(ctx.tree), {}        # ran: name -> passed

    def one(s, extra, last=False):
        if not needs_met(s, have):
            emit('%-40s skipped (needs a contract header not in the tree yet)' % shown(s, ctx.tree))
            return 0
        stem = name_of(s)
        env = ctx.env()
        env.update(extra)
        env.update({'SHRUG_SCRIPT_FILE': s,
                    'SHRUG_SHOT_DIR': os.path.join(ctx.out, 'shots', stem),
                    'SHRUG_DRAWLOG_DIR': os.path.join(ctx.out, 'drawlog', stem),
                    'SHRUG_NET_DIR': net_dir(ctx.tree, s),
                    'SDL_RENDER_DRIVER': os.environ.get('SHRUG_RENDERER', 'software')})
        env.setdefault('SHRUG_COMPANION_PORT', str(free_port()))
        env['SHRUG_NET_REPLAY'], offline = net_start(ctx.tree, s)
        env['SHRUG_NET_OFFLINE'] = '1' if offline else ''      # netreplay.c refuses and counts a real request then
        env['LANG'] = 'en_US.UTF-8'                            # the "system" language is English on every PC
        env.pop('LC_ALL', None)
        env.pop('LC_MESSAGES', None)
        env.setdefault('SHRUG_FAKE_NOW', '2026-12-01T12:00:00Z')
        if not offline or opts.get('--real-time') or re.search(r'^#\s*TIME:\s*real\b', head_lines(s, 6), re.M):
            env['SHRUG_REAL_TIME'] = '1'                       # testdrive.c, "the test clock"
        seed = re.search(r'^#\s*DATA-DIR:\s*(\S+)', head_lines(s, 6), re.M)
        auth_seed = None
        walk_lock = None
        copy = None
        if 'SHRUG_DATA_DIR' not in env:
            # A fresh data dir per script, so a run never writes anybody's own sign-in and starts from the same state
            # every time. "# DATA-DIR: <folder of the tree>" seeds it with a fixture (tests/fixtures/<pkg>/...);
            # "# DATA-DIR: user" seeds it with a copy of data\ of the portable test app (tools/portable_test.py,
            # %SHRUG_PORTABLE_TEST% or %USERPROFILE%\ShrugTV-Test) for walks against the live
            # network that need a real sign-in. Until 2026-12-21 that was %APPDATA%/ShrugTV/shrugtv-webos, the PC
            # build's own folder, signed out since. The original is only read, except
            # priv/auth.json afterwards (sync_auth). The walk holds the test app's test.lock (the same as
            # portable_test.py run) from the copy until sync_auth, and is refused while the test app is open.
            data = os.path.join(ctx.out, 'data', stem)
            shutil.rmtree(data, ignore_errors=True)
            if seed and seed.group(1) == 'user':
                root = pt.target()
                user = os.path.join(root, 'data')
                walk_lock = pt.Lock(os.path.join(root, 'test.lock')).__enter__()
                if pt.running_here(root):
                    walk_lock.__exit__(None, None, None)
                    emit('drive: shrugtv.exe in %s is open, close it first' % root)
                    return 1
                copy = data
                shutil.copytree(user, data)
                if extra.get('SHRUG_NO_TOKEN_REFRESH'):
                    # a copy that never refreshes: the lock only for the copy, nothing to hand back
                    walk_lock.__exit__(None, None, None)
                    walk_lock = None
                else:
                    auth_seed = (user, data, read_bytes(os.path.join(user, PRIV_AUTH)))
            elif seed:
                shutil.copytree(os.path.join(ctx.tree, seed.group(1)), data)
            else:
                os.makedirs(data)
            if not user_seed(s) and start_lang(s):
                seed_pref(data, 'pref_app_language', start_lang(s))
            env['SHRUG_DATA_DIR'] = data
        # try/finally: the hand-back and the lock also run when build.py is interrupted (Ctrl+C) or fails while the
        # walk runs. A walk that refreshed has used up the original's refresh token; without sync_auth the new one
        # would live only in this copy, and drop_copy deletes the copy as soon as nothing in it is needed any more.
        p = None
        try:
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
        finally:
            if p is not None and p.poll() is None:
                # interrupted: stop the walk before reading its sign-in, so it cannot write after the hand-back
                if os.name == 'nt':
                    subprocess.run(['taskkill', '/F', '/T', '/PID', str(p.pid)], capture_output=True)
                else:
                    p.kill()
                try:
                    p.wait(timeout=15)
                except subprocess.TimeoutExpired:
                    pass
            try:
                if copy and (not auth_seed or sync_auth(*auth_seed)):
                    drop_copy(copy)
            finally:
                if walk_lock:
                    walk_lock.__exit__(None, None, None)
        with open(os.path.join(env['SHRUG_SHOT_DIR'], 'log.txt'), 'w', encoding='utf-8') as f:
            f.write(log)
        fails = [l for l in log.splitlines() if 'testdrive FAIL' in l]
        if code == 0 and (fails or 'testdrive PASS' not in log):
            # the app's own way out returns 0: a script whose Back closed the app early read as passed although it had
            # failed lines or never reached its end
            code = 1
            if 'testdrive PASS' not in log:
                fails.append('testdrive FAIL: the app ended before the script did')
        took = time.time() - t0
        times[stem] = round(took, 1)
        ran[stem] = code == 0
        with open(os.path.join(env['SHRUG_SHOT_DIR'], 'run.json'), 'w', encoding='utf-8') as f:
            json.dump({'script': shown(s, ctx.tree).replace(os.sep, '/'), 'commit': ctx.commit, 'ok': code == 0,
                       'seconds': times[stem], 'when': time.strftime('%Y-%m-%d %H:%M')}, f)
        real = [l for l in fails if not budget_line.search(l) and 'problem(s)' not in l]
        if code == 1 and not last and extra.get('SHRUG_FRAME_SLACK') and fails and not real:
            # only time budgets missed side by side: once more alone at the end with the exact budgets; hero missed
            # them in three of four full runs on 2026-12-21 and passed alone every time
            with again_lock:
                alone.append(s)
            emit('%-40s time budget missed side by side, again alone at the end (%.1f s)%s'
                 % (shown(s, ctx.tree), took, ''.join('\n    ' + l for l in fails)))
            return 0
        if code == 1 and not last and not env.get('SHRUG_REAL_TIME'):
            # the test clock skips what no thread works on; a script that waits for something outside of the program
            # (a socket, another clock) can miss it: once more in real time at the end
            with again_lock:
                slow.append(s)
            emit('%-40s FAILED %s with the test clock, again in real time at the end (%.1f s)%s'
                 % (shown(s, ctx.tree), code, took, ''.join('\n    ' + l for l in fails)))
            return 0
        word = 'ok' if code == 0 else 'FAILED %s' % code
        if code == 0 and s in slow:
            word = 'ok in real time only, its first lines need "# TIME: real"'
        emit('%-40s %s (%.1f s)%s' % (shown(s, ctx.tree), word, took, ''.join('\n    ' + l for l in fails)))
        return code != 0

    lane_env = {'SHRUG_FRAME_CLOCK': 'cpu', 'SHRUG_FRAME_SLACK': '1.25'} if jobs > 1 else {}

    def repeat(run, side_by_side):
        """The scripts that failed with the test clock once more in real time; many are a real break, not the clock."""
        if len(slow) > 20:
            print('drive: %d scripts failed, not repeated in real time' % len(slow))
            return len(slow)
        real = {'SHRUG_REAL_TIME': '1'}
        with ThreadPoolExecutor(max_workers=side_by_side) as ex:
            n = sum(ex.map(lambda s: run(s, real), [s for s in slow if not user_seed(s)]))
        return n + sum(one(s, dict(lane_env, **real)) for s in slow if user_seed(s))

    order = sorted(found, key=lambda s: -times.get(name_of(s), 60.0))
    t_all = time.time()
    if jobs <= 1:
        failed = sum(one(s, {}) for s in order) + repeat(one, 1)
    else:
        # Three pools at once, each longest first: the serial lane; the scripts with frame budgets, at most eight at a
        # time (with 24 instances the software renderer of category drew 12.8 ms against 8 even as the best of four
        # frames, shared memory bandwidth, 2026-12-21; testdrive.c now takes the best of eight, 150 ms apart); and the rest on the other slots. Until 2026-12-21 the budget
        # scripts waited for their eight places inside the shared pool and held its slots meanwhile.
        def budgeted(s):
            return 'frame_us' in read_bytes(s).decode('utf-8', 'replace')
        # The walks on the test app's sign-in: every app start refreshes the token, and Twitch takes a refresh token
        # only once. So the shortest walk runs first with refresh and hand-back (the token is then fresh for about
        # four hours), the others then side by side on copies with SHRUG_NO_TOKEN_REFRESH=1, as
        # requires of copies. Until 2026-12-21 all seven ran one after the other: 317 s, the whole run's length.
        walks = sorted([s for s in order if user_seed(s)], key=lambda s: times.get(name_of(s), 60.0))
        first = walks[:1]
        copies = walks[1:]
        budget = [s for s in order if not user_seed(s) and budgeted(s)]
        rest = [s for s in order if not user_seed(s) and not budgeted(s)]
        n_budget = min(8, max(1, jobs // 3))
        n_rest = max(1, jobs - 1 - n_budget)
        first_done = threading.Event()
        if not first:
            first_done.set()

        def pooled(s, more=None):
            return one(s, dict(lane_env, **(more or {})))

        def copied(s):
            first_done.wait()
            return pooled(s, {'SHRUG_NO_TOKEN_REFRESH': '1'})

        def run_lane():
            try:
                return sum(one(s, lane_env) for s in first)
            finally:
                first_done.set()

        with ThreadPoolExecutor(max_workers=1) as lx, ThreadPoolExecutor(max_workers=n_budget) as bx, \
                ThreadPoolExecutor(max_workers=n_rest) as ex:
            lane_f = lx.submit(run_lane)
            copy_f = [ex.submit(copied, s) for s in sorted(copies, key=lambda s: -times.get(name_of(s), 60.0))]
            budget_f = [bx.submit(pooled, s) for s in budget]
            failed = sum(ex.map(pooled, rest)) + sum(f.result() for f in budget_f) + sum(f.result() for f in copy_f) \
                + lane_f.result()
        failed += repeat(pooled, n_rest)
        for s in alone:
            # alone with the exact budgets (SLACK 1 widens nothing), the thread's own CPU time and the best of eight
            # frames: on 2026-12-21 hero and livecard sat at 8.1 to 8.7 ms against 8 even alone on the wall clock
            env = {'SHRUG_FRAME_CLOCK': 'cpu', 'SHRUG_FRAME_SLACK': '1'}
            if s in slow:
                env['SHRUG_REAL_TIME'] = '1'
            failed += one(s, env, last=True)
    try:
        with open(tpath, 'w', encoding='utf-8') as fh:
            json.dump(times, fh, indent=0, sort_keys=True)
    except OSError:
        pass
    print('drive: %d script(s) in %.0f s, %d side by side' % (len(found), time.time() - t_all, jobs))
    langs = [n[6:] for n in sorted(ran) if n.startswith('sweep_') and ran[n]]
    if langs:
        import parity_sweep
        failed += parity_sweep.check_run(langs, ctx.out, ctx.tree) > 0
    if opts.get('--baseline') or opts.get('--accept'):
        import shotbase
        if opts.get('--baseline'):
            shotbase.report(ctx.out, sorted(ran), tree=ctx.tree)
        if opts.get('--accept'):
            known = {name_of(s) for s in every}
            whole = known - {name_of(s) for s in left_out} <= set(ran)
            shotbase.accept(ctx.out, sorted(ran), known=known if whole else ())
        else:
            print('baseline: take these pictures over with python tools/shotbase.py accept%s' %
                  (' --pkg ' + ctx.pkg if ctx.pkg else ' --out ' + shown(ctx.out, ROOT)))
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
    check_libs('webos', glob.glob(os.path.join(OUT, 'lib', '*')), tree)
    import ffmpeg_lg                    # it imports this file
    own = ffmpeg_lg.make()              # built here, so libs.json lists its sources instead
    if own:
        shutil.copyfile(own, os.path.join(OUT, 'lib', ffmpeg_lg.NAME))
        shipped = sorted(shipped + [ffmpeg_lg.NAME])
    else:
        print("note: no FFmpeg of our own in this package, TS streams play on webOS 26 only (python tools/libs.py fetch "
              'webos)', file=sys.stderr)
    check_tv_symbols()
    shutil.copytree(os.path.join(tree, 'assets'), os.path.join(OUT, 'assets'))
    ca = next((c for c in CA_BUNDLES if os.path.exists(c)), None)
    if ca:
        shutil.copyfile(ca, os.path.join(OUT, 'assets', 'cacert.pem'))
        check_libs('all', [os.path.join(OUT, 'assets', 'cacert.pem')], tree)
    else:
        print('note: no CA bundle found, the TV\'s own is used', file=sys.stderr)
    # every file of pkg/ (appinfo.json, icon.png, largeIcon.png, splash.png, ...) next to the binary (cr_P05.md 2)
    for f in sorted(os.listdir(os.path.join(tree, 'pkg'))):
        if os.path.isfile(os.path.join(tree, 'pkg', f)):
            shutil.copyfile(os.path.join(tree, 'pkg', f), os.path.join(OUT, f))
    with open(os.path.join(tree, 'pkg', 'appinfo.json'), encoding='utf-8') as f:
        return json.load(f), shipped


_EPOCH = []


def source_epoch():
    """The time every file of the .ipk carries: SOURCE_DATE_EPOCH, else the commit time of HEAD. With time.time()
    two builds of one commit gave two .ipk files; now they are byte for byte the same when the binary is
."""
    if not _EPOCH:
        v = os.environ.get('SOURCE_DATE_EPOCH') or git('log', '-1', '--format=%ct').strip()
        _EPOCH.append(int(v) if v.isdigit() else int(time.time()))
    return _EPOCH[0]


def add(tar, name, data=None, mode=0o644, directory=False, dir_mode=0o755):
    info = tarfile.TarInfo(name)
    info.mtime = source_epoch()
    if directory:
        info.type, info.mode = tarfile.DIRTYPE, dir_mode
        tar.addfile(info)
        return
    info.size, info.mode = len(data), mode
    tar.addfile(info, io.BytesIO(data))


def targz(fill):
    buf = io.BytesIO()
    with gzip.GzipFile(fileobj=buf, mode='wb', mtime=source_epoch()) as gz:   # the gzip header has a time too
        with tarfile.open(fileobj=gz, mode='w', format=tarfile.GNU_FORMAT) as tar:
            fill(tar)
    return buf.getvalue()


def ar_member(name, data):
    # Member names without the GNU trailing slash, as dpkg-deb and ares-package write them
    header = name.ljust(16) + str(source_epoch()).ljust(12) + '0'.ljust(6) + '0'.ljust(6) + \
        '100644'.ljust(8) + str(len(data)).ljust(10) + '`\n'
    return header.encode('ascii') + data + (b'\n' if len(data) % 2 else b'')


def verify_ipk(ipk):
    """webosbrew's check of the package against the libraries of every webOS from 5 on, when it is installed (Debian
    packages webosbrew-toolbox-ipk-verify, -elf-verify and -fw-symbols, on this computer or in its WSL).
    It looks at the program and what that links; a library opened by name (libshrugff.so) is given to -elf-verify. The
    answer is for reading: it does not stop the build."""
    names = ('webosbrew-ipk-verify', 'webosbrew-elf-verify')
    here = [] if all(shutil.which(n) for n in names) else ['wsl.exe', '--']
    if here and (os.name != 'nt' or not shutil.which('wsl.exe') or subprocess.run(
            here + ['which', *names], capture_output=True, stdin=subprocess.DEVNULL).returncode):
        print('note: package not checked against older webOS (webosbrew-ipk-verify is not installed)')
        return

    def path(p):
        p = os.path.abspath(p).replace('\\', '/')
        return '/mnt/%s%s' % (p[0].lower(), p[2:]) if here else p
    own = os.path.join(OUT, 'lib', 'libshrugff.so')
    for cmd in [['webosbrew-ipk-verify', '--format', 'plain', '--details', '-r', '>=5', path(ipk)]] + \
            ([['webosbrew-elf-verify', '-r', '>=5', '-e', path(own)]] if os.path.exists(own) else []):
        r = subprocess.run(here + cmd, capture_output=True, text=True, encoding='utf-8', errors='replace', stdin=subprocess.DEVNULL)
        print('%s: %s' % (cmd[0], 'ok' if r.returncode == 0 else 'exit code %d' % r.returncode))
        if r.returncode:
            print((r.stdout + r.stderr).strip()[-6000:])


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


# What each command takes. Anything else stops the call: "drive --help" once ran every script, the ones on the real
# sign-in included, and "test --only a b" silently left b out.
VALUED = ('--pkg', '--only', '--rev')
KNOWN = {
    'tv': ('--head', '--no-client-id', '--legacy', '--pkg'),            # --pkg: refused below with its reason
    'pc': ('--pkg', '--rev', '--no-run', '--skip-passed'),
    'test': ('--pkg', '--rev', '--only', '--with-pc', '--skip-passed'),
    'drive': ('--pkg', '--rev', '--user', '--baseline', '--accept', '--languages', '--real-time', '--serial'),
    'win': ('--no-run', '--pack', '--zip', '--setup', '--no-client-id', '--pkg'),
}


def main(argv):
    if (argv and argv[0] == 'help') or '-h' in argv or '--help' in argv:
        print(__doc__)                # not a TV build: "--help" used to fall through to "tv"
        return
    cmd = argv[0] if argv and not argv[0].startswith('-') else 'tv'
    if cmd not in KNOWN:
        print(__doc__, file=sys.stderr)
        sys.exit('unknown command %s' % cmd)
    rest = argv[1:] if argv and not argv[0].startswith('-') else argv
    opts, args, i = {}, [], 0
    while i < len(rest):
        a = rest[i]
        if a.startswith('-') and a not in KNOWN[cmd]:
            sys.exit('%s does not know %s; it takes %s' % (cmd, a, ' '.join(KNOWN[cmd])))
        if a in VALUED:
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
    if args and cmd != 'drive':
        sys.exit('%s takes no "%s"%s' % (cmd, ' '.join(args),
                                         ' (several tests: --only test_a,test_b)' if cmd == 'test' else ''))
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
        verify_ipk(out)
        print('built', os.path.relpath(out, ROOT), '(%d KB), shipped libraries: %s' %
              (os.path.getsize(out) // 1024, ', '.join(shipped) or 'none'))
        print('symbols', os.path.relpath(sym, ROOT), '(%d KB), build %s' % (os.path.getsize(sym) // 1024, bid))
        return
    if cmd == 'win':
        if pkg:
            sys.exit('the Windows app is built from the whole tree (no --pkg)')
        if not os.path.isdir(os.path.join(ROOT, 'windows')):
            sys.exit('no windows/ folder: this tree cannot build the Windows app')
        pack = '--pack' in sys.argv
        zipped = '--zip' in sys.argv
        setup = '--setup' in sys.argv
        no_id = bool(opts.get('--no-client-id'))
        if not client_id() and (pack or zipped or setup or not no_id):
            # like the TV build: without the ID the app cannot refresh its token
            sys.exit('TWITCH_CLIENT_ID not found (tools/private.py or the environment); build with --no-client-id '
                     'to go on without it (not with --pack, --zip or --setup)')
        if setup:
            find_iscc()                      # before the build, not after it
        ctx = Ctx('pc', out=os.path.join(ROOT, 'build', 'win'))
        ctx.windows = True
        ctx.bid = build_id(None, no_id and not client_id())
        build_pc(ctx, run=not opts.get('--no-run') and not (pack or zipped or setup))
        if pack:
            pack_windows(ctx)
        if zipped:
            zip_windows(ctx)
        if setup:
            setup_windows(ctx)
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
        rev = opts.get('--rev') or 'HEAD'
        if marks and opts.get('--skip-passed'):
            key = current_key(pkg, rev)
            done = [m for m in marks if os.path.exists(pass_mark(key, m))]
            for m in done:
                print('build: %s --pkg %s skipped, this tree passed already (%s)' % (m, pkg, key[:12]))
        run_pc = with_pc and 'pc' not in done
        run_main = cmd not in done
        if not run_pc and not run_main:
            return
        with PkgLock(pkg_out(pkg)):
            ctx = package_tree(pkg, rev)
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
        run_tests(ctx, opts['--only'].split(',') if '--only' in opts else None, bool(opts.get('--skip-passed')))
    elif cmd == 'drive':
        run_drive(ctx, args, opts)


def report_failure(argv):
    """main, and on any abort a last line "build failed: <reason>" and exit code 1 (130 on Ctrl+C): a filtered output
    (grep, tail) used to swallow the reason, and a test then ran against a missing exe."""
    try:
        main(argv)
    except SystemExit as e:
        if e.code in (None, 0):
            raise
        reason = e.code if isinstance(e.code, str) else 'exit code %s' % e.code
        sys.stdout.flush()
        if isinstance(e.code, str):
            print(e.code, file=sys.stderr)
        last = [ln.strip() for ln in reason.strip().splitlines() if ln.strip()]
        print('build failed: %s' % (last[0] if len(last) == 1 else ' / '.join(last[:2])), file=sys.stderr, flush=True)
        sys.exit(e.code if isinstance(e.code, int) else 1)
    except KeyboardInterrupt:
        sys.stdout.flush()
        print('build failed: interrupted', file=sys.stderr, flush=True)
        sys.exit(130)
    except Exception as e:
        import traceback
        traceback.print_exc()
        sys.stdout.flush()
        print('build failed: %s: %s' % (type(e).__name__, e), file=sys.stderr, flush=True)
        sys.exit(1)


if __name__ == '__main__':
    report_failure(sys.argv[1:])
