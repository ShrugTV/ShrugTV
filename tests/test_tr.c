/* LINK: strings_gen.c locale_gen.c syslang.c */
/* NEEDS-CONTRACT: tr.h app.h prefs.h reg.h */
/*
 * Tests of src/i18n/tr.c (P01) against the tables of tools/gen_strings.py: lookup and fallback in the 12 languages,
 * decoded escapes, arrays resolved per language, the formatted="false" flags, CLDR plural categories (Node 24 /
 * ICU 78 Intl.PluralRules at 0..1e6, with Android 11's missing "many" at 1e6), the Java Formatter subset (expected
 * values from OpenJDK 25 String.format, docs/arch/P01.md), language codes and the restart after a language change.
 * python tools/build.py test --pkg P01 --only test_tr
 */
#define SDL_MAIN_HANDLED   /* app.h pulls in SDL; no SDL_main here */
#include "tr.h"
#include "strings_ids.h"
#include "strings_tables.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fixtures/P01/fakes.h"

static int failures, checks;

#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)
#define CHECK_STR(got, want) do { const char *g_ = (got), *w_ = (want); checks++; \
    if (strcmp(g_, w_)) { printf("FAIL line %d: \"%s\", expected \"%s\"\n", __LINE__, esc(g_), esc(w_)); failures++; } } while (0)

static char buf[512];

static const char *F(Lang l, const char *tmpl, TrArg a, TrArg b)
{
    TrArg av[2] = { a, b };
    tr_format_in(l, buf, sizeof buf, tmpl, av, 2);
    return buf;
}

static const char *F1(const char *tmpl, TrArg a) { return F(LANG_EN, tmpl, a, TA_S("")); }

#define FR_SEP "\xE2\x80\xAF"           /* U+202F */
#define NBSP "\xC2\xA0"

static void test_lookup(void)
{
    CHECK(tr_count() == S__N && S__N > 880);
    CHECK_STR(tr_name(S_player_btn_play), "player_btn_play");
    CHECK_STR(tr_in(LANG_EN, S_player_btn_play), "Play");
    CHECK_STR(tr_in(LANG_DE, S_player_btn_play), "Abspielen");
    CHECK_STR(tr_in(LANG_FR, S_player_btn_play), "Lecture");
    CHECK_STR(tr_in(LANG_PL, S_player_btn_play), "Odtwórz");
    CHECK_STR(tr_in(LANG_RU, S_player_btn_play), "Пуск");
    CHECK_STR(tr_in(LANG_JA, S_player_btn_play), "再生");
    CHECK_STR(tr_in(LANG_ZH, S_player_btn_play), "播放");
    CHECK_STR(tr_in(LANG_DE, S_player_next_channel), "Weiter mit %1$s in %2$d s");
    CHECK_STR(tr_in(LANG_DE, S_player_highlights_hint),
              "Die meistgesehenen Clips seit Sendestart. OK spielt einen Clip ab, Zurück führt wieder live.");
    /* aapt2 decoding: the quotes around the text go, \' becomes ' */
    CHECK_STR(tr_in(LANG_EN, S_pref_summary_filtering_exclude),
              "These items will be filtered out, and won't show up in any lists");
    /* the about texts of both editions (strings_about.xml) have all 12 languages since 3.6.0
     *; before, only English and German existed and the others showed English */
    CHECK(strlen(tr_in(LANG_EN, S_info_about_footer)) > 0);
    CHECK(strcmp(tr_in(LANG_DE, S_info_about_footer), tr_in(LANG_EN, S_info_about_footer)) != 0);
    CHECK(strcmp(tr_in(LANG_KO, S_info_about_footer), tr_in(LANG_EN, S_info_about_footer)) != 0);
    /* webOS-only strings of the kernel (res_webos, P00b) */
    CHECK_STR(tr_in(LANG_EN, S_webos_not_ported_yet), "Not ported yet: %1$s");
    CHECK_STR(tr_in(LANG_DE, S_webos_not_ported_yet), "Noch nicht portiert: %1$s");
    /* bad ids, bad languages */
    CHECK_STR(tr_in(LANG_DE, -1), "");
    CHECK_STR(tr_in(LANG_DE, S__N), "");
    CHECK_STR(tr_in((Lang)99, S_player_btn_play), "Play");
    /* every string has an English text that is never NULL; every language answers non-NULL */
    int nulls = 0;
    for (int l = 0; l < LANG__N; l++)
        for (int i = 0; i < S__N; i++) nulls += tr_in((Lang)l, i) == NULL;
    CHECK(nulls == 0);
    /* formatted="false": exactly the three strings of values/ that show a bare % (uncovered.md U1.2) */
    CHECK(gen_str_formatted[S_settings_recordings_tip] == 0);
    CHECK(gen_str_formatted[S_settings_home_tip] == 0);
    CHECK(gen_str_formatted[S_player_btn_play] == 1);
}

