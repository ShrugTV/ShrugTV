// Theme before the first paint (no flash): ?theme=light|dark, then the saved choice, then the phone's own setting
function pickTheme() {
  let t = null;
  try { t = localStorage.getItem('shrugtv.theme'); } catch (e) { /* private mode */ }
  if (t === 'light' || t === 'dark') return t;
  return matchMedia('(prefers-color-scheme: light)').matches ? 'light' : 'dark';
}
(function () {
  const q = new URLSearchParams(location.search).get('theme');
  const asked = q === 'light' || q === 'dark';
  if (asked) try { localStorage.setItem('shrugtv.theme', q); } catch (e) { /* private mode */ }
  document.documentElement.dataset.theme = asked ? q : pickTheme();
})();
