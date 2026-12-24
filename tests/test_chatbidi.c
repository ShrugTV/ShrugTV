/* LINK: chatlayout.c bidi.c */
/*
 * Unit test of src/chat/chatbidi.c: the pieces of a chat row with Hebrew in their visual order.
 * Fake font: every character 10 px, a space 5 px.
 */
#define CHATBIDI_DECLS_ONLY
#include "chatbidi.c"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define NEAR(a, b) (fabsf((float)(a) - (float)(b)) < 0.01f)

static float measure(void *ud, int style, const char *s, int len)
{
    (void)ud; (void)style;
    float w = 0;
    for (int i = 0; i < len; i++) w += s[i] == ' ' ? 5.0f : (s[i] & 0xC0) == 0x80 ? 0.0f : 10.0f;
    return w;
}
static int fit(void *ud, int style, const char *s, int len, float max_w)
{
    int k = 0;
    while (k < len) {
        int e = k + 1;
        while (e < len && (s[e] & 0xC0) == 0x80) e++;
        if (measure(ud, style, s, e) > max_w) break;
        k = e;
    }
    return k;
}
static const ClMeasure M = { measure, fit, NULL, 28.0f, 1.0f };

static char text[600];
static ClAtom atoms[128];
static ClPiece pc[160];
static ClLine ln[20];
static int na, tl, np, nl;
static short iso[1][2];

/* capitals stand for Hebrew letters, '*' for a picture of 50 px, '|' starts the message */
static void row(const char *s, float w)
{
    na = tl = 0;
    iso[0][0] = 0;
    for (; *s; s++) {
        if (*s == '|') { iso[0][0] = (short)na; continue; }
        ClAtom *t = na && atoms[na - 1].kind == CL_TEXT && *s != ' ' && *s != '*' && s[-1] != '|' ? &atoms[na - 1] : NULL;
        if (!t) {
            t = &atoms[na++];
            memset(t, 0, sizeof *t);
            t->kind = *s == ' ' ? CL_SPACE : *s == '*' ? CL_IMAGE : CL_TEXT;
            t->off = tl;
            t->over = -1;
            t->h = t->kind == CL_IMAGE ? 50 : 28;
        }
        if (*s == '*') { t->w = 50; t->off = 0; continue; }
        if (*s >= 'A' && *s <= 'Z') {
            text[tl++] = (char)0xD7;
            text[tl++] = (char)(0x90 + *s - 'A');
        } else {
            text[tl++] = *s;
        }
        t->len = tl - t->off;
        t->w = measure(NULL, 0, text + t->off, t->len);
    }
    iso[0][1] = (short)na;
    cl_layout(atoms, na, text, w, &M, pc, 160, &np, ln, 20, &nl);
}

/* the line as it is seen: pieces by x, right-to-left ones reversed */
static const char *seen(int line)
{
    static char out[200];
    int used[160] = { 0 }, n = 0;
    float x = -1;
    for (;;) {
        int b = -1;
        for (int p = 0; p < np; p++)
            if (pc[p].line == line && !used[p] && (b < 0 || pc[p].x < pc[b].x)) b = p;
        if (b < 0) break;
        used[b] = 1;
        if (x >= 0 && pc[b].x < x - 0.01f) return "overlap";
        for (; x >= 0 && pc[b].x > x + 0.01f; x += 5) out[n++] = ' ';
        x = pc[b].x + pc[b].w;
        if (atoms[pc[b].atom].kind == CL_IMAGE) { out[n++] = '*'; continue; }
        char one[100];
        int k = 0;
        for (int i = pc[b].off; i < pc[b].off + pc[b].len; i++)
            one[k++] = (unsigned char)text[i] == 0xD7 ? (char)('A' + (unsigned char)text[++i] - 0x90) : text[i];
        for (int i = 0; i < k; i++) out[n++] = pc[b].dir == 2 ? one[k - 1 - i] : one[i];
    }
    out[n] = 0;
    return out;
}

static int check(const char *s, float w, const char *l0, const char *l1)
{
    row(s, w);
    np = cl_bidi(atoms, na, text, (const short (*)[2])iso, 1, &M, pc, np, 160);
    int ok = !strcmp(seen(0), l0);
    if (!ok) printf("  '%s': '%s', not '%s'\n", s, seen(0), l0);
    if (l1 && strcmp(seen(1), l1)) { printf("  '%s', line 2: '%s', not '%s'\n", s, seen(1), l1); ok = 0; }
    return ok;
}

int main(void)
{
    static ClPiece was[160];
    /* without such characters the pieces stay */
    row("x: |hello big * world", 100);
    memcpy(was, pc, sizeof pc);
    int n = np;
    np = cl_bidi(atoms, na, text, (const short (*)[2])iso, 1, &M, pc, np, 160);
    CHECK(np == n && !memcmp(was, pc, sizeof *pc * (size_t)n));

    CHECK(check("x: |ABC DEF!", 1000, "x: !FED CBA", NULL));
    CHECK(np == 3 && pc[2].dir == 2 && NEAR(pc[2].x, 25) && NEAR(pc[2].w, 75));   /* the message is one text */
    CHECK(check("x: |ABC * DEF", 1000, "x: FED * CBA", NULL));                    /* emotes in between */
    CHECK(check("x: |ABC 12 DEF", 1000, "x: FED 12 CBA", NULL));
    CHECK(check("x: |ABC ok go DEF.", 1000, "x: .FED ok go CBA", NULL));
    CHECK(check("x: |hi ABC DEF * GHI yo", 1000, "x: hi IHG * FED CBA yo", NULL));
    CHECK(check("ABC: |hello", 1000, "CBA: hello", NULL));                        /* the name stays left */
    CHECK(check("ABC: |DEF", 1000, "CBA: FED", NULL));
    CHECK(check("x: |@y ABC DEF!", 1000, "x: !FED CBA @y", NULL));                /* a reply */
    CHECK(check("x: |@y ok ABC!", 1000, "x: @y ok CBA!", NULL) && check("x: |@AB", 1000, "x: BA@", NULL));
    /* broken lines: each in its own order, both from the left edge */
    CHECK(check("x: |ABC DEF GHI", 95, "x: FED CBA", "IHG"));
    for (int p = 0; p < np; p++) CHECK(pc[p].line == 0 || NEAR(pc[p].x, 0));
    /* a zero-width emote stays over its picture */
    row("x: |ABC ** DEF", 1000);
    int base = -1, over = -1;
    for (int i = 0; i < na; i++)
        if (atoms[i].kind == CL_IMAGE) { if (base < 0) base = i; else over = i; }
    atoms[over].over = base;
    atoms[over].w = 30;
    cl_layout(atoms, na, text, 1000, &M, pc, 160, &np, ln, 20, &nl);
    np = cl_bidi(atoms, na, text, (const short (*)[2])iso, 1, &M, pc, np, 160);
    float bx = -1, ox = -1;
    for (int p = 0; p < np; p++) {
        if (pc[p].atom == base) bx = pc[p].x;
        if (pc[p].atom == over) ox = pc[p].x;
    }
    CHECK(NEAR(bx, 25 + 30 + 5) && NEAR(ox, bx + 10));
    if (fails) { printf("test_chatbidi: %d failure(s)\n", fails); return 1; }
    printf("test_chatbidi: ok\n");
    return 0;
}
