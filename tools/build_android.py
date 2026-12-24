#!/usr/bin/env python3
"""Builds the C core as the Android TV app (.apk), the standard app on the Fire TV since 2026-12-12.

  python tools/build_android.py                 dist/android/shrugtv-c_<version>.apk (armeabi-v7a + x86);
                                                shrugtv-<version>.apk in the public edition
  python tools/build_android.py --abi x86       one ABI only (emulator: x86, Fire TV Stick AFTKRT: armeabi-v7a)
  python tools/build_android.py --probe live    the probe's top streams recording (video probe) instead of home
  python tools/build_android.py --no-probe      without the net recording and the signed-in data dir
  python tools/build_android.py --debuggable    run-as and debuggers work; slower, never for the Fire TV: Android
                                                then checks every JNI call and compiles no Java ahead (ExoPlayer).
                                                Probe builds are debuggable, android_measure.py needs run-as

What it is: the same sources as the TV build (tools/build.py's selection and generators), with media_android.c in
place of media_webos.c and hlsbridge.c (ExoPlayer, android/java/.../ShrugPlayer.java), compiled by the NDK's ndk-build together with SDL2, SDL2_ttf
and SDL2_image from source; SDL's Java activity plus android/ (manifest, ShrugActivity, banner and icon taken over from
the Kotlin app) make the APK, packed with aapt2, d8, zipalign and apksigner, without Gradle. SHRUG_ANDROID marks the
few places that differ from the TV (syslang.c, netreplay.c, playstart.c); src/app/android_main.c is the entry.

A probe build carries tests/net/P20/cliplane as a net recording (home with followed channels and clip rows, channel
page) and tests/drive/P20/data_cliplane as the data dir, with the drive scripts' fake clock (SHRUG_FAKE_NOW): the app
starts signed in and answers every request from the recording, so it shows home offline. --no-probe uses
the real network: libcurl over mbedTLS is built from source too (android/curl/curl_config.h).

Needs (outside the repo): the Android SDK with build-tools and a platform in %LOCALAPPDATA%\\Android\\Sdk (or
ANDROID_HOME), NDK r30 below it in ndk/, a JDK (Android Studio's jbr), and the sources of SDL2, SDL2_ttf, SDL2_image,
curl and Mbed TLS, whose versions stand in third_party/libs.json ("python tools/libs.py fetch android" loads them into
%LOCALAPPDATA%\\webos-sdk\\android). The signing key is KEYSTORE, or the file in SHRUG_KEYSTORE with its password in
SHRUG_KEYSTORE_PW.
ExoPlayer's libraries (LIBS, pinned by sha256) are fetched once from Google's and Maven Central's repositories into
%LOCALAPPDATA%\\webos-sdk\\android\\libs.
"""
import glob
import hashlib
import os
import re
import shutil
import subprocess
import sys
import urllib.request
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build  # noqa: E402  (tools/build.py: selection, generators, client id)
import libs as listed  # noqa: E402  (tools/libs.py: the libraries' versions)

ROOT = build.ROOT
OUT = os.path.join(ROOT, 'build', 'android')
DIST = os.path.join(ROOT, 'dist', 'android')
SDK = os.environ.get('ANDROID_HOME') or os.path.join(os.environ.get('LOCALAPPDATA', ''), 'Android', 'Sdk')
SRC3 = os.path.join(build.SDK, 'android')
SDL, SDL_TTF, SDL_IMAGE, CURL, MBEDTLS = (listed.folder(n, 'android') for n in ('SDL2', 'SDL2_ttf', 'SDL2_image', 'curl', 'Mbed TLS'))
JDK = os.environ.get('JAVA_HOME') or r'C:\Program Files\Android\Android Studio\jbr'
with open(os.path.join(ROOT, 'res_webos', 'edition.txt'), encoding='utf-8') as _f:
    PUBLIC = _f.read().strip() == 'oss'
# The public edition is the update of the Kotlin app 2.x: same package and key, OldAppImport.java takes its data over
PACKAGE, LABEL, NAME = ('com.shrug.shrugtv', 'ShrugTV', 'shrugtv-') if PUBLIC else \
    ('com.shrug.shrugtv.c', 'ShrugTV C', 'shrugtv-c_')
KEYSTORE = os.environ.get('SHRUG_KEYSTORE') or \
    os.path.join(os.environ.get('LOCALAPPDATA', ''), 'Android', 'shrugtv-c.jks')
