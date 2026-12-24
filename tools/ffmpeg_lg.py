#!/usr/bin/env python3
"""Builds lib/libshrugff.so, the small FFmpeg 6.1 of the LG package.

  python tools/ffmpeg_lg.py            for the TV: build/ffmpeg-lg/libshrugff.so (tools/build.py tv does this itself)
  python tools/ffmpeg_lg.py --linux    the same for this computer's Linux (WSL): build/ffmpeg-lg/libshrugff-linux.so,
                                       for tests/bridge_bench

Why: hlsbridge.c repackages Twitch's TS streams with FFmpeg 6.1, which only webOS 26 has (libavformat.so.60); older
TVs carry 58 or 59, and the next webOS may carry 61. With its own library the app depends on neither.

What: the TS demuxer, the MP4 muxer and the parsers and filters they need, for H.264 with AAC (what Twitch sends as
TS; HEVC and AV1 come as MP4 already). No decoder, no encoder, no network. Plain C, no configure and no make: the
listed sources (third_party/libs.json, "FFmpeg (LG)"), a config.h written here (every switch the sources
ask for, 0 unless it stands in ON) and Zig, as for the app. Only the functions hlsbridge.c loads are visible.

Licence: LGPL 2.1 or later (nothing of FFmpeg's GPL parts is in it). A user may put a library of his own in its place:
it is a separate file, loaded by name, and this script is how it is made.
"""
import concurrent.futures
import hashlib
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build  # noqa: E402
import libs as listed  # noqa: E402

ROOT = build.ROOT
OUT = os.path.join(ROOT, 'build', 'ffmpeg-lg')
NAME = 'libshrugff.so'
PART = 'FFmpeg (LG)'

# What hlsbridge.c looks up (bridge_init); nothing else leaves the library
API = """avformat_alloc_context avformat_open_input avformat_find_stream_info av_read_frame avformat_close_input
avformat_alloc_output_context2 avformat_new_stream avformat_write_header av_interleaved_write_frame av_write_frame
avformat_free_context avio_alloc_context avio_context_free avio_flush av_find_input_format avformat_version
avcodec_parameters_copy av_packet_alloc av_packet_free av_packet_unref av_malloc av_free av_dict_set av_dict_free
av_rescale_q av_strerror av_log_set_callback""".split()

