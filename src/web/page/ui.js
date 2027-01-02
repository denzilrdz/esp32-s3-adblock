"use strict";
// Drawing: elements, icons, numbers, and changing the page without rebuilding it.
// Text from the network only ever goes through h(), which adds it as text, never as markup.
const NS = "http://www.w3.org/2000/svg";
const add = (e, k) => e.append(...k.flat(9).filter((x) => x != null && x !== false));
function h(t, p, ...k) {
  const e = document.createElement(t);
  add(e, k);
  for (const a in p || {}) {
    const v = p[a];
    if (v == null || v === false) continue;
    if (a.startsWith("on")) {
      e[a] = v;
      (e._h ||= []).push(a);
    } else e.setAttribute(a, v === true ? "" : v);
  }
  return e;
}
function s(t, p, ...k) {
  const e = document.createElementNS(NS, t);
  for (const a in p || {}) if (p[a] != null) e.setAttribute(a, p[a]);
  add(e, k);
  return e;
}
const $ = (q, e = document) => e.querySelector(q),
  $$ = (q, e = document) => [...e.querySelectorAll(q)],
  B = (...x) => h("b", {}, x);

// ---- numbers and times in the browser's own format
const nf = new Intl.NumberFormat(),
  n1 = new Intl.NumberFormat(undefined, { maximumFractionDigits: 1 }),
  tf = new Intl.DateTimeFormat(undefined, { hour: "numeric", minute: "2-digit" }),
  df = new Intl.DateTimeFormat(undefined, { day: "numeric", month: "long" }),
  dw = new Intl.DateTimeFormat(undefined, {
    weekday: "short",
    day: "numeric",
    month: "short",
    timeZone: "UTC",
  }),
  ds = new Intl.DateTimeFormat(undefined, { day: "numeric", month: "short", timeZone: "UTC" }),
  H12 = tf.resolvedOptions().hour12;
const f = (n) => nf.format(Math.round(n)),
  many = (n, one, more) => f(n) + " " + (n === 1 ? one : more),
  p2 = (n) => String(n).padStart(2, "0"),
  clk = (ms) => tf.format(ms),
  // "2:00" or "02:00", a time without a day
  ti = (q) => tf.format(new Date(2026, 0, 1, ...q.split(":"))),
  hr = (n) => (H12 ? (n % 12 || 12) + (n % 24 < 12 ? " AM" : " PM") : p2(n % 24) + ":00"),
  h2 = (n) => (H12 ? (n % 12 || 12) + (n % 24 < 12 ? "a" : "p") : p2(n % 24)),
  cx = (n) =>
    n >= 9950 ? Math.round(n / 1000) + "k" : n >= 1000 ? n1.format(n / 1000) + "k" : String(Math.round(n));