KEYSTORE_PW = os.environ.get('SHRUG_KEYSTORE_PW', 'android')
ABIS = ('armeabi-v7a', 'x86')
MIN_SDK, TARGET_SDK = 24, 34       # 24: getifaddrs (debugpage.c, companion)


def newest(pattern):
    hits = sorted(glob.glob(pattern))
    if not hits:
        sys.exit('missing: ' + pattern)
    return hits[-1]


def tool(name):
    return os.path.join(newest(os.path.join(SDK, 'build-tools', '*')), name)


def run(cmd, **kw):
    r = subprocess.run(cmd, **kw)
    if r.returncode:
        for o in (r.stdout, r.stderr):
            if o:
                sys.stderr.write(o.decode('utf-8', 'replace') if isinstance(o, bytes) else o)
        sys.exit('failed (%d): %s' % (r.returncode, ' '.join(str(c) for c in cmd[:3])))
    return r


def select(ctx):
    """tools/build.py's select_sources for Android: without media_webos.c and hlsbridge.c (their stubs stay), without
    the PC's dev_ files."""
    leave = ('media_webos.c', 'hlsbridge.c', 'hlsbridge_windows.c', 'media_desktop.c')
    files = [f for f in build.all_sources(ctx.src) if os.path.basename(f) not in leave and
             not os.path.basename(f).startswith('dev_')]
    stubs = [f for f in files if f.endswith('_stub.c')]
    real = {os.path.basename(f) for f in files if f not in stubs}
    keep = []
    for f in files:
        if f in stubs:
            m = re.search(r'IMPLEMENTED-BY:\s*([\w. ]+?)\s*\*/', build.head_lines(f))
            impl = m.group(1).split() if m else [os.path.basename(f)[:-len('_stub.c')] + '.c']
            if any(i in real for i in impl):
                continue
        keep.append(f)
    have = build.contracts(ctx.src)
    keep += sorted(glob.glob(os.path.join(ctx.gen, '*.c')))
    return [f for f in keep if build.needs_met(f, have)]


def sources(ctx):
    os.makedirs(ctx.gen, exist_ok=True)
    for f in glob.glob(os.path.join(ctx.gen, '*.c')) + glob.glob(os.path.join(ctx.gen, '.stamp_*')):
        if os.path.basename(f) != 'shrug_buildid.c':     # kept (and its mtime) while its text stays
            os.remove(f)
    build.generate(ctx, select(ctx))
    return [f for f in select(ctx) if os.path.basename(f) != 'shrug_buildid.c']


def headers():
    """<SDL2/...> and <curl/...> as the sources include them."""
    inc = os.path.join(OUT, 'inc')
    sdl = os.path.join(inc, 'SDL2')
    if os.path.exists(sdl):
        shutil.rmtree(sdl)
    shutil.copytree(os.path.join(SDL, 'include'), sdl)
    shutil.copy2(os.path.join(SDL_TTF, 'SDL_ttf.h'), sdl)          # copy2: the mtime stays, ndk-build rebuilds by it
    shutil.copy2(os.path.join(SDL_IMAGE, 'include', 'SDL_image.h'), sdl)
    if not os.path.exists(os.path.join(inc, 'curl')):
        shutil.copytree(os.path.join(build.SYSROOT, 'usr', 'include', 'curl'), os.path.join(inc, 'curl'))
    return inc


def mk_path(p):
    return p.replace('\\', '/')


