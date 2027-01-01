// Before the first paint: this browser's own colours. Anything unknown or no storage means Ocean and dark.
(() => {
  const r = document.documentElement;
  try {
    const p = localStorage.pal,
      t = localStorage.theme;
    if (/^p[2-6]$/.test(p)) r.dataset.pal = p;
    if (/^(light|auto)$/.test(t)) r.dataset.theme = t;
  } catch {}
})();