// ---- icons: single paths, only those in use
const IC = {
  home: "M4 11l8-7 8 7v8a1 1 0 0 1-1 1h-4v-6H9v6H5a1 1 0 0 1-1-1z",
  activity: "M4 7h16M4 12h10M4 17h13",
  devices:
    "M10 17H4a1 1 0 0 1-1-1V6a1 1 0 0 1 1-1h14a1 1 0 0 1 1 1v2M14 11h6a1 1 0 0 1 1 1v7a1 1 0 0 1-1 1h-6a1 1 0 0 1-1-1v-7a1 1 0 0 1 1-1z",
  blocking: "M12 3a9 9 0 1 0 0 18 9 9 0 0 0 0-18zM5.7 5.7l12.6 12.6",
  settings:
    "M4 8h9M19 8h1M4 16h1M11 16h9M16 5.5a2.5 2.5 0 1 0 0 5 2.5 2.5 0 0 0 0-5zM8 13.5a2.5 2.5 0 1 0 0 5 2.5 2.5 0 0 0 0-5z",
  go: "M7 17L17 7M9 7h8v8",
  next: "M9 6l6 6-6 6",
  down: "M6 9l6 6 6-6",
  ok: "M5 12.5l4.5 4.5L19 7.5",
  pause: "M9 6v12M15 6v12",
  search: "M10.5 4.5a6 6 0 1 0 0 12 6 6 0 0 0 0-12zM15 15l5 5",
  eye: "M3 12c2.5-4.5 5.500-6 9-6s6.500 1.500 9 6c-2.500 4.500-5.500 6-9 6s-6.500-1.500-9-6zM12 9.500a2.500 2.500 0 1 0 0 5 2.500 2.500 0 0 0 0-5z",
  up: "M12 16V5M7.5 9.5L12 5l4.500 4.500M5 19h14",
  play: "M8 5.5l10 6.500-10 6.500z",
  x: "M7 7l10 10M17 7L7 17",
  tab: "M4 6h16M4 12h16M4 18h16M10 6v12",
  chart: "M6 19v-7M12 19V5M18 19v-10",
  mem: "M12 7v5l3 2M12 4a8 8 0 1 0 0 16 8 8 0 0 0 0-16z",
  warn: "M12 3.5a8.5 8.5 0 1 0 0 17 8.500 8.500 0 0 0 0-17zM12 8v4.500M12 15.900v.1",
  phone: "M9 3h6a2 2 0 0 1 2 2v14a2 2 0 0 1-2 2H9a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2zM11 18h2",
  tablet:
    "M6.5 3h11A1.5 1.5 0 0 1 19 4.5v15a1.5 1.5 0 0 1-1.5 1.5h-11A1.5 1.5 0 0 1 5 19.5v-15A1.5 1.5 0 0 1 6.5 3zM11 18h2",
  laptop: "M6 6h12a1 1 0 0 1 1 1v9H5V7a1 1 0 0 1 1-1zM2.5 19h19",
  tv: "M4 5h16a1 1 0 0 1 1 1v10a1 1 0 0 1-1 1H4a1 1 0 0 1-1-1V6a1 1 0 0 1 1-1zM8 20h8",
  speaker:
    "M8.5 3h7A1.5 1.5 0 0 1 17 4.5v15a1.5 1.5 0 0 1-1.5 1.5h-7A1.5 1.5 0 0 1 7 19.5v-15A1.5 1.5 0 0 1 8.5 3zM12 11.5a3 3 0 1 0 0 6 3 3 0 0 0 0-6zM12 7v.1",
  console:
    "M8 8h8a5 5 0 0 1 4.9 4l.8 4a2.4 2.4 0 0 1-4.3 1.8L15.5 15h-7l-1.9 2.8A2.4 2.4 0 0 1 2.3 16l.8-4A5 5 0 0 1 8 8zM8 10.500v3M6.500 12h3M16 12v.1",
  camera:
    "M9 3h6a2 2 0 0 1 2 2v14a2 2 0 0 1-2 2H9a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2zM12 6.5a2.5 2.5 0 1 0 0 5 2.5 2.5 0 0 0 0-5zM12 16.5v.1",
  printer:
    "M7 9V4h10v5M7 17H4.5A1.5 1.5 0 0 1 3 15.5v-5A1.5 1.5 0 0 1 4.5 9h15a1.5 1.5 0 0 1 1.5 1.5v5a1.5 1.5 0 0 1-1.5 1.5H17M7 14h10v6H7z",
  watch: "M12 7a5 5 0 1 0 0 10 5 5 0 0 0 0-10zM9.5 7.500L10 3h4l.5 4.500M9.500 16.500L10 21h4l.5-4.500",
  smart: "M9 3v5M15 3v5M6 8h12v3.5a6 6 0 0 1-12 0zM12 17.5V21",
  info: "M12 3.5a8.5 8.5 0 1 0 0 17 8.500 8.500 0 0 0 0-17zM12 11v5M12 8v.1",
};
IC.other = IC.devices;
const ic = (k) =>
  s("svg", { class: "i", viewBox: "0 0 24 24", "aria-hidden": "true" }, s("path", { d: IC[k] }));
const LOGO = () =>
  s(
    "svg",
    { viewBox: "0 0 30 30", "aria-hidden": "true" },
    s("circle", { cx: 15, cy: 15, r: 15, fill: "var(--a1)" }),
    s("path", { d: "M8 15h9M22 9.5v11", stroke: "var(--o1)", "stroke-width": 4, "stroke-linecap": "round" }),
  );

