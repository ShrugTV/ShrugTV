/*
 * Font backend of text.c (P04; theme.md 2.1, 2.2, 2.2a; settings-19; browse-18): font files, weight matching,
 * synthetic bold/italic, the glyph fallback chain, glyph bitmaps and composing a layout into one white texture.
 *
 * Families (FontChoice, TvHomeTheme.kt FontChoice.family()) and the files that stand in for Android's:
 *   INTER  assets/inter_{regular,semibold,bold,extrabold}.ttf (the app's res/font), Compose FontMatcher:
 *          < 400 lighter first, 400..500 -> the closest weight <= 500 above, else below (Medium -> Regular),
 *          > 500 heavier first; Compose synthesis: fake bold when weight >= 600 and the file is < 600 (never here)
 *   SANS   Roboto (Android's sans-serif, a variable font): static instances roboto_300..900, exact weight
 *   SERIF  Noto Serif Regular/Bold; MONO Droid Sans Mono 400 (Android's serif/monospace families)
 *          platform matching (minikin): closest weight; fake bold when weight >= 600 and 200 above the file
 * Fallback for glyphs the family lacks, as Android's fonts.xml: sans-serif (Roboto) first, then Noto Sans CJK
 * (Regular only, as on the device; bold synthesised) in the order of the UI language (ja: JP first, ko: KR first,
 * otherwise SC, JP, KR like the zh-Hans, ja, ko order of fonts.xml), then system fonts of the device for scripts
 * the app does not bundle (PC and Android: a short list; TV: every file of /usr/share/fonts). A glyph no font has is
 * drawn as the primary font's .notdef box, an emoji newer than the atlas as an empty field (text.c); both are logged
 * once, so nothing is dropped silently.
 * Fallback fonts never stop a frame: what they have is known before they are opened (fontcov.c;
 * Roboto and CJK from the boot thread), and a job reads a CJK file or searches the system fonts. Until then the
 * character is an empty field (TX_PENDING), and texts with one are laid out again (fonts_gen).
 * Advances, kerning and vertical metrics of the Latin fonts come from assets/fonts/<font>.fm (tools/gen_fonts.py):
 * unhinted advances plus the GPOS kerning Android applies, which SDL_ttf cannot give. Bundled fonts are read into
 * memory once, so no disk access happens while drawing. The Inter files and their metrics (the default family, the
 * splash's and home's texts) are read by the boot thread while the window comes up (fonts_preload, app.c,
 *); load_file takes them from there.
 * Main thread only, except fonts_preload and the jobs, which use neither SDL_ttf nor FreeType.
 */
#define TEXT_PRIVATE_ONLY
#include "text.c"
#undef TEXT_PRIVATE_ONLY

#include "app.h"
#include "fontcov.h"
#include "gfx.h"
#include "jobs.h"
#include "log.h"
#include "theme.h"
#include "tr.h"
#ifdef SHRUG_DESKTOP
#include "reg.h"
#include "testdrive.h"
#endif

#include <SDL2/SDL_ttf.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(SHRUG_DESKTOP) && !defined(SHRUG_ANDROID)
#include <dirent.h>
#include <strings.h>
#endif

enum { K_INTER, K_ROBOTO, K_SERIF, K_MONO, K_CJK, K_SYS };
enum { ST_BOLD = 1, ST_ITALIC = 2 };

typedef struct {
    int upem, asc, desc, gap, ul_pos, ul_th, st_pos, st_th, n, nl, nr;
    const Uint16 *adv;
    const Uint8 *lc, *rc;
    const Sint16 *kern;
    void *blob;
} Fm;

typedef struct {
    char path[160];               /* relative to app_asset_dir(), or absolute for system fonts */
    char fm_path[64];
    int kind, weight;
    int state;                    /* F_* */
    void *data; size_t size;      /* bundled fonts: the whole file in memory */
    Fm fm; int has_fm;
    TTF_Font *probe;              /* coverage checks of a primary font beyond its .fm */
    FontCov *cov;                 /* fallback fonts: what they have */
} FontFile;
enum { F_NEW, F_LOADED, F_READING, F_MISSING = -1 };   /* F_READING: a job reads the file */

#define MAX_FILES 96
static FontFile files[MAX_FILES];
static int n_files;
static int f_inter[4], f_roboto[7], f_serif[2], f_mono, f_cjk[3];   /* indices into files[] */

struct TxFace {
    int file, px, style;
    TTF_Font *ttf;                /* with the synthetic style; NULL until face_open */
    TTF_Font *plain;              /* metrics without style (== ttf when style is 0) */
    float scale;                  /* px per font unit */
    int ttf_ascent;
    Uint32 used;
};
#define MAX_FACES 128
static TxFace faces[MAX_FACES];
static int n_faces;
static Uint32 face_clock;

static int add_file(const char *path, const char *fm, int kind, int weight)
{
    if (n_files == MAX_FILES) return -1;
    FontFile *f = &files[n_files];
    memset(f, 0, sizeof *f);
    snprintf(f->path, sizeof f->path, "%s", path);
    if (fm) snprintf(f->fm_path, sizeof f->fm_path, "%s", fm);
    f->kind = kind;
    f->weight = weight;
    return n_files++;
}

static void register_files(void)
{
    if (n_files) return;
    static const char *inter[4] = { "regular", "semibold", "bold", "extrabold" };
    static const int inter_w[4] = { 400, 600, 700, 800 };
    char p[64], m[64];
    for (int i = 0; i < 4; i++) {
        snprintf(p, sizeof p, "inter_%s.ttf", inter[i]);
        snprintf(m, sizeof m, "fonts/inter_%s.fm", inter[i]);
        f_inter[i] = add_file(p, m, K_INTER, inter_w[i]);
    }
    for (int i = 0; i < 7; i++) {
        snprintf(p, sizeof p, "fonts/roboto_%d.ttf", 300 + 100 * i);
        snprintf(m, sizeof m, "fonts/roboto_%d.fm", 300 + 100 * i);
        f_roboto[i] = add_file(p, m, K_ROBOTO, 300 + 100 * i);
    }
    f_serif[0] = add_file("fonts/noto_serif_regular.ttf", "fonts/noto_serif_regular.fm", K_SERIF, 400);
    f_serif[1] = add_file("fonts/noto_serif_bold.ttf", "fonts/noto_serif_bold.fm", K_SERIF, 700);
    f_mono = add_file("fonts/droid_sans_mono.ttf", "fonts/droid_sans_mono.fm", K_MONO, 400);
    f_cjk[0] = add_file("fonts/cjk_sc.otf", NULL, K_CJK, 400);
    f_cjk[1] = add_file("fonts/cjk_jp.otf", NULL, K_CJK, 400);
    f_cjk[2] = add_file("fonts/cjk_kr.otf", NULL, K_CJK, 400);
}