static void test_arrays(void)
{
    /* values/arrays.xml: @string/ references, the array itself exists only in values/ - Android resolves the
     * references in the asked language */
    CHECK(tr_arr_len(A_display_player_controls_timeout) >= 3);
    CHECK_STR(tr_arr_in(LANG_EN, A_display_player_controls_timeout, 0), "5 seconds");
    CHECK_STR(tr_arr_in(LANG_DE, A_display_player_controls_timeout, 0), "5 Sekunden");
    CHECK_STR(tr_arr_in(LANG_JA, A_display_player_controls_timeout, 1), "8秒");
    CHECK_STR(tr_arr_in(LANG_PL, A_display_player_controls_timeout, 1), "8 sekundach");
    /* the language list: first entry translated, the names in their own language */
    CHECK_STR(tr_arr_in(LANG_EN, A_app_language_names, 0), "Same as device");
    CHECK_STR(tr_arr_in(LANG_DE, A_app_language_names, 0), "Wie das Gerät");
    CHECK_STR(tr_arr_in(LANG_DE, A_app_language_names, 2), "Deutsch");
    CHECK(tr_arr_len(A_app_language_values) == 13);
    CHECK_STR(tr_arr_in(LANG_RU, A_app_language_values, 12), "zh");
    CHECK_STR(tr_arr_in(LANG_DE, A_app_language_values, 13), "");
    CHECK_STR(tr_arr_in(LANG_DE, A_app_language_values, -1), "");
    CHECK_STR(tr_arr_in(LANG_DE, -1, 0), "");
    for (int i = 0; i < A__N; i++)
        for (int l = 0; l < LANG__N; l++) {
            int n = tr_arr_len(i);
            if (n > 0 && !*tr_arr_in((Lang)l, i, n - 1) && *tr_arr_in(LANG_EN, i, n - 1)) {
                printf("FAIL array %s lang %d: last item empty\n", gen_arr_names[i], l);
                failures++;
            }
        }
}