// ---- motion
const RM = matchMedia("(prefers-reduced-motion:reduce)"),
  EASE = "cubic-bezier(.2,.8,.2,1)",
  wide = () => innerWidth >= 900;
// tween(owner, ms, step): a new call on the same owner takes over from the running one.
function tween(o, ms, step) {
  cancelAnimationFrame(o._r);
  if (RM.matches || document.hidden) return step(1);
  let t0;
  const run = (t) => {
    t0 ??= t;
    const q = Math.min(1, Math.max(0, (t - t0) / ms));
    step(1 - (1 - q) ** 3);
    if (q < 1) o._r = requestAnimationFrame(run);
  };
  o._r = requestAnimationFrame(run);
}
// A number that counts: up on the first view, from the old to the new value later.
const num = (n) => {
  const e = h("span", { class: "num" }, f(n));
  e._n = n;
  return e;
};
function count(e, from, to, ms) {
  e._n = to;
  e.textContent = f(to);
  if (from === to) return;
  e.style.cssText = `display:inline-block;min-width:${e.getBoundingClientRect().width}px`;
  tween(e, ms, (q) => {
    e.textContent = f(from + (to - from) * q);
    if (q === 1) e.style.cssText = "";
  });
}
// morph(a, b): make the live tree a look like the new tree b, keeping elements, focus and typed text.
function morph(a, b) {
  if (a.nodeType === 3) {
    if (a.data !== b.data) a.data = b.data;
    return;
  }
  if (a._busy || (a._keep && b._keep)) return;
  for (const { name: k, value: v } of [...b.attributes]) if (a.getAttribute(k) !== v) a.setAttribute(k, v);
  if (!a.matches(".mk"))
    for (const { name: k } of [...a.attributes])
      if (
        !b.hasAttribute(k) &&
        !(a._n != null && k === "style") &&
        !(k === "open" && a.nodeName === "DETAILS")
      )
        a.removeAttribute(k);
  for (const k of a._h || []) a[k] = null;
  a._h = b._h;
  for (const k of b._h || []) a[k] = b[k];
  if (b._n != null) {
    if (a._n !== b._n) count(a, a._n, b._n, 420);
    return;
  }
  if (b._c) {
    a._c = b._c;
    if (a._u) a._u(b._c.d);
    return;
  }
  kids(a, [...b.childNodes]);
  if (a.nodeName === "SELECT" && a.value !== b.value) a.value = b.value;
}
const sig = (n) =>
  n.nodeType === 3
    ? "#"
    : n.nodeName + (n.getAttribute("class") || "").split(" ")[0] + (n._c ? n._c.k : "") + (n._n != null);
function kids(a, bs) {
  const olds = [...a.childNodes],
    by = {},
    used = new Set();
  for (const n of olds) if (n.dataset && n.dataset.id) by["$" + n.dataset.id] = n;
  let i = 0;
  for (const b of bs) {
    const id = b.dataset && b.dataset.id,
      o = id
        ? by["$" + id]
        : olds.find((n) => !used.has(n) && !(n.dataset && n.dataset.id) && sig(n) === sig(b));
    if (o && !used.has(o) && sig(o) === sig(b)) {
      used.add(o);
      morph(o, b);
      if (a.childNodes[i] !== o) a.insertBefore(o, a.childNodes[i] || null);
    } else {
      a.insertBefore(b, a.childNodes[i] || null);
      used.add(b);
    }
    i++;
  }
  for (const n of olds) if (!used.has(n)) n.remove();
}
// flip(change): what moved glides from where it was, what is new fades in, what is gone fades out.
// Safe to interrupt.
const MV = "main>*,main li,.why,.swap",
  MO = new Map();