/* ---------------------------------------------------------------- loading */

/* Files the boot thread reads ahead (asset-relative, as in register_files), in the order the splash and home ask for
 * them; ExtraBold is the hero's name. Plain bytes, no FreeType or SDL object: TTF_OpenFontRW stays in load_file on the
 * main thread. */
static const char *const PRELOAD[] = {
    "inter_semibold.ttf", "fonts/inter_semibold.fm", "inter_bold.ttf", "fonts/inter_bold.fm",
    "inter_regular.ttf", "fonts/inter_regular.fm", "inter_extrabold.ttf", "fonts/inter_extrabold.fm"
};
#define N_PRELOAD (int)(sizeof PRELOAD / sizeof PRELOAD[0])
static struct { void *data; size_t size; } pre[N_PRELOAD];
/* What the app's fallback files have (70 KB to read): every weight of Roboto has the same characters */
static const char *const COV[] = { "fonts/roboto_400.ttf", "fonts/cjk_sc.otf", "fonts/cjk_jp.otf", "fonts/cjk_kr.otf" };
#define N_COV (int)(sizeof COV / sizeof COV[0])
static FontCov *app_cov[N_COV];
static SDL_atomic_t pre_state;    /* PRE_*: the boot thread reads, or the main thread took over */
static SDL_atomic_t pre_n;        /* how many it has read; N_PRELOAD + 1: app_cov too */
enum { PRE_IDLE, PRE_BOOT, PRE_MAIN };

static void *read_all(const char *path, size_t *size);

static void read_cov(void)
{
    char path[800];
    for (int i = 0; i < N_COV; i++) {
        snprintf(path, sizeof path, "%s%s", app_asset_dir(), COV[i]);
        app_cov[i] = fontcov_read(path);
    }
}

void fonts_preload(void)
{
    if (!SDL_AtomicCAS(&pre_state, PRE_IDLE, PRE_BOOT)) return;
    char path[800];
    for (int i = 0; i < N_PRELOAD; i++) {
        snprintf(path, sizeof path, "%s%s", app_asset_dir(), PRELOAD[i]);
        pre[i].data = read_all(path, &pre[i].size);
        SDL_MemoryBarrierRelease();
        SDL_AtomicSet(&pre_n, i + 1);
    }
    read_cov();
    SDL_MemoryBarrierRelease();
    SDL_AtomicSet(&pre_n, N_PRELOAD + 1);
}

/* 1 = the boot thread has read the first n; waits for them, but not for the rest. Once asked, a preload that has not
 * started never runs. */
static int preloaded(int n)
{
    if (SDL_AtomicCAS(&pre_state, PRE_IDLE, PRE_MAIN) || SDL_AtomicGet(&pre_state) == PRE_MAIN) return 0;
    if (SDL_AtomicGet(&pre_n) < n) {
        Uint64 t0 = SDL_GetPerformanceCounter();
        while (SDL_AtomicGet(&pre_n) < n) SDL_Delay(1);
        LOGI("text", "waited %u ms for the font preload (%d of %d)",
             (unsigned)((SDL_GetPerformanceCounter() - t0) * 1000 / SDL_GetPerformanceFrequency()), n, N_PRELOAD + 1);
    }
    SDL_MemoryBarrierAcquire();
    return 1;
}

/* The preloaded bytes of rel (ownership passes to the caller), else NULL */
static void *take_preloaded(const char *rel, size_t *size)
{
    for (int i = 0; i < N_PRELOAD; i++) {
        if (strcmp(PRELOAD[i], rel)) continue;
        if (!preloaded(i + 1)) return NULL;
        void *d = pre[i].data;
        *size = pre[i].size;
        pre[i].data = NULL;
        return d;
    }
    return NULL;
}

static void *read_all(const char *path, size_t *size)
{
    SDL_RWops *rw = SDL_RWFromFile(path, "rb");
    if (!rw) return NULL;
    Sint64 n = SDL_RWsize(rw);
    void *buf = n > 0 ? malloc((size_t)n) : NULL;
    if (buf && SDL_RWread(rw, buf, 1, (size_t)n) != (size_t)n) { free(buf); buf = NULL; }
    SDL_RWclose(rw);
    if (buf) *size = (size_t)n;
    return buf;
}

static int parse_fm(Fm *fm, void *blob, size_t size)
{
    const Uint8 *b = blob;
    if (size < 24 || memcmp(b, "SFM1", 4)) return 0;
    const Sint16 *h = (const Sint16 *)(b + 4);
    fm->upem = (Uint16)h[0];
    fm->asc = h[1];
    fm->desc = h[2];
    fm->gap = h[3];
    fm->ul_pos = h[4];
    fm->ul_th = h[5];
    fm->st_pos = h[6];
    fm->st_th = h[7];
    fm->n = (Uint16)h[8];
    size_t off = 4 + 18;
    if (size < off + (size_t)fm->n * 2 + 4) return 0;
    fm->adv = (const Uint16 *)(b + off);
    off += (size_t)fm->n * 2;
    fm->nl = ((const Uint16 *)(b + off))[0];
    fm->nr = ((const Uint16 *)(b + off))[1];
    off += 4;
    if (size < off + (size_t)fm->n * 2 + (size_t)fm->nl * fm->nr * 2) return 0;
    fm->lc = b + off;
    fm->rc = b + off + fm->n;
    off += (size_t)fm->n * 2;
    fm->kern = (const Sint16 *)(b + off);
    fm->blob = blob;
    return fm->upem > 0;
}

