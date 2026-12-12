// Locale data of the 12 UI languages from the ICU of Node (P01, docs/arch/P01.md "Locale data").
//   node tests/fixtures/P01/locale_probe.mjs            JSON on stdout (what tools/gen_strings.py LOCALE holds)
//   node tests/fixtures/P01/locale_probe.mjs --samples > tests/fixtures/P01/fmt_cases.h   expected outputs of test_fmt.c
// Android formats with its own ICU (Android 11: ICU 66 / CLDR 36); Node 24 has ICU 78 / CLDR 48. Where those differ
// (German "Sept.", fr separators ...) the table follows Node: an assumption until a Fire TV spot-check (uncovered.md U2.1).
const LANGS = ['en', 'de', 'es', 'fr', 'pt', 'it', 'pl', 'tr', 'ru', 'ja', 'ko', 'zh'];
const UTC = { timeZone: 'UTC' };
const day = (y, m, d) => new Date(Date.UTC(y, m - 1, d, 12));

function part(fmt, date, type) {
  const p = fmt.formatToParts(date).find(p => p.type === type);
  return p ? p.value : '';
}

// A CLDR date pattern back from formatToParts of 2026-01-05: {d} {dd} {M} {MM} {MMM} {y} and literals.
function pattern(opts, lang) {
  const parts = new Intl.DateTimeFormat(lang, { ...opts, ...UTC }).formatToParts(day(2026, 1, 5));
  return parts.map(p => {
    if (p.type === 'day') return p.value.length === 2 ? '{dd}' : '{d}';
    if (p.type === 'month') return /^\d+$/.test(p.value) ? (p.value.length === 2 ? '{MM}' : '{M}') : '{MMM}';
    if (p.type === 'year') return '{y}';
    // ICU 78's ru "y\u202f\u0433." comes out of format() with a plain space (V8), as CLDR 36 on Android 11 wrote it
    if (p.type === 'literal') return p.value.replace(/\u202f/g, ' ');
    throw new Error(lang + ': unexpected part ' + p.type);
  }).join('');
}

const cap = s => s && s[0] !== s[0].toUpperCase() ? s[0].toUpperCase() + s.slice(1) : s;

function locale(lang) {
  const nf = new Intl.NumberFormat(lang);
  const group = part(nf, 1234567, 'group');
  const dec = part(nf, 1.5, 'decimal');
  const minGroup = nf.format(1234).includes(group) ? 1 : 2;
  const months = [...Array(12).keys()];
  // format context (next to a day), as java.time's TextStyle.SHORT/FULL; ja/zh give a bare number there, Java "1\u6708"
  const mon = style => months.map(m => {
    const v = part(new Intl.DateTimeFormat(lang, { day: 'numeric', month: style, ...UTC }), day(2026, m + 1, 15), 'month');
    return /^\d+$/.test(v) ? new Intl.DateTimeFormat(lang, { month: style, ...UTC }).format(day(2026, m + 1, 15)) : v;
  });
  const narrow = months.map(m => new Intl.DateTimeFormat(lang, { month: 'narrow', ...UTC }).format(day(2026, m + 1, 15)));
  // 2026-11-30 is a Monday; weekday in the format context (next to a date), as java.time's TextStyle.SHORT
  const wd = [...Array(7).keys()].map(i => part(new Intl.DateTimeFormat(lang, { weekday: 'short', day: 'numeric', month: 'long', year: 'numeric', ...UTC }), day(2026, 11, 30 + i), 'weekday'));
  const pr = new Intl.PluralRules(lang);
  const cats = pr.resolvedOptions().pluralCategories;
  const always = new Intl.RelativeTimeFormat(lang, { numeric: 'always', style: 'long' });
  const auto = new Intl.RelativeTimeFormat(lang, { numeric: 'auto', style: 'long' });
  const rel = {};
  for (const unit of ['minute', 'hour', 'day']) {
    for (const dir of ['past', 'future']) {
      const forms = {};
      for (const c of ['zero', 'one', 'two', 'few', 'many', 'other']) {
        let n = -1;
        for (let i = 0; i < 60 && n < 0; i++) if (pr.select(i) === c) n = i;
        if (n < 0) continue;
        const s = always.format(dir === 'past' ? -n : n, unit);
        if (!s.includes(String(n))) throw new Error(lang + ': no number in ' + s);
        forms[c] = cap(s.replace(String(n), '{0}'));
      }
      rel[unit + '_' + dir] = forms;
    }
  }
  const two = (v) => { const a = auto.format(v, 'day'), b = always.format(v, 'day'); return a === b ? '' : cap(a); };
  return {
    group, dec, min_group: minGroup,
    mon_short: mon('short'), mon_full: mon('long'), mon_narrow: narrow, wd_short: wd,
    date_medium: pattern({ dateStyle: 'medium' }, lang),
    date_ymmmd: pattern({ year: 'numeric', month: 'short', day: 'numeric' }, lang),
    plural_categories: cats,
    rel,
    today: cap(auto.format(0, 'day')), yesterday: cap(auto.format(-1, 'day')), tomorrow: cap(auto.format(1, 'day')),
    day_before_yesterday: two(-2), day_after_tomorrow: two(2),
  };
}