static void test_plurals(void)
{
    static const long long N[] = { 0, 1, 2, 3, 5, 11, 12, 21, 22, 25, 101, 111, 1000000 };
    /* Node 24.20 Intl.PluralRules (ICU 78); "ma" at 1e6 in es fr pt it is CLDR >= 38/42 and becomes "ot" for Android
     * 11 (ICU 66), see TR_PLURAL_MANY_MILLION in tr.c */
    static const char *const want[LANG__N] = {
        "ot on ot ot ot ot ot ot ot ot ot ot ot",   /* en */
        "ot on ot ot ot ot ot ot ot ot ot ot ot",   /* de */
        "ot on ot ot ot ot ot ot ot ot ot ot ot",   /* es (ICU 78: ma at 1e6) */
        "on on ot ot ot ot ot ot ot ot ot ot ot",   /* fr (ICU 78: ma at 1e6) */
        "on on ot ot ot ot ot ot ot ot ot ot ot",   /* pt (ICU 78: ma at 1e6) */
        "ot on ot ot ot ot ot ot ot ot ot ot ot",   /* it (ICU 78: ma at 1e6) */
        "ma on fe fe ma ma ma ma fe ma ma ma ma",   /* pl */
        "ot on ot ot ot ot ot ot ot ot ot ot ot",   /* tr */
        "ma on fe fe ma ma ma on fe ma on ma ma",   /* ru */
        "ot ot ot ot ot ot ot ot ot ot ot ot ot",   /* ja */
        "ot ot ot ot ot ot ot ot ot ot ot ot ot",   /* ko */
        "ot ot ot ot ot ot ot ot ot ot ot ot ot",   /* zh */
    };
    static const char *const CAT[6] = { "ze", "on", "tw", "fe", "ma", "ot" };
    for (int l = 0; l < LANG__N; l++) {
        char got[64] = "";
        for (int i = 0; i < (int)(sizeof N / sizeof N[0]); i++) {
            strcat(got, CAT[plural_cat((Lang)l, N[i])]);
            if (i + 1 < (int)(sizeof N / sizeof N[0])) strcat(got, " ");
        }
        CHECK_STR(got, want[l]);
    }
    CHECK(plural_cat(LANG_RU, -21) == PL_ONE);
    CHECK(plural_cat(LANG_PL, 1000001) == PL_MANY);
    CHECK(plural_cat(LANG_RU, 1000002) == PL_FEW);

    /* templates: the language's own form, "other" when a category is missing there */
    CHECK_STR(tr_plural_in(LANG_EN, P_player_viewers, 1), "%1$s viewer");
    CHECK_STR(tr_plural_in(LANG_EN, P_player_viewers, 0), "%1$s viewers");
    CHECK_STR(tr_plural_in(LANG_DE, P_channel_viewers, 1), "%1$,d Zuschauer");
    CHECK_STR(tr_plural_in(LANG_RU, P_player_viewers, 21), "%1$s зритель");
    CHECK_STR(tr_plural_in(LANG_RU, P_player_viewers, 22), "%1$s зрителя");
    CHECK_STR(tr_plural_in(LANG_RU, P_player_viewers, 25), "%1$s зрителей");
    CHECK_STR(tr_plural_in(LANG_FR, P_player_viewers, 0), "%1$s spectateur");
    CHECK_STR(tr_plural_in(LANG_FR, P_player_viewers, 1000000), "%1$s spectateurs");
    CHECK_STR(tr_plural_in(LANG_JA, P_player_viewers, 1), "視聴者 %1$s 人");
    CHECK_STR(tr_plural_in(LANG_DE, -1, 1), "");

    /* Android's call: getQuantityString(theme_reset_count, n, n) */
    TrArg n5 = TA_D(5);
    tr_format_in(LANG_DE, buf, sizeof buf, tr_plural_in(LANG_DE, P_theme_reset_count, 5), &n5, 1);
    CHECK_STR(buf, "5 Werte geändert");
    TrArg n1 = TA_D(1);
    tr_format_in(LANG_RU, buf, sizeof buf, tr_plural_in(LANG_RU, P_theme_reset_count, 1), &n1, 1);
    CHECK_STR(buf, "Изменено 1 значение");
    TrArg big = TA_D(1234567);
    tr_format_in(LANG_FR, buf, sizeof buf, tr_plural_in(LANG_FR, P_channel_viewers, 1234567), &big, 1);
    CHECK_STR(buf, "1" FR_SEP "234" FR_SEP "567 spectateurs");
}