static int load_file(int i)
{
    if (i < 0 || i >= n_files) return 0;
    FontFile *f = &files[i];
    if (f->state) return f->state == F_LOADED;
    if (f->kind == K_SYS) {                /* read as a stream by open_at, never whole */
        f->state = F_LOADED;
        return 1;
    }
    f->state = F_MISSING;
    char path[800];
    snprintf(path, sizeof path, "%s%s", app_asset_dir(), f->path);
    f->data = take_preloaded(f->path, &f->size);
    if (!f->data) f->data = read_all(path, &f->size);
    if (!f->data) {
        LOGW("text", "font %s missing", f->path);
        return 0;
    }
    if (f->fm_path[0]) {
        char mp[800];
        size_t n = 0;
        snprintf(mp, sizeof mp, "%s%s", app_asset_dir(), f->fm_path);
        void *blob = take_preloaded(f->fm_path, &n);
        if (!blob) blob = read_all(mp, &n);
        if (blob && parse_fm(&f->fm, blob, n)) f->has_fm = 1;
        else {
            free(blob);
            LOGW("text", "metrics %s missing, using SDL_ttf advances", f->fm_path);
        }
    }
    if (!TTF_WasInit()) TTF_Init();
    if (f->kind != K_CJK) {                /* never a primary font: its coverage is all that is asked */
        f->probe = TTF_OpenFontRW(SDL_RWFromConstMem(f->data, (int)f->size), 1, 32);
        if (!f->probe) {
            LOGW("text", "font %s: %s", f->path, TTF_GetError());
            free(f->data);
            f->data = NULL;
            return 0;
        }
    }
    f->state = F_LOADED;
    return 1;
}

static int file_has(int i, uint32_t cp)    /* a primary font */
{
    if (!load_file(i)) return 0;
    FontFile *f = &files[i];
    if (f->has_fm && (int)cp < f->fm.n) return f->fm.adv[cp] != 0xFFFF;
    return TTF_GlyphIsProvided32(f->probe, cp) != 0;
}

static TTF_Font *open_at(FontFile *f, int px, int style)
{
    TTF_Font *t = f->data ? TTF_OpenFontRW(SDL_RWFromConstMem(f->data, (int)f->size), 1, px) : TTF_OpenFont(f->path, px);
    if (!t) return NULL;
    TTF_SetFontKerning(t, 0);                 /* kerning comes from the .fm data, per glyph pair */
    TTF_SetFontHinting(t, TTF_HINTING_LIGHT); /* vertical-only hinting, closest to Android's rendering */
    TTF_SetFontStyle(t, (style & ST_BOLD ? TTF_STYLE_BOLD : 0) | (style & ST_ITALIC ? TTF_STYLE_ITALIC : 0));
    return t;
}

static void close_face(TxFace *fc)
{
    if (fc->plain && fc->plain != fc->ttf) TTF_CloseFont(fc->plain);
    if (fc->ttf) TTF_CloseFont(fc->ttf);
    memset(fc, 0, sizeof *fc);
}

static int face_open(TxFace *fc)
{
    if (fc->ttf) return 1;
    FontFile *f = &files[fc->file];
    fc->ttf = open_at(f, fc->px, fc->style);
    if (!fc->ttf) {
        LOGW("text", "font %s: %s", f->path, TTF_GetError());
        if (f->kind == K_SYS) f->state = F_MISSING;   /* asked for with every text otherwise */
        return 0;
    }
    fc->plain = fc->style ? open_at(f, fc->px, 0) : fc->ttf;
    if (!fc->plain) fc->plain = fc->ttf;
    fc->ttf_ascent = TTF_FontAscent(fc->ttf);
    return 1;
}

/* A face with .fm data is laid out without SDL_ttf and opened for its first glyph: a new page lays out its texts in a
 * dozen sizes in one frame, and opening each cost 0.5 to 1 ms on the TV. */
static TxFace *face_get(int file, int px, int style)
{
    for (int i = 0; i < n_faces; i++)
        if (faces[i].file == file && faces[i].px == px && faces[i].style == style) {
            faces[i].used = ++face_clock;
            return &faces[i];
        }
    if (!load_file(file)) return NULL;
    const FontFile *f = &files[file];
    TxFace nf = { .file = file, .px = px, .style = style, .scale = f->has_fm ? (float)px / (float)f->fm.upem : 0 };
    if (!f->has_fm && !face_open(&nf)) return NULL;
    TxFace *fc = NULL;
    if (n_faces < MAX_FACES) fc = &faces[n_faces++];
    else {
        /* full (more than MAX_FACES sizes in one frame is not expected): reuse the least recently used one */
        fc = &faces[0];
        for (int i = 1; i < MAX_FACES; i++)
            if (faces[i].used < fc->used) fc = &faces[i];
        close_face(fc);
    }
    *fc = nf;
    fc->used = ++face_clock;
    return fc;
}

/* ---------------------------------------------------------------- fallback fonts, read by jobs */

static unsigned font_gen;         /* grows when characters left out so far can be drawn */

/* The CJK file the UI language needs for every text: read on the main thread, like the Inter files */
static int own_cjk(void)
{
    Lang l = tr_lang();
    return l == LANG_ZH ? f_cjk[0] : l == LANG_JA ? f_cjk[1] : l == LANG_KO ? f_cjk[2] : -1;
}

typedef struct { int file; char path[800]; void *data; size_t size; } ReadJob;

static void read_run(void *ud)
{
    ReadJob *j = ud;
    j->data = read_all(j->path, &j->size);
}

static void read_done(void *ud, int dropped)
{
    ReadJob *j = ud;
    FontFile *f = &files[j->file];
    (void)dropped;                         /* no group: never dropped */
    f->data = j->data;
    f->size = j->size;
    f->state = j->data ? F_LOADED : F_MISSING;
    if (!j->data) LOGW("text", "font %s missing", f->path);
    free(j);
    font_gen++;
    app_dirty();
}

