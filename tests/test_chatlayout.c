/*
 * Unit test of src/chat/chatlayout.c (P28, chat-4, chat-v3): StaticLayout-like breaking of a chat row with a fake
 * font (every byte 10 px, a space 5 px), and the line metrics of the Inter rows calibrated on reference shot 86
 * (28 px text: one line 42 px, baseline pitch 41 px, a line with a 50 px emote 50 px).
 */
#define CHATLAYOUT_DECLS_ONLY
#include "chatlayout.c"

#include <stdio.h>
#include <string.h>

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
#define NEAR(a, b) (((a) - (b)) < 0.01f && ((b) - (a)) < 0.01f)

static float fake_measure(void *ud, int style, const char *s, int len)
{
    (void)ud;
    float w = 0;
    for (int i = 0; i < len; i++) w += s[i] == ' ' ? 5.0f : (style == 1 ? 12.0f : 10.0f);
    return w;
}

static int fake_fit(void *ud, int style, const char *s, int len, float max_w)
{
    int k = 0;
    float w = 0;
    while (k < len) {
        float c = fake_measure(ud, style, s + k, 1);
        if (w + c > max_w) break;
        w += c;
        k++;
    }
    return k;
}

static ClMeasure M = { fake_measure, fake_fit, NULL, 28.0f, 1.15f };

static char text[512];
static ClAtom atoms[128];
static int natoms;

static void reset(void) { text[0] = 0; natoms = 0; }

/* words and spaces like chatview.c add_text */
static void add(int style, const char *s)
{
    int i = 0, len = (int)strlen(s);
    while (i < len) {
        int sp = s[i] == ' ', j = i;
        while (j < len && (s[j] == ' ') == sp) j++;
        int off = (int)strlen(text);
        strncat(text, s + i, (size_t)(j - i));
        if (sp) {
            for (int q = 0; q < j - i; q++) {
                ClAtom *a = &atoms[natoms++];
                memset(a, 0, sizeof *a);
                a->kind = CL_SPACE; a->style = (short)style; a->off = off + q; a->len = 1; a->h = 28; a->w = 5; a->over = -1;
            }
        } else {
            ClAtom *a = &atoms[natoms++];
            memset(a, 0, sizeof *a);
            a->kind = CL_TEXT; a->style = (short)style; a->off = off; a->len = j - i; a->h = 28; a->over = -1;
            a->w = fake_measure(NULL, style, s + i, j - i);
        }
        i = j;
    }
}

static int image(float w, float h, int over)
{
    ClAtom *a = &atoms[natoms++];
    memset(a, 0, sizeof *a);
    a->kind = CL_IMAGE; a->w = w; a->h = h; a->over = over;
    return natoms - 1;
}

static ClPiece P[256];
static ClLine L[32];
static int np, nl;

static float run(float max_w)
{
    return cl_layout(atoms, natoms, text, max_w, &M, P, 256, &np, L, 32, &nl);
}

/* the piece of atom a (first part) */
static const ClPiece *piece_of(int a)
{
    for (int i = 0; i < np; i++)
        if (P[i].atom == a) return &P[i];
    return NULL;
}