static void test_format(void)
{
    /* positions, reordering, ordinary indexes after explicit ones (Java: "%2$s %1$s %s %s %<s" -> "b a a b b") */
    CHECK_STR(F(LANG_EN, "%2$s %1$s %s %s %<s", TA_S("a"), TA_S("b")), "b a a b b");
    CHECK_STR(F(LANG_DE, "Weiter mit %1$s in %2$d s", TA_S("forsen"), TA_D(7)), "Weiter mit forsen in 7 s");
    CHECK_STR(F(LANG_EN, "%d%% done %%", TA_D(90), TA_S("")), "90% done %");
    CHECK_STR(F1("%s", TA_S(NULL)), "null");
    CHECK_STR(F1("x%sy", TA_S("")), "xy");
    CHECK_STR(F(LANG_EN, "%3$s|%s", TA_S("a"), TA_S("b")), "|a");          /* missing argument: nothing */
    CHECK_STR(F1("50%", TA_S("")), "50%");                                  /* lone % at the end stays */
    CHECK_STR(F1("a%nb", TA_S("")), "a\nb");
    /* %,d: locale grouping sign, always groups of three (no minimum grouping) */
    CHECK_STR(F(LANG_EN, "%1$,d", TA_D(1234567), TA_S("")), "1,234,567");
    CHECK_STR(F(LANG_DE, "%1$,d", TA_D(1234), TA_S("")), "1.234");
    CHECK_STR(F(LANG_ES, "%1$,d", TA_D(1234), TA_S("")), "1.234");
    CHECK_STR(F(LANG_IT, "%1$,d", TA_D(1234), TA_S("")), "1.234");
    CHECK_STR(F(LANG_FR, "%1$,d", TA_D(1234), TA_S("")), "1" FR_SEP "234");
    CHECK_STR(F(LANG_PL, "%1$,d", TA_D(1234), TA_S("")), "1" NBSP "234");
    CHECK_STR(F(LANG_RU, "%1$,d", TA_D(-1234567), TA_S("")), "-1" NBSP "234" NBSP "567");
    CHECK_STR(F(LANG_JA, "%1$,d", TA_D(1234), TA_S("")), "1,234");
    CHECK_STR(F(LANG_DE, "%d", TA_D(1234), TA_S("")), "1234");
    CHECK_STR(F(LANG_DE, "%d", TA_D(-9223372036854775807LL - 1), TA_S("")), "-9223372036854775808");
    /* OpenJDK 25: String.format(Locale.US, "[%5d][%-5d][%05d][%x][%x][%X][%,d][%+d][%(d][% d][%5s][%-5s|][%.2s][%S]") */
    TrArg av[14] = { TA_D(42), TA_D(42), TA_D(42), TA_D(255), TA_D(-1), TA_D(255), TA_D(-1234567), TA_D(5), TA_D(-5),
                     TA_D(5), TA_S("ab"), TA_S("ab"), TA_S("abcdef"), TA_S("hello") };
    tr_format_in(LANG_EN, buf, sizeof buf, "[%5d][%-5d][%05d][%x][%x][%X][%,d][%+d][%(d][% d][%5s][%-5s|][%.2s][%S]",
                 av, 14);
    CHECK_STR(buf, "[   42][42   ][00042][ff][ffffffff][FF][-1,234,567][+5][(5)][ 5][   ab][ab   |][ab][HELLO]");
    CHECK_STR(F1("%b", TA_S(NULL)), "false");
    CHECK_STR(F1("%c", TA_D(0x263A)), "\xE2\x98\xBA");
    /* %f: HALF_UP on the shortest digits (OpenJDK 25, Locale.US) */
    static const struct { double v; const char *f1, *f2, *f0; } fx[] = {
        { 0.05, "0.1", "0.05", "0" }, { 0.15, "0.2", "0.15", "0" }, { 0.25, "0.3", "0.25", "0" },
        { 0.35, "0.4", "0.35", "0" }, { 0.45, "0.5", "0.45", "0" }, { 1.45, "1.5", "1.45", "1" },
        { 2.675, "2.7", "2.68", "3" }, { -0.04, "-0.0", "-0.04", "-0" }, { -0.05, "-0.1", "-0.05", "-0" },
        { 9.96, "10.0", "9.96", "10" }, { 9.95, "10.0", "9.95", "10" }, { 99.95, "100.0", "99.95", "100" },
        { 0.0, "0.0", "0.00", "0" }, { -0.0, "-0.0", "-0.00", "-0" }, { 0.125, "0.1", "0.13", "0" },
        { 1e-5, "0.0", "0.00", "0" }, { 123.456, "123.5", "123.46", "123" }, { 0.9999, "1.0", "1.00", "1" },
        { 1e20, "100000000000000000000.0", "100000000000000000000.00", "100000000000000000000" },
    };
    for (int i = 0; i < (int)(sizeof fx / sizeof fx[0]); i++) {
        CHECK_STR(F1("%.1f", TA_F(fx[i].v)), fx[i].f1);
        CHECK_STR(F1("%.2f", TA_F(fx[i].v)), fx[i].f2);
        CHECK_STR(F1("%.0f", TA_F(fx[i].v)), fx[i].f0);
    }
    CHECK_STR(F1("%f", TA_F(1234567.891)), "1234567.891000");
    CHECK_STR(F1("%,.1f", TA_F(1234567.891)), "1,234,567.9");
    CHECK_STR(F(LANG_DE, "%,.1f", TA_F(1234567.891), TA_S("")), "1.234.567,9");
    CHECK_STR(F(LANG_DE, "%.1f h", TA_F(1.55), TA_S("")), "1,6 h");
    CHECK_STR(F(LANG_JA, "%.1f", TA_F(1.55), TA_S("")), "1.6");
    CHECK_STR(F1("%.1f", TA_F(0.0 / 0.0)), "NaN");
    CHECK_STR(F1("%.1f", TA_F(-1.0 / 0.0)), "-Infinity");
    /* %s of a double: Double.toString */
    static const struct { double v; const char *s; } ds[] = {
        { 1.0, "1.0" }, { 0.001, "0.001" }, { 0.0001, "1.0E-4" }, { 1234567.0, "1234567.0" }, { 1e7, "1.0E7" },
        { 12345678.9, "1.23456789E7" }, { 1.5e-5, "1.5E-5" }, { 100.0, "100.0" }, { 3.14159, "3.14159" },
        { -2.5, "-2.5" }, { 1e21, "1.0E21" }, { 0.1 + 0.2, "0.30000000000000004" },
    };
    for (int i = 0; i < (int)(sizeof ds / sizeof ds[0]); i++) CHECK_STR(F1("%s", TA_F(ds[i].v)), ds[i].s);
    CHECK_STR(F1("%s", TA_D(-42)), "-42");
    /* truncation never splits a UTF-8 sequence and returns the bytes written */
    char small[6];
    TrArg u = TA_S("abcäöü");
    int w = tr_format_in(LANG_EN, small, sizeof small, "%s", &u, 1);
    CHECK(w == 5 && !strcmp(small, "abc\xC3\xA4"));
    char small5[5];
    w = tr_format_in(LANG_EN, small5, sizeof small5, "%s", &u, 1);
    CHECK(w == 3 && !strcmp(small5, "abc"));
    char tiny[1] = { 'x' };
    CHECK(tr_format_in(LANG_EN, tiny, sizeof tiny, "abc", NULL, 0) == 0 && tiny[0] == 0);
    CHECK(tr_format_in(LANG_EN, buf, sizeof buf, NULL, NULL, 0) == 0 && buf[0] == 0);
    /* TRF / TRP as the screens call them */
    tr_set_lang(LANG_DE);
    TRF(buf, sizeof buf, S_player_next_channel, TA_S("forsen"), TA_D(9));
    CHECK_STR(buf, "Weiter mit forsen in 9 s");
    TRP(buf, sizeof buf, P_channel_viewers, 21097, TA_D(21097));
    CHECK_STR(buf, "21.097 Zuschauer");
    tr_set_lang(LANG_EN);
    TRP(buf, sizeof buf, P_channel_viewers, 1, TA_D(1));
    CHECK_STR(buf, "1 viewer");
}