def curl_modules():
    """libcurl.so over a static mbedTLS: net.c and the chat's sockets open it with dlopen as on the TV, so the core
    needs no change. curl's configuration is android/curl/curl_config.h (there is no CMake or configure here)."""
    def srcs(base, *dirs):
        return [mk_path(f) for d in dirs for f in sorted(glob.glob(os.path.join(base, d, '*.c')))]
    return [
        'include $(CLEAR_VARS)',
        'LOCAL_MODULE := mbedtls',
        'LOCAL_SHORT_COMMANDS := true',
        'LOCAL_SRC_FILES := ' + ' \\\n    '.join(srcs(MBEDTLS, 'library')),
        'LOCAL_C_INCLUDES := %s %s' % (mk_path(os.path.join(MBEDTLS, 'include')), mk_path(os.path.join(MBEDTLS, 'library'))),
        'LOCAL_EXPORT_C_INCLUDES := %s' % mk_path(os.path.join(MBEDTLS, 'include')),
        'LOCAL_CFLAGS := -O2 -w',
        'include $(BUILD_STATIC_LIBRARY)',
        'include $(CLEAR_VARS)',
        'LOCAL_MODULE := curl',
        'LOCAL_SHORT_COMMANDS := true',
        'LOCAL_SRC_FILES := ' + ' \\\n    '.join(srcs(CURL, 'lib', 'lib/*')),
        'LOCAL_C_INCLUDES := %s %s %s' % (mk_path(os.path.join(ROOT, 'android', 'curl')),
                                          mk_path(os.path.join(CURL, 'include')), mk_path(os.path.join(CURL, 'lib'))),
        'LOCAL_CFLAGS := -O2 -w -DHAVE_CONFIG_H -DBUILDING_LIBCURL',
        'LOCAL_STATIC_LIBRARIES := mbedtls',
        'include $(BUILD_SHARED_LIBRARY)',
    ]


def write_makefiles(ctx, files, inc, abis, idh, cid, version):
    """jni/Android.mk and jni/Application.mk, each written only when its text changes: ndk-build rebuilds every object
    whose makefile is newer. The build ID and the version code are not flags but gen/shrug_buildid.c (build.buildid_files):
    as -D they changed the makefile with every commit and rebuilt the whole core."""
    jni = os.path.join(OUT, 'jni')
    os.makedirs(jni, exist_ok=True)
    incs = [inc] + [d for d, _, _ in os.walk(ctx.src)] + [ctx.gen]
    flags = ['-std=gnu11', '-O2', *build.WARNINGS, '-DSHRUG_ANDROID',
             '-DSHRUG_CLIENT_ID=\\"%s\\"' % cid, '-DSHRUG_VERSION=\\"%s\\"' % version,
             '-include', mk_path(idh)]
    lines = [
        '# generated by tools/build_android.py',
        'include %s/Android.mk' % mk_path(SDL),
        'include %s/Android.mk' % mk_path(SDL_IMAGE),
        'include %s/Android.mk' % mk_path(SDL_TTF),
    ] + curl_modules() + [
        'include $(CLEAR_VARS)',
        'LOCAL_MODULE := main',
        'LOCAL_SHORT_COMMANDS := true',
        'LOCAL_SRC_FILES := ' + ' \\\n    '.join(mk_path(f) for f in files),
        'LOCAL_C_INCLUDES := ' + ' \\\n    '.join(mk_path(d) for d in incs),
        'LOCAL_CFLAGS := ' + ' '.join(flags),
        'LOCAL_SHARED_LIBRARIES := SDL2 SDL2_image SDL2_ttf',
        'LOCAL_LDLIBS := -llog -landroid -lGLESv2 -ldl -lm',
        'include $(BUILD_SHARED_LIBRARY)',
    ]
    build.write_if_changed(os.path.join(jni, 'Android.mk'), '\n'.join(lines) + '\n')
    build.write_if_changed(os.path.join(jni, 'Application.mk'),
                           'APP_ABI := %s\nAPP_PLATFORM := android-%d\nAPP_OPTIM := release\nAPP_STL := c++_static\n'
                           'NDK_TOOLCHAIN_VERSION := clang\n' % (' '.join(abis), MIN_SDK) +
                           # __FILE__ (SDL's and Mbed TLS' assertions) would carry the user's folders, name included,
                           # into the .so files
                           'APP_CFLAGS := %s\n' % ' '.join('-ffile-prefix-map=%s=.' % mk_path(d) for d in (SRC3, ROOT)))


def ndk_build(cid):
    ndk = newest(os.path.join(SDK, 'ndk', '*'))
    cmd = [os.path.join(ndk, 'ndk-build.cmd'), 'NDK_PROJECT_PATH=' + OUT, '-j%d' % (os.cpu_count() or 4)]
    r = subprocess.run(cmd, cwd=OUT, capture_output=True, text=True, errors='replace')
    out = (r.stdout + r.stderr).replace(cid, '<client id>') if cid else r.stdout + r.stderr
    keep = [l for l in out.splitlines() if 'warning' in l or 'error' in l or 'Error' in l]
    if r.returncode:
        sys.stderr.write('\n'.join(keep[-60:]) + '\n')
        sys.exit('ndk-build failed')
    print('ndk-build: %d warning line(s)' % sum('warning' in l for l in keep))