/* 0 = a job is reading the file: the character stays an empty field until then */
static int file_ready(int i)
{
    FontFile *f = &files[i];
    if (f->state == F_NEW && f->kind == K_CJK && i != own_cjk()) {
        ReadJob *j = calloc(1, sizeof *j);
        if (j) {
            j->file = i;
            snprintf(j->path, sizeof j->path, "%s%s", app_asset_dir(), f->path);
            f->state = F_READING;
            if (!jobs_submit(JP_VISIBLE, 0, NULL, read_run, read_done, j)) {
                f->state = F_NEW;
                free(j);
            }
        }
    }
    return f->state != F_READING;
}

/* The search through the device's fonts: once, when the first character asks for them. Reads the cmap table of every
 * file and keeps the files that add characters to the ones before them, so the bold and thin cuts of a family (sorted
 * last) cost nothing. */
enum { SYS_NEW, SYS_READING, SYS_KNOWN };
static int sys_state;
typedef struct { char path[160]; FontCov *cov; int chars; } SysFont;
typedef struct { FontCov *known; SysFont *f; int n, cap; } SysJob;

static void sys_add(SysJob *j, const char *path)
{
    if (j->n == j->cap) {
        int nc = j->cap ? j->cap * 2 : 64;
        SysFont *nf = realloc(j->f, (size_t)nc * sizeof *nf);
        if (!nf) return;
        j->f = nf;
        j->cap = nc;
    }
    memset(&j->f[j->n], 0, sizeof j->f[0]);
    snprintf(j->f[j->n++].path, sizeof j->f[0].path, "%s", path);
}

#if !defined(SHRUG_DESKTOP) && !defined(SHRUG_ANDROID)
static void sys_dir(SysJob *j, const char *dir, int depth)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && j->n < 512) {
        char p[160];
        int l = snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (e->d_name[0] == '.' || l >= (int)sizeof p) continue;
        const char *ext = p + l - 4;
        if (!strcasecmp(ext, ".ttf") || !strcasecmp(ext, ".otf") || !strcasecmp(ext, ".ttc")) sys_add(j, p);
        else if (depth && !strchr(e->d_name, '.')) sys_dir(j, p, depth - 1);
    }
    closedir(d);
}

/* regular cuts first, then by name, so the choice does not hang on the order of the directory */
static int other_cut(const char *path)
{
    static const char *const cut[] = { "bold", "thin", "light", "black", "heavy", "medium", "italic", "oblique",
                                       "condensed" };
    const char *name = strrchr(path, '/');
    char low[160];
    int n = 0;
    for (name = name ? name : path; *name && n < (int)sizeof low - 1; name++)
        low[n++] = (char)(*name >= 'A' && *name <= 'Z' ? *name + 32 : *name);
    low[n] = 0;
    for (int i = 0; i < COUNT_OF(cut); i++)
        if (strstr(low, cut[i])) return 1;
    return 0;
}

static int by_cut(const void *a, const void *b)
{
    const char *x = ((const SysFont *)a)->path, *y = ((const SysFont *)b)->path;
    int d = other_cut(x) - other_cut(y);
    return d ? d : strcmp(x, y);
}
#endif

static void sys_list(SysJob *j)
{
#ifdef SHRUG_DESKTOP
    static const char *const cand[] = { "C:/Windows/Fonts/seguisym.ttf", "C:/Windows/Fonts/segoeui.ttf",
                                        "C:/Windows/Fonts/Nirmala.ttc", "C:/Windows/Fonts/ebrima.ttf",
                                        "C:/Windows/Fonts/LeelawUI.ttf", "C:/Windows/Fonts/arial.ttf" };
    for (int i = 0; i < COUNT_OF(cand); i++) sys_add(j, cand[i]);
#elif defined(SHRUG_ANDROID)
    /* /system/fonts holds 200 to 300 files (emulator API 34, Fire TV API 30), most for scripts no chat uses. These are
     * the ones seen in names and chat lines; the Indic ones are called -VF or -Regular depending on the device. */
    static const char *const cand[] = { "NotoSansSymbols-Regular-Subsetted.ttf",
        "NotoSansSymbols-Regular-Subsetted2.ttf", "DroidSans.ttf", "NotoNaskhArabicUI-Regular.ttf",
        "NotoSansHebrew-Regular.ttf", "NotoSansThaiUI-Regular.ttf", "NotoSansDevanagariUI-VF.ttf",
        "NotoSansDevanagariUI-Regular.otf", "NotoSansBengaliUI-VF.ttf", "NotoSansBengaliUI-Regular.otf",
        "NotoSansTamilUI-VF.ttf", "NotoSansTamilUI-Regular.otf", "NotoSansTeluguUI-VF.ttf",
        "NotoSansTeluguUI-Regular.ttf", "NotoSansKannadaUI-VF.ttf", "NotoSansKannadaUI-Regular.ttf",
        "NotoSansGeorgian-VF.ttf", "NotoSansArmenian-VF.ttf", "NotoSansArmenian-Regular.otf",
        "NotoSansEthiopic-VF.ttf", "NotoSansEthiopic-Regular.ttf", "NotoSansCanadianAboriginal-Regular.ttf",
        "NotoSansCherokee-Regular.ttf", "NotoSansYi-Regular.ttf", "NotoSerifTibetan-VF.ttf",
        "NotoSansTibetan-Regular.ttf", "NotoSansMath-Regular.ttf", "Code2000.ttf",
        "NotoSansEgyptianHieroglyphs-Regular.ttf", "NotoSansCuneiform-Regular.ttf" };
    for (int i = 0; i < COUNT_OF(cand); i++) {
        char p[160];
        snprintf(p, sizeof p, "/system/fonts/%s", cand[i]);
        sys_add(j, p);
    }
#else
    sys_dir(j, "/usr/share/fonts", 2);
    qsort(j->f, (size_t)j->n, sizeof *j->f, by_cut);
#endif
}