static void test_codes(void)
{
    CHECK(tr_lang_from_code("de") == LANG_DE);
    CHECK(tr_lang_from_code("de-DE") == LANG_DE);
    CHECK(tr_lang_from_code("DE_at") == LANG_DE);
    CHECK(tr_lang_from_code("pt_BR") == LANG_PT);
    CHECK(tr_lang_from_code("pt-PT") == LANG_PT);
    CHECK(tr_lang_from_code("zh-Hans-CN") == LANG_ZH);
    CHECK(tr_lang_from_code("zh-TW") == LANG_ZH);
    CHECK(tr_lang_from_code("ja_JP.UTF-8") == LANG_JA);
    CHECK(tr_lang_from_code("ru@latin") == LANG_RU);
    CHECK(tr_lang_from_code("nl-NL") == LANG_EN);
    CHECK(tr_lang_from_code("deu") == LANG_EN);
    CHECK(tr_lang_from_code("C") == LANG_EN);
    CHECK(tr_lang_from_code("") == LANG_EN);
    CHECK(tr_lang_from_code(NULL) == LANG_EN);
    CHECK(tr_lang_from_code("system") == LANG_EN);
    for (int l = 0; l < LANG__N; l++) CHECK((int)tr_lang_from_code(tr_lang_code((Lang)l)) == l);
    CHECK_STR(tr_lang_code(LANG_PT), "pt");
    CHECK_STR(tr_lang_code((Lang)-1), "en");
}