GOOGLE = 'https://dl.google.com/dl/android/maven2/'
CENTRAL = 'https://repo1.maven.org/maven2/'
MEDIA3 = '1.11.1'
LIB_DIR = os.path.join(SRC3, 'libs')
# ExoPlayer and what it needs at run time: repository, path, sha256
LIBS = [(GOOGLE, 'androidx/media3/media3-%s/%s/media3-%s-%s.aar' % (m, MEDIA3, m, MEDIA3), sha) for m, sha in (
    ('common', '50813cf219c7c93ed8a32a750891ca6d1280729ecf7a90c49567adacd67ef31b'),
    ('container', '930fca2f018f06f1d08c12599f8c97f31eddbd728edee5de06eb53a882f8fc54'),
    ('database', '520e6f814e42a7d428db187ac073b453c0fcba0f4f5f4edd1cf33fafd2cfb740'),
    ('datasource', '490fd23c7562a6a1183d63bf854b291ae3a77dce5a151450aa1937148c80c60b'),
    ('decoder', 'c3bcd704959026e0d644b0260f9e682a2e26e7357c2cf82d990bcb323f800d49'),
    ('exoplayer', '588592baec110837c33ce0c82bb76464203e6b0621177bbe5d88779001a6f1ed'),
    ('exoplayer-hls', 'bd7aeac8dc60b3ee926eddbe05e29f27dc53c81514cae3271b2edab693f34262'),
    ('extractor', '6b2d58d23a0c53425249d8b7c945600019d61a8b404c8fb8cd9ca860c5738508'))]
LIBS += [
    (CENTRAL, 'com/google/guava/guava/33.3.1-android/guava-33.3.1-android.jar',
     '2c3e41d1b380f2044d257947a3aa82dabf3ae4b978622745254aa18b6cf89ab0'),
    (CENTRAL, 'com/google/guava/failureaccess/1.0.2/failureaccess-1.0.2.jar',
     '8a8f81cf9b359e3f6dfa691a1e776985c061ef2f223c9b2c80753e1b458e8064'),
    (GOOGLE, 'androidx/annotation/annotation-jvm/1.9.1/annotation-jvm-1.9.1.jar',
     '1e343917ebf27ba96fe4dc52b1cad7fd32b738fbc6355bb6cd5b3b305d7212d0'),
    (GOOGLE, 'androidx/annotation/annotation-experimental/1.4.1/annotation-experimental-1.4.1.aar',
     '6bd4c7c7476f8260cd3bdbb81183583e93fc9f790c27dea7dc314181cbf87aa0')]


def fetch(repo, path, sha, folder=None):
    """The library in LIB_DIR, downloaded once; a file with another checksum is never used or kept."""
    folder = folder or LIB_DIR
    dst = os.path.join(folder, os.path.basename(path))
    data = None
    if os.path.exists(dst):
        with open(dst, 'rb') as f:
            data = f.read()
        if hashlib.sha256(data).hexdigest() == sha:
            return dst
        print('%s: wrong checksum, fetched again' % dst, file=sys.stderr)
    try:
        with urllib.request.urlopen(repo + path, timeout=60) as r:
            data = r.read()
    except OSError as e:
        sys.exit('cannot fetch %s: %s' % (repo + path, e))
    got = hashlib.sha256(data).hexdigest()
    if got != sha:
        sys.exit('%s: sha256 %s, expected %s' % (repo + path, got, sha))
    os.makedirs(folder, exist_ok=True)
    with open(dst + '.part', 'wb') as f:
        f.write(data)
    os.replace(dst + '.part', dst)
    print('fetched %s' % os.path.basename(path))
    return dst


def libs():
    """The jars of LIBS (an .aar's classes.jar unpacked into build/android/jars); the resources of the aars stay out
    (only ExoPlayer's download notifications use them)."""
    out = os.path.join(OUT, 'jars')
    os.makedirs(out, exist_ok=True)
    jars = []
    for lib in LIBS:
        src = fetch(*lib)
        if src.endswith('.jar'):
            jars.append(src)
            continue
        dst = os.path.join(out, os.path.basename(src)[:-4] + '.jar')
        with zipfile.ZipFile(src) as z, open(dst, 'wb') as f:
            f.write(z.read('classes.jar'))
        jars.append(dst)
    return jars