static void sys_run(void *ud)
{
    SysJob *j = ud;
    Uint64 t0 = SDL_GetPerformanceCounter();
    int used = 0;
    sys_list(j);
    for (int i = 0; i < j->n; i++) {
        SysFont *f = &j->f[i];
        f->cov = fontcov_read(f->path);
        f->chars = f->cov ? fontcov_take_out(f->cov, j->known) : 0;
        fontcov_add(j->known, f->cov);
        used += f->chars > 0;
    }
    LOGI("text", "device fonts: %d files, %d with new characters, read in %u ms", j->n, used,
         (unsigned)((SDL_GetPerformanceCounter() - t0) * 1000 / SDL_GetPerformanceFrequency()));
    char line[900];
    int at = 0;
    for (int i = 0; i < j->n; i++) {       /* their names once a run: which device has which font (#691) */
        const char *name = strrchr(j->f[i].path, '/');
        at += snprintf(line + at, sizeof line - (size_t)at, " %s:%d", name ? name + 1 : j->f[i].path, j->f[i].chars);
        if (at > (int)sizeof line - 180 || i == j->n - 1) {
            LOGI("text", "device fonts:%s", line);
            at = 0;
        }
    }
}

static int chain_lang = -1;

static void sys_done(void *ud, int dropped)
{
    SysJob *j = ud;
    (void)dropped;
    int lost = 0;
    for (int i = 0; i < j->n; i++) {
        int k = j->f[i].chars ? add_file(j->f[i].path, NULL, K_SYS, 400) : -1;
        lost += j->f[i].chars && k < 0;
        if (k < 0) fontcov_free(j->f[i].cov);
        else files[k].cov = j->f[i].cov;
    }
    if (lost) LOGW("text", "%d device fonts more than fit", lost);
    fontcov_free(j->known);
    free(j->f);
    free(j);
    sys_state = SYS_KNOWN;
    chain_lang = -1;                       /* the chain takes them in */
    font_gen++;
    app_dirty();
}

static void sys_ask(void)
{
    if (sys_state != SYS_NEW) return;
    SysJob *j = calloc(1, sizeof *j);
    if (j) j->known = fontcov_new();
    if (!j || !j->known) { free(j); return; }
    for (int i = 0; i < N_COV; i++) fontcov_add(j->known, app_cov[i]);
    if (jobs_submit(JP_VISIBLE, 0, NULL, sys_run, sys_done, j)) {
        sys_state = SYS_READING;
        return;
    }
    fontcov_free(j->known);
    free(j);
}

/* ---------------------------------------------------------------- resolving a style */