#ifdef _WIN32
static void set_env(const char *k, const char *v)
{
    char s[128];
    snprintf(s, sizeof s, "%s=%s", k, v ? v : "");
    _putenv(s);
}
#else
static void set_env(const char *k, const char *v) { if (v) setenv(k, v, 1); else unsetenv(k); }
#endif

static void test_init_and_restart(void)
{
    set_env("LC_ALL", NULL);
    set_env("LC_MESSAGES", NULL);
    set_env("LANG", "de_DE.UTF-8");
    CHECK(tr_system_lang() == LANG_DE);
    set_env("LC_ALL", "fr_FR");
    CHECK(tr_system_lang() == LANG_FR);
    set_env("LC_ALL", NULL);
    set_env("LANG", "nl_NL");
    CHECK(tr_system_lang() == LANG_EN);
    set_env("LANG", "ja_JP");

    strcpy(fake_lang_pref, "system");
    tr_init();
    CHECK(tr_lang() == LANG_JA);
    CHECK(fake_listener != NULL);
    strcpy(fake_lang_pref, "ko");
    tr_init();
    CHECK(tr_lang() == LANG_KO);
    strcpy(fake_lang_pref, "xx");
    tr_init();
    CHECK(tr_lang() == LANG_EN);

    /* a change in the settings: EV_LANG with the new language, then the UI restarts on home */
    int emits = fake_emits;
    fake_restarts = 0;
    fake_set_lang_pref("de");
    CHECK(tr_lang() == LANG_DE && fake_emits == emits + 1 && fake_last_ev == EV_LANG && fake_last_a == LANG_DE);
    CHECK(fake_restarts == 1);
    CHECK_STR(tr(S_player_btn_play), "Abspielen");
    fake_set_lang_pref("ja");
    CHECK(tr_lang() == LANG_JA && fake_restarts == 2);
    /* "system" -> the device's language: Android restarts on any stored change, no EV_LANG when it stays */
    emits = fake_emits;
    fake_set_lang_pref("system");
    CHECK(tr_lang() == LANG_JA && fake_emits == emits && fake_restarts == 3);
    /* in the background: the language switches, the UI is not torn down (SettingsApi: foreground only) */
    fake_foreground = 0;
    fake_set_lang_pref("en");
    CHECK(tr_lang() == LANG_EN && fake_restarts == 3);
    fake_foreground = 1;
    /* tr_set_lang alone (testdrive "lang"): EV_LANG only on a real change */
    emits = fake_emits;
    tr_set_lang(LANG_EN);
    tr_set_lang((Lang)42);
    CHECK(fake_emits == emits && tr_lang() == LANG_EN);
}

int main(void)
{
    test_lookup();
    test_arrays();
    test_plurals();
    test_format();
    test_codes();
    test_init_and_restart();
    printf("test_tr: %s (%d checks, %d strings, %d arrays, %d plurals)\n", failures ? "FAILED" : "ok", checks, S__N,
           A__N, P__N);
    return failures != 0;
}