# The parts, by the name of their list in FFmpeg (configure writes these lists)
LISTS = {
    'libavformat/demuxer_list.c': ('const FFInputFormat * const demuxer_list[]', 'const AVInputFormat * const demuxer_list[]',
                                   ['ff_mpegts_demuxer']),
    'libavformat/muxer_list.c': ('const FFOutputFormat * const muxer_list[]', None, ['ff_mp4_muxer']),
    'libavformat/protocol_list.c': ('const URLProtocol * const url_protocols[]', None, []),
    'libavcodec/codec_list.c': ('const FFCodec * const codec_list[]', None, []),
    'libavcodec/parser_list.c': ('const AVCodecParser * const parser_list[]', None, ['ff_h264_parser', 'ff_aac_parser']),
    'libavcodec/bsf_list.c': ('const FFBitStreamFilter * const bitstream_filters[]', None,
                              ['ff_aac_adtstoasc_bsf', 'ff_extract_extradata_bsf', 'ff_h264_mp4toannexb_bsf',
                               'ff_vp9_superframe_bsf', 'ff_null_bsf']),
}
SOURCES = {
    'libavformat': """allformats avformat avio aviobuf demux demux_utils dump dv format id3v1 id3v2 isom_tags metadata mux
        mux_utils options os_support protocols riff sdp seek url utils version mpegts isom riffenc movenc av1 avc hevc
        vpcc movenchint mov_chan rtp movenccenc movenc_ttml rawutils rtpenc_chain evc dovi_isom""".split(),
    'libavcodec': """ac3_parser adts_parser allcodecs avcodec avpacket bitstream bitstream_filters bsf codec_desc codec_par
        decode encode get_buffer imgconvert mathtables mpeg12framerate options parser parsers profiles raw refstruct utils
        version vlc vorbis_parser xiph ac3tab aac_ac3_parser aac_parser adts_header mpeg4audio_sample_rates mpeg4audio
        golomb startcode h264_parser h264data h264_parse h264_ps h2645data h264_sei h2645_sei h2645_vui h2645_parse to_upper4
        h264dsp h264idct aac_adtstoasc_bsf extract_extradata_bsf h264_mp4toannexb_bsf vp9_superframe_bsf null_bsf
        av1_parse ac3_channel_layout_tab atsc_a53 dynamic_hdr_vivid mpegaudiodata mpegaudiodecheader mpegaudiotabs jpegtables
        vp9_parser pthread pthread_slice pthread_frame hevc_parse hevc_ps hevc_data hevc_sei""".split(),
    'libavutil': """adler32 aes aes_ctr ambient_viewing_environment avstring avsscanf base64 bprint buffer channel_layout cpu
        crc csp des detection_bbox dict display dovi_meta downmix_info encryption_info error eval fifo file file_open
        film_grain_params fixed_dsp float_dsp frame hdr_dynamic_metadata hdr_dynamic_vivid_metadata hmac hwcontext imgutils
        integer intmath log log2_tab mastering_display_metadata mathematics md5 mem opt parseutils pixdesc random_seed
        rational rc4 reverse samplefmt sha sha512 slicethread spherical stereo3d time timecode tree utils uuid version
        video_enc_params video_hint""".split(),
}
ON = """
    CONFIG_AVFORMAT CONFIG_AVCODEC CONFIG_AVUTIL CONFIG_SHARED CONFIG_PIC CONFIG_MUXERS CONFIG_DEMUXERS CONFIG_PARSERS
    CONFIG_BSFS CONFIG_SAFE_BITSTREAM_READER CONFIG_FAST_UNALIGNED
    CONFIG_MPEGTS_DEMUXER CONFIG_MOV_MUXER CONFIG_MP4_MUXER CONFIG_ISO_MEDIA CONFIG_RIFFENC CONFIG_H264_PARSER
    CONFIG_AAC_PARSER CONFIG_AC3_PARSER CONFIG_H264PARSE CONFIG_H264DSP CONFIG_H264_SEI CONFIG_GOLOMB CONFIG_ADTS_HEADER
    CONFIG_MPEG4AUDIO CONFIG_AAC_ADTSTOASC_BSF CONFIG_EXTRACT_EXTRADATA_BSF CONFIG_H264_MP4TOANNEXB_BSF CONFIG_NULL_BSF
    CONFIG_VP9_SUPERFRAME_BSF
    HAVE_THREADS HAVE_PTHREADS HAVE_PTHREAD_CANCEL HAVE_ALIGNED_STACK HAVE_LOCAL_ALIGNED HAVE_SIMD_ALIGN_16 HAVE_FAST_CLZ
    HAVE_FAST_UNALIGNED HAVE_INLINE_ASM_LABELS HAVE_ACCESS HAVE_CLOCK_GETTIME HAVE_FCNTL HAVE_GETENV HAVE_GETTIMEOFDAY
    HAVE_GMTIME_R HAVE_LOCALTIME_R HAVE_LSTAT HAVE_MKSTEMP HAVE_MMAP HAVE_MPROTECT HAVE_NANOSLEEP HAVE_POSIX_MEMALIGN
    HAVE_MEMALIGN HAVE_SCHED_GETAFFINITY HAVE_STRERROR_R HAVE_SYSCONF HAVE_USLEEP HAVE_UNISTD_H HAVE_SYS_TIME_H
    HAVE_SYS_PARAM_H HAVE_STRUCT_STAT_ST_MTIM_TV_NSEC HAVE_ATANF HAVE_ATAN2F HAVE_CBRT HAVE_CBRTF HAVE_COPYSIGN HAVE_COSF
    HAVE_ERF HAVE_EXP2 HAVE_EXP2F HAVE_EXPF HAVE_HYPOT HAVE_ISFINITE HAVE_ISINF HAVE_ISNAN HAVE_LDEXPF HAVE_LLRINT
    HAVE_LLRINTF HAVE_LOG2 HAVE_LOG2F HAVE_LOG10F HAVE_LRINT HAVE_LRINTF HAVE_POWF HAVE_RINT HAVE_ROUND HAVE_ROUNDF
    HAVE_SINF HAVE_TRUNC HAVE_TRUNCF
    """.split()