static int clamp_i(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Compose FontMatcher over Inter's 400/600/700/800 */
static int inter_file(int w)
{
    static const int ws[4] = { 400, 600, 700, 800 };
    int best = -1;
    if (w < 400) {
        for (int i = 3; i >= 0; i--) if (ws[i] <= w) { best = i; break; }
        if (best < 0) for (int i = 0; i < 4; i++) if (ws[i] > w) { best = i; break; }
    } else if (w <= 500) {
        for (int i = 0; i < 4; i++) if (ws[i] >= w && ws[i] <= 500) { best = i; break; }
        if (best < 0) for (int i = 3; i >= 0; i--) if (ws[i] < w) { best = i; break; }
        if (best < 0) for (int i = 0; i < 4; i++) if (ws[i] > 500) { best = i; break; }
    } else {
        for (int i = 0; i < 4; i++) if (ws[i] >= w) { best = i; break; }
        if (best < 0) for (int i = 3; i >= 0; i--) if (ws[i] < w) { best = i; break; }
    }
    return f_inter[best < 0 ? 0 : best];
}

static int roboto_file(int w) { return f_roboto[clamp_i((w + 50) / 100, 3, 9) - 3]; }

/* minikin: fake bold when the wanted weight is >= 600 and at least 200 above the font's */
static int fake_bold(int wanted, int have) { return wanted >= 600 && wanted - have >= 200; }

static int family_of(const TextStyle *st)
{
    int fam = st->family == FAMILY_THEME ? (int)T.s.font : st->family;
    return fam < 0 || fam >= FONT__N ? FONT_INTER : fam;
}

static int primary_file(int fam, int w, int *style)
{
    *style = 0;
    switch (fam) {
    case FONT_SANS:
        return roboto_file(w);
    case FONT_SERIF: {
        int i = abs(w - 400) <= abs(w - 700) ? 0 : 1;
        if (fake_bold(w, i ? 700 : 400)) *style |= ST_BOLD;
        return f_serif[i];
    }
    case FONT_MONO:
        if (fake_bold(w, 400)) *style |= ST_BOLD;
        return f_mono;
    default: {
        int f = inter_file(w);
        if (w >= 600 && files[f].weight < 600) *style |= ST_BOLD;   /* Compose FontSynthesis.Weight */
        return f;
    }
    }
}

void fonts_resolve(const TextStyle *st, TxFont *out)
{
    register_files();
    memset(out, 0, sizeof *out);
    float scale = st->px > 0 ? 1.0f : T.s.textScale > 0 ? T.s.textScale : 1.0f;
    int px = st->px > 0 ? st->px : (int)lroundf(st->sp * 2.0f * scale);
    if (px < 1) px = 1;
    int w = st->weight > 0 ? st->weight : FW_REGULAR;
    int style = 0;
    int file = primary_file(family_of(st), w, &style);
    if (!load_file(file)) { style = 0; file = f_inter[0]; }
    if (st->italic) style |= ST_ITALIC;
    out->px = px;
    out->weight = w;
    out->italic = st->italic;
    out->primary = face_get(file, px, style);
    out->tracking = st->tracking >= 0 ? st->tracking : 0.5f * 2.0f * scale;   /* letterSpacing 0.5 sp */
    FontFile *f = &files[file];
    if (f->state > 0 && f->has_fm) {
        float k = (float)px / (float)f->fm.upem;
        out->ascent = roundf((float)f->fm.asc * k);         /* Paint.getFontMetricsInt rounds both */
        out->descent = roundf((float)-f->fm.desc * k);
        out->ul_pos = (float)-f->fm.ul_pos * k;
        out->ul_th = (float)f->fm.ul_th * k;
        out->st_pos = (float)f->fm.st_pos * k;
        out->st_th = (float)f->fm.st_th * k;
    } else if (out->primary) {
        out->ascent = (float)TTF_FontAscent(out->primary->plain);
        out->descent = (float)-TTF_FontDescent(out->primary->plain);
        out->ul_pos = px / 9.0f;
        out->ul_th = px / 18.0f;
        out->st_pos = px * 6.0f / 21.0f;
        out->st_th = px / 18.0f;
    } else {
        out->ascent = roundf(px * 0.96875f);
        out->descent = roundf(px * 0.2421875f);
    }
    if (out->ul_th < 1) out->ul_th = 1;
    if (out->st_th < 1) out->st_th = 1;
    out->line_h = st->line_h > 0 ? st->line_h : out->ascent + out->descent;
}

/* ---------------------------------------------------------------- fallback chain */

static int chain[MAX_FILES], n_chain;
static int chain_primary_kind = -1, chain_roboto = -1;

static void build_chain(const TxFont *f)
{
    static int cov_done;
    if (!cov_done) {                       /* what the boot thread read */
        cov_done = 1;
        if (!preloaded(N_PRELOAD + 1)) read_cov();
        for (int i = 0; i < 7; i++) files[f_roboto[i]].cov = app_cov[0];
        for (int i = 0; i < 3; i++) files[f_cjk[i]].cov = app_cov[1 + i];
    }
    int kind = f->primary ? files[f->primary->file].kind : K_INTER;
    int rob = roboto_file(f->weight);
    int lang = (int)tr_lang();
    if (lang == chain_lang && kind == chain_primary_kind && rob == chain_roboto && n_chain) return;
    chain_lang = lang;
    chain_primary_kind = kind;
    chain_roboto = rob;
    n_chain = 0;
    if (kind != K_ROBOTO) chain[n_chain++] = rob;                       /* sans-serif first, as fonts.xml */
    int order[3] = { 0, 1, 2 };                                          /* sc, jp, kr */
    if (lang == LANG_JA) { order[0] = 1; order[1] = 0; }
    else if (lang == LANG_KO) { order[0] = 2; order[1] = 0; order[2] = 1; }
    for (int i = 0; i < 3; i++) chain[n_chain++] = f_cjk[order[i]];
    for (int i = 0; i < n_files; i++)
        if (files[i].kind == K_SYS) chain[n_chain++] = i;
}

#define CP_CACHE 2048
static struct { uint32_t cp; int key; int slot; } cp_cache[CP_CACHE];   /* (cp, chain key) -> chain slot */

static uint32_t notified[64];
static int n_notified;

static int chain_find(uint32_t cp)          /* the chain slot that has cp, else -1 */
{
    for (int i = 0; i < n_chain; i++)
        if (files[chain[i]].state != F_MISSING && fontcov_has(files[chain[i]].cov, cp)) return i;
    return -1;
}

int fonts_app_has(const TxFont *f, uint32_t cp)
{
    if (f->primary && file_has(f->primary->file, cp)) return 1;
    build_chain(f);
    int s = chain_find(cp);
    return s >= 0 && files[chain[s]].kind != K_SYS;
}

TxFace *fonts_face_for(const TxFont *f, uint32_t cp, int *slot)
{
    *slot = 0;
    if (!f->primary) return NULL;
    if (file_has(f->primary->file, cp)) return f->primary;
    build_chain(f);
    int key = chain_lang * 64 + chain_primary_kind * 16 + chain_roboto + 1;
    unsigned h = (cp * 2654435761u) % CP_CACHE;
    int s = -1;
    if (cp_cache[h].cp == cp && cp_cache[h].key == key) s = cp_cache[h].slot;
    else {
        s = chain_find(cp);
        if (s < 0 && sys_state != SYS_KNOWN) {
            sys_ask();
            *slot = TX_PENDING;
            return f->primary;
        }
        cp_cache[h].cp = cp;
        cp_cache[h].key = key;
        cp_cache[h].slot = s;
    }
    if (s < 0) {
        int seen = 0;
        for (int i = 0; i < n_notified; i++) seen |= notified[i] == cp;
        if (!seen && n_notified < COUNT_OF(notified)) {
            notified[n_notified++] = cp;
            LOGW("text", "no font has U+%04X", (unsigned)cp);
        }
        *slot = TX_NO_GLYPH;
        return f->primary;
    }
    int file = chain[s];
    if (!file_ready(file)) { *slot = TX_PENDING; return f->primary; }
    int style = (f->italic ? ST_ITALIC : 0) | (fake_bold(f->weight, files[file].weight) ? ST_BOLD : 0);
    TxFace *fc = face_get(file, f->px, style);
    if (!fc) { *slot = TX_NO_GLYPH; return f->primary; }
    *slot = 1 + s;
    return fc;
}

float fonts_advance(TxFace *fc, uint32_t cp)
{
    if (!fc) return 0;
    FontFile *f = &files[fc->file];
    if (f->has_fm && (int)cp < f->fm.n && f->fm.adv[cp] != 0xFFFF) return (float)f->fm.adv[cp] * fc->scale;
    int minx, maxx, miny, maxy, adv = 0;
    if (!face_open(fc) || TTF_GlyphMetrics32(fc->plain, cp, &minx, &maxx, &miny, &maxy, &adv) != 0) return 0;
    return (float)adv;
}

void fonts_ink(TxFace *fc, uint32_t cp, float *x0, float *x1)
{
    int minx = 0, maxx = 0, miny, maxy, adv;
    if (!fc || !face_open(fc) || TTF_GlyphMetrics32(fc->plain, cp, &minx, &maxx, &miny, &maxy, &adv) != 0) minx = maxx = 0;
    *x0 = (float)minx;
    *x1 = (float)maxx;
}

float fonts_kern(TxFace *fc, uint32_t a, uint32_t b)
{
    if (!fc) return 0;
    FontFile *f = &files[fc->file];
    if (!f->has_fm || (int)a >= f->fm.n || (int)b >= f->fm.n || !f->fm.nl) return 0;
    int l = f->fm.lc[a], r = f->fm.rc[b];
    if (!l || !r) return 0;
    return (float)f->fm.kern[l * f->fm.nr + r] * fc->scale;
}

int fonts_init(void)
{
    if (!TTF_WasInit() && TTF_Init() != 0) {
        LOGE("text", "TTF_Init: %s", TTF_GetError());
        return -1;
    }
    register_files();
    return 0;
}

int fonts_has_glyph(uint32_t cp)
{
    register_files();
    if (file_has(f_inter[0], cp)) return 1;
    TextStyle st = text_style(14, FW_REGULAR);
    st.family = FONT_INTER;
    TxFont f;
    fonts_resolve(&st, &f);
    int slot;
    fonts_face_for(&f, cp, &slot);
    return slot >= 0;
}

unsigned fonts_gen(void) { return font_gen; }

int fonts_order_key(void)
{
    return (int)tr_lang();
}

int fonts_family_available(int family)
{
    register_files();
    switch (family) {
    case FAMILY_THEME:
    case FONT_INTER: return load_file(f_inter[0]);
    case FONT_SANS: return load_file(f_roboto[1]);
    case FONT_SERIF: return load_file(f_serif[0]);
    case FONT_MONO: return load_file(f_mono);
    default: return 0;
    }
}

/* ---------------------------------------------------------------- glyph bitmaps */

typedef struct {
    int file, px, style; uint32_t cp;
    SDL_Surface *s;               /* white glyph, NULL for an empty one (space) */
    int xoff, yoff;               /* surface top-left relative to (pen x, baseline) */
    size_t bytes;
    Uint32 used;
    int live;
} Glyph;

#define GCAP 8192
static Glyph gtab[GCAP];
static int n_glyphs;
static size_t glyph_bytes;
static Uint32 glyph_clock;

static unsigned ghash(int file, int px, int style, uint32_t cp)
{
    unsigned h = (unsigned)file * 73856093u ^ (unsigned)px * 19349663u ^ (unsigned)style * 83492791u ^ cp * 2654435761u;
    return h & (GCAP - 1);
}

static void glyph_drop(int i)
{
    if (gtab[i].s) SDL_FreeSurface(gtab[i].s);
    glyph_bytes -= gtab[i].bytes;
    memset(&gtab[i], 0, sizeof gtab[i]);
    n_glyphs--;
    for (int j = (i + 1) & (GCAP - 1); gtab[j].live; j = (j + 1) & (GCAP - 1)) {
        Glyph g = gtab[j];
        memset(&gtab[j], 0, sizeof gtab[j]);
        unsigned k = ghash(g.file, g.px, g.style, g.cp);
        while (gtab[k].live) k = (k + 1) & (GCAP - 1);
        gtab[k] = g;
    }
}

static void glyph_evict_lru(void)
{
    int best = -1;
    for (int i = 0; i < GCAP; i++)
        if (gtab[i].live && (best < 0 || gtab[i].used < gtab[best].used)) best = i;
    if (best >= 0) glyph_drop(best);
}

static Glyph *glyph_find(const TxFace *fc, uint32_t cp)
{
    for (unsigned i = ghash(fc->file, fc->px, fc->style, cp); gtab[i].live; i = (i + 1) & (GCAP - 1))
        if (gtab[i].cp == cp && gtab[i].file == fc->file && gtab[i].px == fc->px && gtab[i].style == fc->style)
            return &gtab[i];
    return NULL;
}

static const Glyph *glyph_get(TxFace *fc, uint32_t cp)
{
    Glyph *g = glyph_find(fc, cp);
    if (g) { g->used = ++glyph_clock; return g; }
    if (n_glyphs >= GCAP * 3 / 4) glyph_evict_lru();
    unsigned i = ghash(fc->file, fc->px, fc->style, cp);
    while (gtab[i].live) i = (i + 1) & (GCAP - 1);
    g = &gtab[i];
    memset(g, 0, sizeof *g);
    g->file = fc->file;
    g->px = fc->px;
    g->style = fc->style;
    g->cp = cp;
    g->live = 1;
    g->used = ++glyph_clock;
    n_glyphs++;
    if (cp == ' ' || cp == 0x3000 || !face_open(fc)) return g;
    SDL_Color white = { 255, 255, 255, 255 };
    SDL_Surface *s = TTF_RenderGlyph32_Blended(fc->ttf, cp, white);
    if (!s) return g;
    /* SDL_ttf renders a glyph like a one-character string: the pen starts at -minx when the left bearing is
       negative, and the baseline sits at the font ascent (lower when the glyph rises above it). */
    int minx = 0, maxx = 0, miny = 0, maxy = 0, adv = 0;
    TTF_GlyphMetrics32(fc->ttf, cp, &minx, &maxx, &miny, &maxy, &adv);
    int xstart = minx < 0 ? -minx : 0;
    int ystart = maxy > fc->ttf_ascent ? maxy - fc->ttf_ascent : 0;
    g->xoff = -xstart;
    g->yoff = -(ystart + fc->ttf_ascent);
    g->s = s;
    g->bytes = (size_t)s->w * (size_t)s->h * 4;
    glyph_bytes += g->bytes;
    PerfStats *p = app_perf_mut();
    p->glyph_renders++;
    p->glyph_bytes = glyph_bytes;
    return g;
}

/* ---------------------------------------------------------------- composing */

/* The face that rasterises fc's glyphs at `scale` (the same file and synthetic style at px * scale). */
static TxFace *scaled_face(TxFace *fc, float scale)
{
    if (scale == 1.0f) return fc;
    int px = (int)lroundf((float)fc->px * scale);
    TxFace *r = face_get(fc->file, px < 1 ? 1 : px, fc->style);
    return r ? r : fc;
}

int fonts_prepare(const TxLayout *L, float scale)
{
    for (int i = 0; i < L->n; i++) {
        const TxGlyph *gl = &L->g[i];
        if (!gl->face) continue;
        TxFace *fc = scaled_face(gl->face, scale > 0 ? scale : 1.0f);
        if (glyph_find(fc, gl->cp)) continue;
        if (gfx_defer()) return 0;
        glyph_get(fc, gl->cp);
    }
    return 1;
}

SDL_Texture *fonts_compose(const TxLayout *L, float scale, int *ox, int *oy, int *tw, int *th, size_t *bytes)
{
    *ox = *oy = *tw = *th = 0;
    *bytes = 0;
    const TxFont *f = L->font;
    const float k = scale > 0 ? scale : 1.0f;
    int x0 = 1 << 30, y0 = 1 << 30, x1 = -(1 << 30), y1 = -(1 << 30);
    for (int i = 0; i < L->n; i++) {
        const TxGlyph *gl = &L->g[i];
        if (!gl->face) continue;
        const Glyph *g = glyph_get(scaled_face(gl->face, k), gl->cp);
        if (!g->s) continue;
        int gx = (int)lroundf(gl->x * k) + g->xoff, gy = (int)lroundf(gl->y * k) + g->yoff;
        x0 = SHRUG_MIN(x0, gx);
        y0 = SHRUG_MIN(y0, gy);
        x1 = SHRUG_MAX(x1, gx + g->s->w);
        y1 = SHRUG_MAX(y1, gy + g->s->h);
    }
    SDL_Rect deco[64];
    int n_deco = 0;
    for (int l = 0; l < L->lines && n_deco < COUNT_OF(deco) - 1; l++) {
        const TxLine *ln = &L->ln[l];
        if (ln->w <= 0) continue;
        if (L->underline) {
            SDL_Rect r = { (int)lroundf(ln->x * k), (int)lroundf((ln->baseline + f->ul_pos) * k),
                           (int)lroundf(ln->w * k), (int)lroundf(f->ul_th * k) };
            deco[n_deco++] = r;
        }
        if (L->strike) {
            SDL_Rect r = { (int)lroundf(ln->x * k), (int)lroundf((ln->baseline - f->st_pos - f->st_th * 0.5f) * k),
                           (int)lroundf(ln->w * k), (int)lroundf(f->st_th * k) };
            deco[n_deco++] = r;
        }
    }
    for (int i = 0; i < n_deco; i++) {
        x0 = SHRUG_MIN(x0, deco[i].x);
        y0 = SHRUG_MIN(y0, deco[i].y);
        x1 = SHRUG_MAX(x1, deco[i].x + deco[i].w);
        y1 = SHRUG_MAX(y1, deco[i].y + deco[i].h);
    }
    if (x1 <= x0 || y1 <= y0) return NULL;                 /* only spaces or emoji */
    int maxt = gfx_max_texture() > 0 ? gfx_max_texture() : 4096;
    int W = SHRUG_MIN(x1 - x0, maxt), H = SHRUG_MIN(y1 - y0, maxt);
    SDL_Surface *all = SDL_CreateRGBSurfaceWithFormat(0, W, H, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!all) return NULL;
    SDL_FillRect(all, NULL, 0x00FFFFFF);
    for (int i = 0; i < L->n; i++) {
        const TxGlyph *gl = &L->g[i];
        if (!gl->face) continue;
        const Glyph *g = glyph_get(scaled_face(gl->face, k), gl->cp);
        if (!g->s) continue;
        SDL_Rect d = { (int)lroundf(gl->x * k) + g->xoff - x0, (int)lroundf(gl->y * k) + g->yoff - y0, g->s->w,
                       g->s->h };
        SDL_SetSurfaceBlendMode(g->s, SDL_BLENDMODE_BLEND);
        SDL_BlitSurface(g->s, NULL, all, &d);
    }
    for (int i = 0; i < n_deco; i++) {
        SDL_Rect r = deco[i];
        r.x -= x0;
        r.y -= y0;
        if (r.h < 1) r.h = 1;
        SDL_FillRect(all, &r, 0xFFFFFFFF);
    }
    /* linear filtering: a focused button scales its text by up to 6 % (gfx_push_scale), and nearest neighbour doubled
     * single pixel columns there, so strokes looked frayed. Drawn 1:1 on whole pixels linear
     * changes nothing. The hint as in gfxi_cache_put, not SDL_SetTextureScaleMode: the TV's SDL 2.0.14 lacks it. */
    char old_q[16];
    const char *hq = SDL_GetHint(SDL_HINT_RENDER_SCALE_QUALITY);
    snprintf(old_q, sizeof old_q, "%s", hq ? hq : "");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    SDL_Texture *tex = gfx_create_texture(all);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, old_q[0] ? old_q : "nearest");   /* unset means nearest */
    SDL_FreeSurface(all);
    if (!tex) return NULL;
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    *ox = x0;
    *oy = y0;
    *tw = W;
    *th = H;
    *bytes = (size_t)W * (size_t)H * 4;
    return tex;
}