function samples(lang) {
  const nf = new Intl.NumberFormat(lang);
  const nums = [0, 7, 999, 1000, 1234, 9999, 12345, 123456, 1234567, -1234, -12345, 2147483647];
  const medium = new Intl.DateTimeFormat(lang, { dateStyle: 'medium', ...UTC });
  const ymmmd = new Intl.DateTimeFormat(lang, { year: 'numeric', month: 'short', day: 'numeric', ...UTC });
  const dates = [];
  for (let m = 1; m <= 12; m++) for (const d of [1, 5, 28]) dates.push([2026, m, d]);
  return {
    nf: nums.map(n => [n, nf.format(n)]),
    medium: dates.map(([y, m, d]) => [y, m, d, medium.format(day(y, m, d))]),
    ymmmd: dates.map(([y, m, d]) => [y, m, d, ymmmd.format(day(y, m, d))]),
  };
}

// Non-ASCII as \xNN escapes ("" after each so a following hex digit does not join the escape)
const cEsc = t => t.replace(/[\u0080-\uffff]/g, c => [...Buffer.from(c)].map(b => '\\x' + b.toString(16).toUpperCase()).join('') + '""');

if (process.argv.includes('--samples')) {
  const lines = ['/* Generated by tests/fixtures/P01/locale_probe.mjs --samples (Node ' + process.versions.node + ', ICU ' +
    process.versions.icu + ', CLDR ' + process.versions.cldr + '): expected outputs of tests/test_fmt.c. */',
    'typedef struct { int lang; long long v; const char *s; } FmtNf;',
    'typedef struct { int lang, y, m, d; const char *s; } FmtDate;'];
  const nf = [], med = [], ym = [];
  LANGS.forEach((l, i) => {
    const s = samples(l);
    s.nf.forEach(([v, t]) => nf.push(`{ ${i}, ${v}LL, ${cEsc(JSON.stringify(t))} }`));
    s.medium.forEach(([y, m, d, t]) => med.push(`{ ${i}, ${y}, ${m}, ${d}, ${cEsc(JSON.stringify(t))} }`));
    s.ymmmd.forEach(([y, m, d, t]) => ym.push(`{ ${i}, ${y}, ${m}, ${d}, ${cEsc(JSON.stringify(t))} }`));
  });
  lines.push('static const FmtNf fmt_nf_cases[] = {\n    ' + nf.join(',\n    ') + '\n};');
  lines.push('static const FmtDate fmt_medium_cases[] = {\n    ' + med.join(',\n    ') + '\n};');
  lines.push('static const FmtDate fmt_ymmmd_cases[] = {\n    ' + ym.join(',\n    ') + '\n};');
  console.log(lines.join('\n'));
} else {
  const out = {};
  for (const l of LANGS) out[l] = locale(l);
  out._icu = process.versions.icu;
  out._cldr = process.versions.cldr;
  console.log(JSON.stringify(out, null, 1));
}