function flip(change) {
  if (RM.matches || document.hidden) return change();
  const old = new Map(),
    y0 = scrollY;
  for (const e of $$(MV)) old.set(e, e.getBoundingClientRect());
  change();
  MO.forEach((a) => a.cancel());
  MO.clear();
  const see = (r) => r.bottom > -60 && r.top < innerHeight + 60,
    dy = scrollY - y0;
  for (const e of $$(MV)) {
    const o = old.get(e),
      n = e.getBoundingClientRect(),
      up = e.parentElement.closest(MV);
    if (o) {
      old.delete(e);
      let x = o.left - n.left,
        y = o.top - n.top - dy;
      e._d = [x, y];
      if (up && up._d) {
        x -= up._d[0];
        y -= up._d[1];
      }
      if ((Math.abs(x) > 1 || Math.abs(y) > 1) && (see(o) || see(n)))
        MO.set(
          e,
          e.animate([{ transform: `translate(${x}px,${y}px)` }, { transform: "none" }], {
            duration: 280,
            easing: EASE,
          }),
        );
    } else {
      e._d = null;
      if (see(n) && !(up && !up._d))
        MO.set(
          e,
          e.animate(
            [
              { opacity: 0, transform: "translateY(-10px)" },
              { opacity: 1, transform: "none" },
            ],
            { duration: 260, easing: EASE },
          ),
        );
    }
  }
  const gone = [...old.keys()].filter((e) => !e.isConnected);
  for (const e of gone) {
    const r = old.get(e);
    if (!see(r) || gone.some((p) => p !== e && p.contains(e))) continue;
    const g = e.cloneNode(true);
    g.inert = true;
    g.setAttribute("aria-hidden", "true");
    for (const n of $$("[data-k],[id]", g)) {
      n.removeAttribute("data-k");
      n.removeAttribute("id");
    }
    const w = h(
      "div",
      {
        class: "gh",
        style: `position:fixed;z-index:4;margin:0;pointer-events:none;left:${r.left}px;top:${r.top}px;width:${r.width}px;height:${r.height}px;overflow:hidden`,
      },
      g,
    );
    document.body.append(w);
    w.animate([{ opacity: 1 }, { opacity: 0, transform: "scale(.98)" }], {
      duration: 150,
      easing: "ease-in",
      fill: "forwards",
    }).onfinish = () => w.remove();
  }
}
// Drawn once, then only told its new data: C[kind](element) gives the function that takes it.
const C = {},
  comp = (k, d, cls, p) => {
    const e = h("div", { class: cls, ...p });
    e._c = { k, d };
    return e;
  };

// ---- colours. The one place for names. The id is what gets stored, so a new name never resets a choice.
const PAL = [
  ["p1", "Ocean", "#3b63f5", "#b9dcff"],
  ["p2", "Citrus", "#c8f03c", "#a9a599"],
  ["p3", "Coral", "#ff6f86", "#f5e4c8"],
  ["p4", "Lavender", "#b79cff", "#e4f08a"],
  ["p5", "Ember", "#ff4c22", "#ffd02b"],
  ["p6", "Mono", "#d6d6da", "#6d6d73"],
];
const TH = [
  ["dark", "Dark"],
  ["light", "Light"],
  ["auto", "Same as device"],
];
const RT = document.documentElement,
  mem = (o, k, v) => {
    try {
      if (v === undefined) return o()[k];
      if (v === null) delete o()[k];
      else o()[k] = v;
    } catch {}
  },
  keep = (k, v) => mem(() => localStorage, k, v), // for good, in this browser
  tabKeep = (k, v) => mem(() => sessionStorage, k, v); // for this tab
// Browser bar and tab icon take the colours in use.
function chrome1() {
  const c = (k) => {
      const p = h("i", { style: `color:var(${k})` });
      document.body.append(p);
      const v = getComputedStyle(p).color;
      p.remove();
      return v;
    },
    set = (q, t, a) => {
      let e = $(q);
      if (!e) document.head.append((e = h(t)));
      for (const k in a) e.setAttribute(k, a[k]);
    };
  set("meta[name=theme-color]", "meta", { name: "theme-color", content: c("--pg") });
  set("link[rel=icon]", "link", {
    rel: "icon",
    href:
      "data:image/svg+xml," +
      encodeURIComponent(
        `<svg xmlns="${NS}" viewBox="0 0 30 30"><circle cx="15" cy="15" r="15" fill="${c("--a1")}"/><path d="M8 15h9M22 9.5v11" stroke="${c("--o1")}" stroke-width="4" stroke-linecap="round"/></svg>`,
      ),
  });
}
let XF;
function look(k, v) {
  const set = () => {
    if (k === "pal" && v === "p1") delete RT.dataset.pal;
    else RT.dataset[k] = v;
    chrome1();
    sync();
    if (st.v === "settings") draw();
  };
  keep(k, v);
  if (RM.matches || !document.startViewTransition) return set();
  RT.classList.add("xf");
  const t = (XF = document.startViewTransition(set)),
    no = () => {};
  t.ready.catch(no);
  t.finished.catch(no).then(() => {
    if (XF === t) RT.classList.remove("xf");
  });
}
const pal = () => RT.dataset.pal || "p1";
// The same choice as a small menu under the round button. Native popover: outside click, Escape and a
// second click close it.
const mi = (k, v, cls, ...c) =>
  h(
    "button",
    { role: "menuitemradio", class: cls, tabindex: -1, "data-m": k + v, onclick: () => look(k, v) },
    c,
  );