TARGETS = {
    'tv': ['-target', 'arm-linux-gnueabi.2.12', '-mcpu=cortex_a9', '-mfloat-abi=softfp'],     # as tv_flags of build.py
    'linux': ['-target', 'x86_64-linux-gnu.2.31'],
}


def sources():
    """The unpacked sources, None = not on this computer (python tools/libs.py fetch webos)."""
    src = listed.folder(PART, 'webos')
    return src if os.path.exists(os.path.join(src, 'libavformat', 'mpegts.c')) else None


def write(path, text):
    old = None
    if os.path.exists(path):
        with open(path, encoding='utf-8') as f:
            old = f.read()
    if old != text:                     # unchanged: Zig's cache holds
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, 'w', encoding='utf-8', newline='\n') as f:
            f.write(text)


def configure(src, gen):
    """config.h and the lists FFmpeg's configure would write."""
    names = set(ON)
    for lib in ('libavutil', 'libavcodec', 'libavformat', 'compat'):
        for base, _, files in os.walk(os.path.join(src, lib)):
            for f in files:
                if f.endswith(('.c', '.h')):
                    with open(os.path.join(base, f), encoding='utf-8', errors='replace') as fh:
                        names.update(re.findall(r'\b(?:CONFIG|HAVE|ARCH)_[A-Z0-9_]+\b', fh.read()))
    cfg = ['/* written by tools/ffmpeg_lg.py */', '#ifndef FFMPEG_CONFIG_H', '#define FFMPEG_CONFIG_H',
           '#define FFMPEG_CONFIGURATION "ShrugTV tools/ffmpeg_lg.py"', '#define FFMPEG_LICENSE "LGPL version 2.1 or later"',
           '#define CONFIG_THIS_YEAR 2024', '#define FFMPEG_DATADIR ""', '#define AVCONV_DATADIR ""', '#define CC_IDENT "zig cc"',
           '#define OS_NAME linux', '#define av_restrict restrict', '#define EXTERN_PREFIX ""', '#define EXTERN_ASM ',
           '#define BUILDSUF ""', '#define SLIBSUF ".so"', '#define SWS_MAX_FILTER_SIZE 256']
    on = set(ON)
    cfg += ['#define %s %d' % (n, n in on) for n in sorted(names) if n != 'CONFIG_THIS_YEAR' and not n.endswith('_H_')]
    write(os.path.join(gen, 'config.h'), '\n'.join(cfg + ['#endif', '']))
    write(os.path.join(gen, 'config_components.h'), '#include "config.h"\n')
    write(os.path.join(gen, 'libavutil', 'avconfig.h'), '#ifndef AVUTIL_AVCONFIG_H\n#define AVUTIL_AVCONFIG_H\n'
          '#define AV_HAVE_BIGENDIAN 0\n#define AV_HAVE_FAST_UNALIGNED 1\n#endif\n')
    with open(os.path.join(src, 'RELEASE'), encoding='ascii') as f:
        write(os.path.join(gen, 'libavutil', 'ffversion.h'), '#define FFMPEG_VERSION "%s"\n' % f.read().strip())
    for path, (decl, older, items) in LISTS.items():
        if older:                       # FFInputFormat came with 6.2
            with open(os.path.join(src, 'libavformat', 'allformats.c'), encoding='utf-8') as f:
                if 'const FFInputFormat' not in f.read():
                    decl = older
        write(os.path.join(gen, path), 'static %s = {\n%s    NULL };\n' % (decl, ''.join('    &%s,\n' % i for i in items)))


