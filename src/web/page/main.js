// Puts the pages together, moves between them, and starts.
const NAV = [
  ["home", "Home"],
  ["activity", "Activity"],
  ["devices", "Devices"],
  ["blocking", "Blocking"],
  ["settings", "Settings"],
];
const PAGES = { home, activity, devices: devicesPage, blocking, settings };
const go = (k, v) => {
  st[k] = v;
  draw();
};
const page = (v, x) => {
  const run = () => {
    if (!x || !x.open) WY = null;
    Object.assign(
      st,
      { v, open: "", dopen: "", q: "", dq: "", rq: "", all: 0, flt: "all", dev: "", help: 0 },
      x,
    );
    // A field keeps what is typed in it, so it has to be emptied with its filter.
    for (const e of $$("#sq,#rq,#dq")) e.value = "";
    // Two pages show lookups, each its own part of them.
    LAST.log = 0;
    if (v === "devices") openHelp();
    draw();
    scrollTo(0, 0);
    // The part of the page that this was about.
    const e = x && x.to && fo(x.to);
    if (e) e.scrollIntoView({ block: "center" });
  };
  if (st.v === v || RM.matches) run();
  else if (document.startViewTransition) {
    const t = document.startViewTransition(run),
      no = () => {};
    t.ready.catch(no);
    t.finished.catch(no);
    t.updateCallbackDone.then(refresh, no);
    return;
  } else run();
  refresh();
};
// The handler of everything that leads to another page.
const see = (v, x) => (e) => {
  if (e) e.preventDefault();
  if (location.hash !== "#" + v) history.pushState(null, "", "#" + v);
  page(v, x);
};

const seen = {};
let app, frame; // what is on the screen: a page name or a screen of entry.js
const top1 = () =>
  h(
    "header",
    { class: "top" },
    h("div", { class: "logo" }, LOGO(), h("span", {}, "S3 AdBlock")),
    h(
      "nav",
      { "aria-label": "Main" },
      h("i", { class: "mk" }),
      NAV.map(([k, l]) =>
        h(
          "a",
          { href: "#" + k, "data-k": "n" + k, "aria-current": st.v === k ? "page" : null, onclick: see(k) },
          ic(k),
          l,
          k === "devices" && helpOn() && S.help.waiting
            ? h("span", { class: "bdg tn" }, S.help.waiting, h("span", { class: "sr" }, " waiting"))
            : null,
        ),
      ),
    ),
    h(
      "div",
      { class: "tools" },
      POP &&
        h(
          "button",
          {
            type: "button",
            class: "rnd",
            "aria-label": "Colours and theme",
            "aria-haspopup": "menu",
            popovertarget: "am",
            "data-k": "ap",
          },
          h("span", { class: "sp" }),
        ),
    ),
  );
function draw() {
  app ||= $("#app");
  const on = document.activeElement,
    k = on && on.dataset && on.dataset.k,
    row1 = on && on.closest && on.closest(".rq li"),
    inside = st.ph === "in",
    name = inside ? st.v : st.ph;
  let next;
  if (!inside) next = [G[st.ph]()];
  else {
    const zone = st.first ? 0 : zoneMs();
    M = st.first ? null : days(HI, zone);
    next = [
      top1(),
      h(
        "main",
        { "data-id": st.v + (st.first ? "0" : ""), "data-old": st.lost ? "1" : null },
        st.first
          ? [
              h("h1", { class: "sr" }, "Loading"),
              st.lost || st.busy ? notices() : null,
              card("hero", grey(40, 70, 90)),
              card("x7", grey(40, 70, 90)),
              card("x7", grey(54, 88, 70)),
            ]
          : [st.v === "home" ? h("h1", { class: "sr" }, "Home") : null, notices(), PAGES[st.v]()],
      ),
      st.first ? null : unsaved(),
    ];
  }
  document.title =
    (inside
      ? (S && !S.blocking ? "Paused, " : "") +
        (st.v === "home" ? "" : NAV.find((n) => n[0] === st.v)[1] + " – ")
      : "") + "S3 AdBlock";
  next = next.flat(9).filter(Boolean);
  const y = scrollY,
    real = inside && !st.first,
    first = real && !seen[name],
    same = frame === name + !!st.first,
    put = () => {
      kids(app, next);
      if (first) {
        app.className = "go";
        clearTimeout(app._t);
        app._t = setTimeout(() => (app.className = ""), 900);
      }
      for (const e of $$(".ln,.bars", app))
        if (e._c && !e._u) {
          e._u = C[e._c.k](e);
          e._u(e._c.d);
        }
      marks();
      steady(y);
    };
  if (same) flip(put);
  else put();
  frame = name + !!st.first;
  if (first) {
    seen[name] = 1;
    if (!RM.matches) for (const e of $$(".num", app)) count(e, 0, e._n, 560);
  }
  for (const d of $$("dialog[open]")) if (d._live && S) d._live();
  // The focused control may be gone: a changed "why" panel has another one in its place.
  if (k && (!document.activeElement || document.activeElement === document.body) && !fo(k)) {
    if (st.open) fo("a1") || fo("o" + st.open);
    else if (row1) {
      // Answered elsewhere: the row is another element by now.
      const e = rqLis().find((x) => x.dataset.id === row1.dataset.id);
      if (e) e.focus({ preventScroll: true });
    }
  }
}
const refit = () => {
  for (const e of $$(".ln,.bars", app)) if (e._u) e._u();
  marks();
  steady();
};

let y0 = 0;
addEventListener(
  "scroll",
  () => {
    const y = scrollY,
      n = $("nav");
    if (Math.abs(y - y0) < 12) return;
    if (n) n.classList.toggle("low", y > y0 && y > 80 && y + innerHeight < RT.scrollHeight - 40);
    y0 = y;
  },
  { passive: true },
);
const fromHash = () => {
  const v = location.hash.slice(1);
  return NAV.some((n) => n[0] === v) ? v : "home";
};
addEventListener("popstate", () => page(fromHash()));
let W0 = wide();
addEventListener("resize", () => {
  if (wide() !== W0) {
    W0 = wide();
    draw();
  } else refit();
  if (POP && menu.matches(":popover-open")) placeMenu();
});
matchMedia("(prefers-color-scheme:dark)").addEventListener("change", chrome1);

if (POP) document.body.append(menu);
st.v = fromHash();
// The first answer mostly takes less than a tenth of a second. "Connecting" looks like the login, so shown
// at once it flashed up at every reload, although the user was logged in.
setTimeout(() => st.ph === "conn" && draw(), 1000);
chrome1();
sync();
// Said before the page was loaded again.
st.why = tabKeep("why");
tabKeep("why", null);
if (document.fonts) document.fonts.ready.then(refit);
start();
