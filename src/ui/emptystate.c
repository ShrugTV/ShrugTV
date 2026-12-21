/* See emptystate.h. Everything comes from caches: the symbol from the icon cache at 96 px, the texts from the text
 * cache, the button from widgets.c; nothing is rasterised per frame. */
#include "emptystate.h"

#include "gfx.h"
#include "icons_ids.h"
#include "strings_ids.h"
#include "text.h"
#include "theme.h"
#include "tr.h"

#include <stdio.h>
#include <string.h>

#define ICON_PX 96.0f
#define TEXT_W_MAX 1100.0f

static TextStyle st_head(void) { return text_style(20, FW_SEMIBOLD); }
static TextStyle st_line(void) { return text_style(13, FW_REGULAR); }
static TextStyle st_load(void) { return text_style(13, FW_REGULAR); }

/* the first sentence and the rest: after ". ", "! ", "? " or a full-width "。！？"; the heading drops its full stop */
static void split(const char *s, char *head, size_t hn, const char **rest)
{
    size_t n = strlen(s), cut = n;
    const char *r = s + n;
    for (size_t i = 0; i < n; i++) {
        if ((s[i] == '.' || s[i] == '!' || s[i] == '?') && s[i + 1] == ' ' && s[i + 2]) {
            cut = s[i] == '.' ? i : i + 1;
            r = s + i + 1;
            break;
        }
        if (!strncmp(s + i, "\xE3\x80\x82", 3) && s[i + 3]) { cut = i; r = s + i + 3; break; }        /* 。 */
        if ((!strncmp(s + i, "\xEF\xBC\x81", 3) || !strncmp(s + i, "\xEF\xBC\x9F", 3)) && s[i + 3]) {  /* ！？ */
            cut = i + 3;
            r = s + i + 3;
            break;
        }
    }
    if (cut == n && n > 0 && s[n - 1] == '.') cut = n - 1;
    else if (cut == n && n >= 3 && !strcmp(s + n - 3, "\xE3\x80\x82")) cut = n - 3;
    if (cut >= hn) cut = hn - 1;
    memcpy(head, s, cut);
    head[cut] = 0;
    while (*r == ' ') r++;
    *rest = r;
}

static void texts(const EmptyState *e, char *head, size_t hn, const char **line)
{
    const char *s = e->kind == NOTE_ERROR ? (e->error_text && *e->error_text ? e->error_text : tr(S_status_error))
                                          : e->empty_text ? e->empty_text : "";
    split(s, head, hn, line);
}

static const char *button_label(const EmptyState *e)
{
    if (e->kind == NOTE_ERROR) return e->no_retry ? NULL : tr(S_status_retry);
    if (e->kind == NOTE_EMPTY) return e->button;
    return NULL;
}

static ButtonSpec button_spec(const char *label)
{
    ButtonSpec b;
    memset(&b, 0, sizeof b);
    b.label = label;
    b.icon = IC_NONE;
    b.kind = BTN_PRIMARY;
    b.min_w_dp = 120;
    b.min_h_dp = 44;
    return b;
}

static float button_h(void)
{
    TextStyle ts = text_style(14, FW_MEDIUM);
    float h = text_line_height(&ts) + dp(20);
    return h > dp(44) ? h : dp(44);
}

static IconId icon_of(const EmptyState *e)
{
    if (e->kind == NOTE_ERROR) return IC_ic_baseline_refresh_24px;
    return e->kind == NOTE_EMPTY ? e->icon : IC_NONE;
}

static float col_w(float w) { return w < TEXT_W_MAX ? w : TEXT_W_MAX; }

/* the layout from the top: symbol, 10 dp, heading, 4 dp, line(s), 20 dp, button */
static float layout(const EmptyState *e, float w, float *head_y, float *line_y, float *btn_y, char *head, size_t hn,
                    const char **line)
{
    float y = 0;
    *head_y = *line_y = *btn_y = -1;
    if (e->kind == NOTE_LOADING) {
        TextStyle ts = st_load();
        return text_line_height(&ts);
    }
    texts(e, head, hn, line);
    if (icon_of(e) != IC_NONE) y += ICON_PX + dp(10);
    TextStyle hs = st_head(), ls = st_line();
    TextBox hb = { col_w(w), 2, TXT_CENTER }, lb = { col_w(w), 2, TXT_CENTER };
    if (head[0]) { *head_y = y; y += text_measure(head, &hs, &hb).h; }
    if ((*line)[0]) { y += dp(4); *line_y = y; y += text_measure(*line, &ls, &lb).h; }
    if (button_label(e)) { y += dp(20); *btn_y = y; y += button_h(); }
    return y;
}

float w_empty_state_height(const EmptyState *e, float w)
{
    char head[256];
    const char *line;
    float a, b, c;
    return layout(e, w, &a, &b, &c, head, sizeof head, &line);
}

float w_empty_state(FocusId btn_id, const EmptyState *e, Rectf area, int focused, int pressed, float *btn_y)
{
    char head[256];
    const char *line = "";
    float hy, ly, by;
    float h = layout(e, area.w, &hy, &ly, &by, head, sizeof head, &line);
    float top = area.h > h ? area.y + (float)(int)((area.h - h) / 2) : area.y;
    float cx = area.x + area.w / 2, cw = col_w(area.w), lx = cx - cw / 2;
    if (btn_y) *btn_y = 0;
    gfx_tag("w_empty_state");
    if (e->kind == NOTE_LOADING) {
        TextStyle ts = st_load();
        TextBox b = { cw, 1, TXT_CENTER };
        text_draw(tr(S_status_loading), &ts, &b, lx, top, T.c.textMuted);
        gfx_tag(NULL);
        return h;
    }
    if (icon_of(e) != IC_NONE) icon_draw(icon_of(e), cx - ICON_PX / 2, top, ICON_PX, T.c.textMuted);
    if (hy >= 0) {
        TextStyle hs = st_head();
        TextBox hb = { cw, 2, TXT_CENTER };
        text_draw(head, &hs, &hb, lx, top + hy, T.c.text);
    }
    if (ly >= 0) {
        TextStyle ls = st_line();
        TextBox lb = { cw, 2, TXT_CENTER };
        text_draw(line, &ls, &lb, lx, top + ly, T.c.textMuted);
    }
    const char *bl = button_label(e);
    if (bl && by >= 0) {
        ButtonSpec b = button_spec(bl);
        float bw = w_button_width(&b);
        w_button(btn_id, &b, (float)(int)(cx - bw / 2), top + by, focused, pressed);
        if (btn_y) *btn_y = top + by;
    }
    gfx_tag(NULL);
    return h;
}