def javac():
    jar = os.path.join(newest(os.path.join(SDK, 'platforms', 'android-3[4-6]')), 'android.jar')
    deps = libs()
    cls = os.path.join(OUT, 'classes')
    if os.path.exists(cls):
        shutil.rmtree(cls)
    srcs = glob.glob(os.path.join(SDL, 'android-project', 'app', 'src', 'main', 'java', 'org', 'libsdl', 'app', '*.java'))
    srcs += glob.glob(os.path.join(ROOT, 'android', 'java', '**', '*.java'), recursive=True)
    run([os.path.join(JDK, 'bin', 'javac.exe'), '-nowarn', '-source', '11', '-target', '11', '-Xlint:-options',
         '-cp', os.pathsep.join([jar] + deps), '-d', cls] + srcs, capture_output=True)
    classes = os.path.join(OUT, 'classes.jar')         # one argument: the files' paths can exceed Windows' command line
    with zipfile.ZipFile(classes, 'w') as z:
        for f in glob.glob(os.path.join(cls, '**', '*.class'), recursive=True):
            z.write(f, os.path.relpath(f, cls))
    dex = os.path.join(OUT, 'dex')
    os.makedirs(dex, exist_ok=True)
    env = dict(os.environ, JAVA_HOME=JDK)
    run([tool('d8.bat'), '--release', '--min-api', str(MIN_SDK), '--lib', jar, '--output', dex, classes] + deps, env=env)
    return jar, os.path.join(dex, 'classes.dex')


# Probe sets: net recording and signed-in data dir. home: home with followed channels and clip rows (P20 cliplane);
# live: the top streams row with playback tokens (P26 live, as tests/drive/P26/live.td), for the video probe
PROBES = {
    'home': (('tests', 'net', 'P20', 'cliplane'), ('tests', 'drive', 'P20', 'data_cliplane')),
    'live': (('tests', 'net', 'P26', 'live'), ('tests', 'fixtures', 'P00a', 'signed_in')),
}