def make(target='tv', quiet=False):
    """The library's path; None = the sources are not here."""
    src = sources()
    if not src:
        return None
    gen = os.path.join(OUT, 'gen')
    configure(src, gen)
    objs = os.path.join(OUT, 'obj-' + target)
    os.makedirs(objs, exist_ok=True)
    flags = TARGETS[target] + ['-O2', '-g0', '-std=c11', '-fPIC', '-ffunction-sections', '-fdata-sections',
                               '-fno-math-errno', '-fno-signed-zeros', '-w', '-DHAVE_AV_CONFIG_H', '-D_ISOC11_SOURCE',
                               '-D_FILE_OFFSET_BITS=64', '-D_LARGEFILE_SOURCE', '-D_POSIX_C_SOURCE=200112',
                               '-D_XOPEN_SOURCE=600', '-DPIC', '-DZLIB_CONST', '-fno-sanitize=all',
                               '-ffile-prefix-map=%s=ffmpeg' % src, '-I' + gen, '-I' + src]
    env = dict(os.environ, ZIG_LOCAL_CACHE_DIR=os.path.join(OUT, '.zig'))
    files = [(lib, n) for lib, names in SOURCES.items() for n in names]
    with open(os.path.join(gen, 'config.h'), encoding='utf-8') as f:
        state = hashlib.sha256((f.read() + src + repr(flags) + repr(LISTS)).encode()).hexdigest()
    mark = os.path.join(objs, 'state')
    fresh = os.path.exists(mark) and open(mark, encoding='ascii').read() == state

    def one(f):
        lib, n = f
        obj = os.path.join(objs, '%s_%s.o' % (lib, n))
        if fresh and os.path.exists(obj):
            return obj, ''
        r = subprocess.run([build.zig(), 'cc'] + flags + ['-DBUILDING_' + lib[3:], '-c', os.path.join(src, lib, n + '.c'),
                                                          '-o', obj], env=env, capture_output=True, text=True, errors='replace')
        return obj, '' if r.returncode == 0 else '%s/%s.c: %s' % (lib, n, r.stderr)
    with concurrent.futures.ThreadPoolExecutor(max(1, (os.cpu_count() or 4) - 2)) as pool:
        done = list(pool.map(one, files))
    bad = [e for _, e in done if e]
    if bad:
        sys.exit('FFmpeg did not compile\n' + '\n'.join(bad)[:8000])
    with open(mark, 'w', encoding='ascii') as f:
        f.write(state)
    ver = os.path.join(gen, 'exports.map')
    write(ver, '{ global: %s; local: *; };\n' % '; '.join(API))
    out = os.path.join(OUT, NAME if target == 'tv' else 'libshrugff-linux.so')
    rsp = os.path.join(objs, 'objects.rsp')
    write(rsp, '\n'.join('"%s"' % o.replace('\\', '/') for o, _ in done))
    r = subprocess.run([build.zig(), 'cc'] + TARGETS[target] +
                       ['-shared', '-s', '-o', out, '@' + rsp.replace('\\', '/'), '-Wl,--version-script=' + ver, '-Wl,--gc-sections',
                        '-Wl,-Bsymbolic', '-Wl,-soname,' + NAME, '-Wl,-z,defs', '-lm', '-lpthread', '-fno-sanitize=all'],
                       env=env, capture_output=True, text=True, errors='replace')
    if r.returncode:
        sys.exit('FFmpeg did not link\n' + r.stderr[:12000])
    if target == 'tv':
        needed = set(build.elf_info(out)[1]) - {'libc.so.6', 'libm.so.6', 'libpthread.so.0', 'ld-linux.so.3', 'librt.so.1'}
        if needed or set(API) - build.elf_symbols(out)[1]:
            sys.exit('%s needs %s or lacks a function of the bridge' % (NAME, needed))
    if not quiet:
        print('built %s (%d KB)' % (os.path.relpath(out, ROOT), os.path.getsize(out) // 1024))
    return out


if __name__ == '__main__':
    if set(sys.argv[1:]) - {'--linux'}:
        print(__doc__)
        sys.exit(0)
    if not make('linux' if '--linux' in sys.argv else 'tv'):
        sys.exit('the sources are not here: python tools/libs.py fetch webos')