void fonts_trim_to(size_t glyph_budget)
{
    while (glyph_bytes > glyph_budget && n_glyphs) glyph_evict_lru();
    app_perf_mut()->glyph_bytes = glyph_bytes;
    /* open faces: keep the 48 most recently used sizes */
    while (n_faces > 48) {
        int old = 0;
        for (int i = 1; i < n_faces; i++)
            if (faces[i].used < faces[old].used) old = i;
        close_face(&faces[old]);
        faces[old] = faces[--n_faces];
        memset(&faces[n_faces], 0, sizeof faces[n_faces]);
    }
}

void fonts_clear(void)
{
    for (int i = 0; i < GCAP; i++)
        if (gtab[i].live) {
            if (gtab[i].s) SDL_FreeSurface(gtab[i].s);
            memset(&gtab[i], 0, sizeof gtab[i]);
        }
    n_glyphs = 0;
    glyph_bytes = 0;
    app_perf_mut()->glyph_bytes = 0;
    memset(cp_cache, 0, sizeof cp_cache);
    chain_lang = -1;
}

#ifdef SHRUG_DESKTOP
/* font_stats: metrics fonts_sys (0 device fonts never searched, 1 being read, 2 read), fonts_sys_files (those in the
 * chain) and fonts_loaded (font files in use) */
REGISTER_TD("font_stats", td_font_stats);
int td_font_stats(const char *td_args_)
{
    (void)td_args_;
    int sys = 0, loaded = 0;
    for (int i = 0; i < n_files; i++) {
        sys += files[i].kind == K_SYS;
        loaded += files[i].state == F_LOADED;
    }
    td_metric("fonts_sys", sys_state);
    td_metric("fonts_sys_files", sys);
    td_metric("fonts_loaded", loaded);
    return 0;
}
#endif