int main(void)
{
    /* Inter metrics at 28 px (FontMetricsInt) */
    ClFontMetrics f = cl_font_metrics(28);
    CHECK(f.asc == 28 && f.desc == 7 && f.top == 33 && f.bottom == 9);
    ClFontMetrics f22 = cl_font_metrics(22.4f);
    CHECK(f22.asc == 22 && f22.desc == 6);

    /* breaks at spaces; the space after "bbb" hangs; "ccc" starts the next line */
    reset();
    add(0, "aaa bbb ccc");
    run(75);
    CHECK(nl == 2);
    CHECK(piece_of(4)->line == 1 && NEAR(piece_of(4)->x, 0));
    CHECK(piece_of(2)->line == 0 && NEAR(piece_of(2)->x, 35));

    /* exactly full: fits */
    reset();
    add(0, "aaa bbb");
    run(65);
    CHECK(nl == 1);

    /* spaces at the end never push the next word: "aaaaaa  " + "b" on 60 px -> b on line 2 at x 0 */
    reset();
    add(0, "aaaaaa  b");
    run(60);
    CHECK(nl == 2 && piece_of(3)->line == 1 && NEAR(piece_of(3)->x, 0));

    /* a word longer than the line is broken inside: 16 chars on 75 px -> 7, 7, 2 */
    reset();
    add(0, "abcdefghijklmnop");
    run(75);
    CHECK(nl == 3);
    CHECK(np == 3 && P[0].len == 7 && P[1].len == 7 && P[2].len == 2);
    CHECK(P[2].line == 2 && NEAR(P[2].x, 0));

    /* a long word after other text starts on a new line before it is broken */
    reset();
    add(0, "ab abcdefghij");
    run(75);
    CHECK(nl == 3);
    CHECK(P[2].line == 1 && P[2].len == 7 && P[3].line == 2 && P[3].len == 3);

    /* bold name and ": " stay together (no break between two text atoms) */
    reset();
    add(1, "name");
    add(0, ": hi");
    run(50);              /* "name" 48 + ":" 10 = 58 > 50: the word "name:" is broken, not moved */
    CHECK(piece_of(0)->line == 0);

    /* an image is a break opportunity: it moves to the next line when it does not fit */
    reset();
    add(0, "aaaa");
    int im = image(50, 50, -1);
    run(80);
    CHECK(nl == 2 && piece_of(im)->line == 1 && NEAR(piece_of(im)->x, 0));

    /* an image wider than the line sits alone on its line */
    reset();
    add(0, "a ");
    im = image(120, 50, -1);
    add(0, " b");
    run(80);
    CHECK(piece_of(im)->line == 1 && NEAR(piece_of(im)->x, 0));

    /* zero-width emote: no width, centred over its base */
    reset();
    int base = image(50, 50, -1);
    int over = image(30, 50, base);
    add(0, " x");
    run(300);
    CHECK(NEAR(piece_of(over)->x, 10));
    CHECK(NEAR(piece_of(base + 3)->x, 55));         /* "x" after base 50 + space 5: the overlay took nothing */

    /* forced break (reply line) */
    reset();
    add(0, "reply");
    atoms[natoms].kind = CL_BREAK; atoms[natoms].over = -1; natoms++;
    add(0, "body");
    run(300);
    CHECK(nl == 2 && piece_of(2)->line == 1 && NEAR(piece_of(2)->x, 0));

    /* line metrics (StaticLayout, includeFontPadding, multiplier 1.15, no extra on the last line) */
    reset();
    add(0, "one");
    float h = run(300);
    CHECK(nl == 1 && NEAR(h, 42) && NEAR(L[0].baseline, 33));
    reset();
    add(0, "one two");
    h = run(40);
    CHECK(nl == 2);
    CHECK(NEAR(L[0].h, 46) && NEAR(L[1].h, 37) && NEAR(h, 83));
    CHECK(NEAR(L[1].baseline - L[0].baseline, 41));        /* ref 86: 137 -> 178 */
    reset();
    add(0, "a b c");
    h = run(12);
    CHECK(nl == 3 && NEAR(L[1].h, 40));                     /* middle line: 35 * 1.15 */
    /* a line with a 50 px emote is 50 px when it is the only line (ref 86 row "iamcarryingacake") */
    reset();
    add(0, "name: ");
    image(50, 50, -1);
    h = run(300);
    CHECK(NEAR(h, 50) && NEAR(L[0].baseline, 36));
    CHECK(NEAR(cl_image_top(L[0].baseline, 28, 50), 1));
    /* a badge (32 px) does not stretch the line */
    reset();
    image(32, 32, -1);
    add(0, " name: hi");
    h = run(300);
    CHECK(NEAR(h, 42));
    /* emote line that is not the last one gets the extra too: 50 + (int)(50 * (1.15f - 1) + 0.5) = 57, the float
     * multiplier of StaticLayout makes 7.4999 of the 7.5 */
    reset();
    image(50, 50, -1);
    add(0, " xxxx");
    h = run(60);
    CHECK(nl == 2 && NEAR(L[0].h, 57));
    /* compact: multiplier 1.0 */
    M.spacing = 1.0f;
    reset();
    add(0, "one two");
    h = run(40);
    CHECK(NEAR(h, 77));
    M.spacing = 1.15f;

    /* empty row */
    reset();
    h = run(300);
    CHECK(nl == 0 && NEAR(h, 0));

    printf("test_chatlayout: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