const menu = h(
  "div",
  { id: "am", popover: "auto", role: "menu", "aria-label": "Colours and theme" },
  h(
    "div",
    { role: "group", "aria-label": "Accent" },
    PAL.map(([k, n, a, b]) =>
      mi(
        "pal",
        k,
        "mi",
        h("span", { class: "sp", style: `background:linear-gradient(115deg,${a} 55%,${b} 55%)` }),
        n,
        ic("ok"),
      ),
    ),
  ),
  h(
    "div",
    { role: "group", "aria-label": "Light or dark", class: "seg" },
    h("i", { class: "mk" }),
    TH.map(([k, n]) => mi("theme", k, "", n)),
  ),
);
// Without popovers (Safari before 17, Firefox before 125) the same choice is only under Settings.
const POP = "popover" in HTMLElement.prototype;
const items = () => $$("[data-m]", menu);
function sync() {
  for (const e of items())
    e.setAttribute(
      "aria-checked",
      String(e.dataset.m === "pal" + pal() || e.dataset.m === "theme" + RT.dataset.theme),
    );
  marks();
}
function placeMenu() {
  const at = $("[data-k=ap]");
  if (!at) return menu.hidePopover();
  const b = at.getBoundingClientRect(),
    w = menu.offsetWidth,
    x = Math.max(12, Math.min(innerWidth - w - 12, b.right - w));
  menu.style.cssText = `position:${wide() ? "fixed" : "absolute"};left:${x}px;top:${b.bottom + 8 + (wide() ? 0 : scrollY)}px;transform-origin:${b.left + 23 - x}px 0;max-height:${Math.max(200, innerHeight - b.bottom - 20)}px`;
}
menu.addEventListener("toggle", (e) => {
  if (e.newState === "open") {
    placeMenu();
    sync();
    $(".mi[aria-checked=true]", menu).focus({ preventScroll: true });
  } else if (document.activeElement === document.body || menu.contains(document.activeElement)) fo("ap");
});
menu.onkeydown = (e) => {
  const a = items(),
    i = a.indexOf(document.activeElement),
    t = { ArrowDown: i + 1, ArrowRight: i + 1, ArrowUp: i - 1, ArrowLeft: i - 1, Home: 0, End: a.length - 1 }[
      e.key
    ];
  if (t != null) {
    e.preventDefault();
    a[(t + a.length) % a.length].focus();
  } else if (e.key === "Tab") {
    e.preventDefault();
    menu.hidePopover();
  }
};
// The white markers: one element per group that slides to the chosen item.
function marks() {
  for (const g of $$(".seg,nav")) {
    const m = $(".mk", g),
      a = $("[aria-current],[aria-pressed=true],[aria-checked=true]", g);
    if (!m) continue;
    m.style.opacity = a ? 1 : 0;
    if (!a || !a.offsetWidth) continue;
    if (!m._on) m.style.transition = "none";
    m.style.width = a.offsetWidth + "px";
    m.style.transform = `translateX(${a.offsetLeft}px)`;
    if (!m._on) {
      m._on = 1;
      m.offsetWidth;
      m.style.transition = "";
    }
  }
}
// Puts the focus on the control with this key: a redraw or a closed dialog may have replaced it.
const fo = (k) => {
  const e = k && $$("[data-k]").find((x) => x.dataset.k === k);
  if (e) e.focus({ preventScroll: true });
  return e;
};