def stage_assets(probe):
    """The APK's assets: the app's assets/ (+ cacert.pem), and for a probe the recording and the data dir; assets.idx
    lists every file for android_main.c."""
    st = os.path.join(OUT, 'assets')
    if os.path.exists(st):
        shutil.rmtree(st)
    shutil.copytree(os.path.join(ROOT, 'assets'), os.path.join(st, 'assets'))
    ca = next((c for c in build.CA_BUNDLES if os.path.exists(c)), None)
    if ca:
        shutil.copyfile(ca, os.path.join(st, 'assets', 'cacert.pem'))
        build.check_libs('all', [os.path.join(st, 'assets', 'cacert.pem')], ROOT)
    if probe:
        rec, data = PROBES[probe]
        shutil.copytree(os.path.join(ROOT, *rec), os.path.join(st, 'probe', 'replay'))
        shutil.copytree(os.path.join(ROOT, *data), os.path.join(st, 'probe', 'data'))
    names = []
    for d, _, fs in os.walk(st):
        for f in fs:
            names.append(os.path.relpath(os.path.join(d, f), st).replace('\\', '/'))
    with open(os.path.join(st, 'assets.idx'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(sorted(names)) + '\n')
    return st, len(names)


def keystore():
    """KEYSTORE signs the app on the Fire TV; without it a throwaway key, whose APK does not install over that one."""
    if os.path.exists(KEYSTORE):
        return KEYSTORE, KEYSTORE_PW
    if os.environ.get('SHRUG_KEYSTORE'):
        sys.exit('SHRUG_KEYSTORE: %s does not exist' % KEYSTORE)
    print('note: %s is missing, signed with a throwaway key: no update for an installed app '
          '(restore your copy, README "Android")' % KEYSTORE, file=sys.stderr)
    ks = os.path.join(OUT, 'debug.keystore')
    if not os.path.exists(ks):
        run([os.path.join(JDK, 'bin', 'keytool.exe'), '-genkeypair', '-keystore', ks, '-storepass', 'android',
             '-keypass', 'android', '-alias', 'androiddebugkey', '-keyalg', 'RSA', '-keysize', '2048',
             '-validity', '10000', '-dname', 'CN=ShrugTV C debug'], capture_output=True)
    return ks, 'android'


def package(jar, dex, assets, abis, version, code, debuggable=False):
    res = os.path.join(OUT, 'res.zip')
    run([tool('aapt2.exe'), 'compile', '--dir', os.path.join(ROOT, 'android', 'res'), '-o', res])
    raw, manifest = os.path.join(OUT, 'raw.apk'), os.path.join(OUT, 'AndroidManifest.xml')
    with open(os.path.join(ROOT, 'android', 'AndroidManifest.xml'), encoding='utf-8') as f:
        text = f.read()
    for old, new in (('package="com.shrug.shrugtv.c"', 'package="%s"' % PACKAGE),
                     ('android:label="ShrugTV C"', 'android:label="%s"' % LABEL)):
        if text.count(old) != 1:
            sys.exit('AndroidManifest.xml: %s not found' % old)
        text = text.replace(old, new)
    if not PUBLIC:                  # this edition never updates itself (update.c), so it asks for no right to install
        text = re.sub(r'\n[^\n]*REQUEST_INSTALL_PACKAGES[^\n]*', '', text)
    with open(manifest, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    run([tool('aapt2.exe'), 'link', '-I', jar, '--manifest', manifest,
         '--min-sdk-version', str(MIN_SDK), '--target-sdk-version', str(TARGET_SDK), '--version-code', str(code),
         '--version-name', version, '-A', assets, '-o', raw, res] + (['--debug-mode'] if debuggable else []))
    # Rewritten, not appended: appending left aapt2's local headers and zipalign reported a mismatch for every asset
    full = os.path.join(OUT, 'full.apk')
    with zipfile.ZipFile(raw) as src, zipfile.ZipFile(full, 'w', zipfile.ZIP_DEFLATED) as z:
        for info in src.infolist():
            z.writestr(info.filename, src.read(info), compress_type=info.compress_type)
        z.write(dex, 'classes.dex')
        for abi in abis:
            for so in sorted(glob.glob(os.path.join(OUT, 'libs', abi, '*.so'))):
                z.write(so, 'lib/%s/%s' % (abi, os.path.basename(so)))
    aligned = os.path.join(OUT, 'aligned.apk')
    run([tool('zipalign.exe'), '-f', '-p', '4', full, aligned])
    os.makedirs(DIST, exist_ok=True)
    final = os.path.join(DIST, '%s%s.apk' % (NAME, version))
    ks, pw = keystore()
    env = dict(os.environ, JAVA_HOME=JDK, SHRUG_KEYSTORE_PW=pw)     # by name: never on a command line
    run([tool('apksigner.bat'), 'sign', '--ks', ks, '--ks-pass', 'env:SHRUG_KEYSTORE_PW', '--out', final, aligned],
        env=env)
    return final


def main(argv):
    abis = ABIS
    if '--abi' in argv:
        abis = (argv[argv.index('--abi') + 1],)
    probe = None if '--no-probe' in argv else argv[argv.index('--probe') + 1] if '--probe' in argv else 'home'
    if probe and probe not in PROBES:
        sys.exit('--probe: one of %s' % ', '.join(PROBES))
    listed.need('android')
    os.makedirs(OUT, exist_ok=True)
    ctx = build.Ctx('tv', out=OUT)
    ctx.gen = os.path.join(OUT, 'gen')
    files = sources(ctx)
    cid = build.client_id()
    if not cid:
        # no tools/private.py, or a worktree outside the workspace; signing in then fails with a 400
        print('note: no TWITCH_CLIENT_ID, signing in will not work (set it in the environment)', file=sys.stderr)
    bid = build.build_id()
    version = build.app_version()
    code = build.version_code(version)
    idh, idc = build.buildid_files(ctx.gen, bid, code)
    write_makefiles(ctx, files + [idc], headers(), abis, idh, cid, version)
    print('sources: %d .c files, build %s, ABIs %s' % (len(files), bid, ' '.join(abis)))
    ndk_build(cid)
    if os.path.exists(os.path.join(ROOT, 'tools', 'java_test.py')):      # not in the public repository
        import java_test
        if java_test.run():
            sys.exit('a Java test failed')
    jar, dex = javac()
    assets, n = stage_assets(probe)
    apk = package(jar, dex, assets, abis, version, code, bool(probe) or '--debuggable' in argv)
    print('built %s (%d KB), %d asset file(s)%s' % (os.path.relpath(apk, ROOT), os.path.getsize(apk) // 1024, n,
                                                   ', probe %s: net replay + signed-in data' % probe if probe else ''))


if __name__ == '__main__':
    main(sys.argv[1:])
