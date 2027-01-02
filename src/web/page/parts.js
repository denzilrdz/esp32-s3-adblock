// What the pages are made of.
const card = (cls, ...k) => h("section", { class: "card " + cls }, k),
  big = (n, ...k) => h("div", { class: "big" }, typeof n === "number" ? num(n) : n, k),
  head = (t, ...x) => h("div", { class: "hd" }, h("h2", {}, t), x),
  say = (...k) => h("p", { class: "say" }, k),
  sub = (...k) => h("p", { class: "sub" }, k),
  fill = () => h("div", { class: "fill" }),
  pill = (cls, icon, t) => h("span", { class: "pill " + cls }, ic(icon), t),
  acts = (...k) => h("div", { class: "acts" }, k),
  // btn(words, what it does, {cls, k: focus key, l: longer name for screen readers, i: icon})
  btn = (t, onclick, o = {}) =>
    h(
      "button",
      { type: "button", class: "btn " + (o.cls || ""), "data-k": o.k, "aria-label": o.l, onclick },
      o.i && ic(o.i),
      t,
    ),
  sm = (t, onclick, o = {}) => btn(t, onclick, { ...o, cls: "sm " + (o.cls || "") }),
  rnd = (icon, l, onclick, k, cls = "") =>
    h(
      "button",
      { type: "button", class: "rnd " + cls, "aria-label": l, title: l, "data-k": k, onclick },
      ic(icon),
    ),
  row = (l, n, x, id) =>
    h("li", { "data-id": id }, h("div", { class: "l brk" }, l, n ? h("span", {}, n) : null), x),
  set = (...k) => h("ul", { class: "set" }, k),
  key = (x) =>
    h(
      "div",
      { class: "key" },
      x.map(([c, l]) => h("span", {}, h("i", { class: "sw " + c }), l)),
    ),
  none = (i, t, ...x) =>
    h(
      "div",
      { class: "none" },
      h("span", { class: "dic" }, ic(i)),
      h("h2", {}, t),
      h("p", { class: "sub" }, x),
    ),
  grey = (...w) =>
    h(
      "div",
      { class: "wait", "aria-label": "Loading", role: "img" },
      w.map((x) => h("div", { class: "sk", style: `width:${x}%` })),
    ),
  // A field that is in use stays, also when what it is for has just gone.
  inUse = (id) => (document.activeElement || {}).id === id,
  link = (t, v, x) => h("a", { class: "lk", href: "#" + v, onclick: see(v, x) }, t),
  // Chart or table, one button per card.
  tb = (id, n) =>
    rnd(
      st.tbl[id] ? "chart" : "tab",
      (st.tbl[id] ? "Show the chart: " : "Show as a table: ") + n,
      () => {
        st.tbl[id] = !st.tbl[id];
        draw();
      },
      "t" + id,
    ),
  to = (l, v) =>
    h("a", { class: "rnd", href: "#" + v, "aria-label": l, title: l, onclick: see(v) }, ic("go"));
const table = (cols, rows) =>
  h(
    "div",
    { class: "tw swap", tabindex: 0, role: "region", "aria-label": "Table" },
    h(
      "table",
      {},
      h(
        "thead",
        {},
        h(
          "tr",
          {},
          cols.map((c) => h("th", { scope: "col" }, c)),
        ),
      ),
      h(
        "tbody",
        {},
        rows.map((r) =>
          h(
            "tr",
            {},
            h("th", { scope: "row" }, r[0]),
            r.slice(1).map((c) => h("td", { class: "tn" }, c)),
          ),
        ),
      ),
    ),
  );
const seg = (l, x, v, cb, k) =>
    h(
      "div",
      { class: "seg", role: "group", "aria-label": l },
      h("i", { class: "mk" }),
      x.map(([a, b]) =>
        h(
          "button",
          { type: "button", "aria-pressed": String(v === a), "data-k": k + a, onclick: () => cb(a) },
          b,
        ),
      ),
    ),
  // A value that isn't in the list (set by a script or an import) is shown as it is, never replaced.
  sel = (l, x, v, cb, k, cls = "") =>
    h(
      "span",
      { class: "sel btn " + cls },
      h(
        "select",
        { "aria-label": l, "data-k": k, onchange: (e) => cb(e.target.value) },
        (x.some(([a]) => String(a) === String(v)) ? x : [...x, [v, String(v)]]).map(([a, b, p]) =>
          h("option", { value: a, selected: String(v) === String(a), ...p }, b),
        ),
      ),
      ic("down"),
    ),
  tgl = (on, l, cb, k) =>
    h("button", {
      type: "button",
      class: "tg",
      role: "switch",
      "data-k": k,
      "aria-checked": String(!!on),
      "aria-label": l,
      onclick: cb,
    });

// ---- fields. msg(field, "err" | "ok" | "", text) sets the line under it.
function msg(F, state, ...text) {
  F.dataset.s = state || "";
  const i = $("input", F);
  if (state === "err") i.setAttribute("aria-invalid", "true");
  else i.removeAttribute("aria-invalid");
  $(".msg", F).replaceChildren(
    text[0]
      ? h(
          "span",
          {},
          state === "err" ? ic("warn") : state === "ok" ? ic("ok") : null,
          h("span", { class: "brk" }, text),
        )
      : "",
  );
}
const bad = (i, t) => {
  msg(i.closest(".fld"), "err", t);
  i.focus();
  return false;
};
// Tells password managers whose password a form is about.
const userName = () =>
  h("input", {
    class: "sr",
    autocomplete: "username",
    value: st.user || "admin",
    readonly: true,
    tabindex: -1,
    "aria-hidden": "true",
  });
function fld(o) {
  const i = h("input", {
      id: o.id,
      name: o.id,
      type: o.type || "text",
      placeholder: o.ph || " ",
      value: o.val,
      "aria-describedby": o.id + "m",
      autocomplete: o.ac || "off",
      spellcheck: "false",
      autocapitalize: "off",
      maxlength: o.max,
      disabled: o.dis,
      "data-k": o.id,
    }),
    F = h("div", { class: "fld" + (o.dis ? " dis" : "") });
  i.oninput = (e) => {
    if (F.dataset.s) msg(F, "", o.hint);
    if (o.oninput) o.oninput(e);
  };
  let eye;
  add(F, [
    h("label", { for: o.id }, o.label),
    h(
      "div",
      { class: "box" },
      o.icon ? ic(o.icon) : null,
      i,
      o.clear
        ? h(
            "button",
            {
              type: "button",
              class: "clr",
              "aria-label": "Clear",
              onclick: () => {
                i.value = "";
                i.dispatchEvent(new Event("input"));
                i.focus();
              },
            },
            ic("x"),
          )
        : null,
      o.type === "password"
        ? (eye = h(
            "button",
            {
              type: "button",
              "aria-label": "Show password",
              "aria-pressed": "false",
              onclick: () => {
                const show = i.type === "password";
                i.type = show ? "text" : "password";
                eye.setAttribute("aria-pressed", String(show));
              },
            },
            ic("eye"),
          ))
        : null,
    ),
    h("p", { class: "msg", id: o.id + "m", "aria-live": "polite" }),
  ]);
  F._keep = 1;
  msg(F, o.err ? "err" : "", o.err || o.hint);
  return F;
}
// A form whose button works only once at a time. go(form elements) does it; false = an error is shown.
const form = (go, ...k) =>
  h(
    "form",
    {
      novalidate: true,
      onsubmit: async (e) => {
        e.preventDefault();
        const F = e.currentTarget;
        if (F._busy) return;
        F._busy = 1;
        try {
          await go(F.elements, e.submitter || $(".main", F));
        } finally {
          F._busy = 0;
          // While it was busy it wasn't redrawn.
          if (F.isConnected) draw();
        }
      },
    },
    k,
  );
// Ring and a verb in the button until `job` is done; its width stays, further clicks do nothing.
async function busy(b, text, job) {
  if (!b || b._busy) return;
  const was = [...b.childNodes];
  b._busy = 1;
  b.style.minWidth = b.offsetWidth + "px";
  b.setAttribute("aria-disabled", "true");
  b.replaceChildren(
    s(
      "svg",
      { class: "ring", viewBox: "0 0 18 18", "aria-hidden": "true" },
      s("circle", { cx: 9, cy: 9, r: 7, pathLength: 1 }),
    ),
    text,
  );
  try {
    return await job();
  } finally {
    b._busy = 0;
    b.replaceChildren(...was);
    b.removeAttribute("aria-disabled");
    b.style.minWidth = "";
    draw();
  }
}
const work = (text, job) => (e) => busy(e.currentTarget, text, job);

// ---- messages. Errors stay until they are closed.
// small: it goes sooner, and an error stays above it.
// In the dialog on top, or on the page.
const toastBox = () => $$("dialog[open] .toast").at(-1) || $("#toast");
// Everything outside an open dialog is out of reach, so each dialog has a place for them of its own. The
// places themselves never move: a screen reader would miss what is said in one that was just moved.
function toast(t, undo, err, small) {
  const box = toastBox(),
    t0 = performance.now(); // it can slide in under a finger
  let TS;
  const shut = () => {
      const had = e.contains(document.activeElement);
      e.classList.add("out");
      setTimeout(() => e.remove(), 260);
      if (had) {
        const m = $("main");
        m.tabIndex = -1;
        m.focus({ preventScroll: true });
      }
    },
    wait = () => {
      clearTimeout(TS);
      if (!err) TS = setTimeout(shut, undo ? 8000 : small ? 3000 : 6000);
    },
    e = h(
      "div",
      { class: undo ? "tst un" : "tst", role: err ? "alert" : null },
      err ? ic("warn") : null,
      h("span", { class: "brk" }, t),
      undo
        ? h(
            "button",
            { type: "button", onclick: () => performance.now() - t0 > 500 && (shut(), undo()) },
            "Undo",
          )
        : null,
      h("button", { type: "button", "aria-label": "Dismiss", onclick: shut }, ic("x")),
    );
  for (const o of $$(".tst")) if (!small || !o.matches("[role=alert],.un")) o.remove();
  box.append(e);
  e.onpointerenter = () => clearTimeout(TS);
  e.onpointerleave = wait;
  e.addEventListener("focusin", () => clearTimeout(TS));
  e.addEventListener("focusout", wait);
  wait();
}
// ---- dialogs. back: the key of what gets the focus afterwards, or a function that gives it. body(close, leave) gives what is in it. With `live` it is made again with every new answer.
// changed(): something in it would be lost. Then a tap beside it does nothing, and leave() and Escape ask, with
// the words that it gives or those for a form.
let DN = 0;
function sheet(title, text, body, back, live, closed, changed = () => 0) {
  let q;
  const box = h("div", {}),
    id = "dt" + ++DN,
    shut = () => d.close(),
    leave = () => {
      const c = changed();
      if (!c) return shut();
      // It closes by itself when it is saved.
      if ($$("form", d).some((f1) => f1._busy)) return;
      if (!q || !q.open)
        q = ask(
          ...(c.verb
            ? [c.title, c.text, c.verb, shut, "", 1, c.no]
            : [
                "Drop your changes?",
                "Nothing of it is saved yet.",
                "Drop them",
                shut,
                "",
                1,
                "Keep editing",
              ]),
        );
    },
    esc = (e) => {
      if ((e.key && e.key !== "Escape") || !changed()) return;
      e.preventDefault();
      leave();
    },
    fillIt = () => [text ? say(text) : null, body(shut, leave)].flat(9).filter(Boolean),
    d = h(
      "dialog",
      {
        "aria-labelledby": id,
        onkeydown: esc,
        oncancel: esc,
        onclose: () => {
          toastBox().append(...$(".toast", d).childNodes);
          setTimeout(() => d.open || d.remove(), 260);
          if (closed) closed();
          if (q && q.open) q.close();
          fo(typeof back === "function" ? back() : back);
        },
        onclick: (e) => {
          if (e.target === d && !changed()) shut();
        },
      },
      h("h2", { id, tabindex: -1 }, title),
      box,
      h("div", { class: "toast", role: "status" }),
    );
  box.append(...fillIt());
  if (live) d._live = () => (kids(box, fillIt()), marks());
  document.body.append(d);
  d.showModal();
  ($("input:not([type=file])", d) || $("h2", d)).focus();
  marks();
  return d;
}
const two = (a, b, x, cls) => h("div", { class: "g" }, btn(a, x, { cls }), b),
  submit = (t) => h("button", { class: "btn main" }, t);
// A question with one verb. `job` runs while the button works; the dialog closes unless it returns false.
// `erases`: it can do harm or can't be undone. The way out (`no`) is the filled button then, and has the focus.
const ask = (title, text, verb, job, back, erases, no = "Cancel") => {
  const d = sheet(
    title,
    text,
    (x) =>
      two(
        no,
        btn(verb, (e) => busy(e.currentTarget, "Working", async () => (await job()) !== false && x()), {
          cls: erases ? "" : "main",
        }),
        x,
        erases ? "main" : "",
      ),
    back,
  );
  if (erases) $(".g button", d).focus();
  return d;
};
const DOWN = "Websites won’t load at home for a short time while the blocker restarts.";

// Copies without the clipboard API, which browsers keep for https pages.
function copy(text) {
  const t = h("textarea", { class: "sr", "aria-hidden": "true" }, text),
    on = document.activeElement;
  ($("dialog[open]") || document.body).append(t);
  t.select();
  let ok = false;
  try {
    ok = document.execCommand("copy");
  } catch {}
  t.remove();
  if (on) on.focus({ preventScroll: true });
  return ok;
}

// ---- notices at the top of the page: at most one button each
const note = (id, isErr, i, t, b) =>
  h(
    "div",
    { class: "note all " + (isErr ? "bad" : "inf"), "data-id": "nt" + id, role: isErr ? "alert" : "status" },
    ic(i),
    h("span", { class: "nx" }, t),
    b,
  );
const until = () => clk(S._at + S.resumeIn * 1000),
  offText = () =>
    S.resumeIn
      ? [B("Blocking is off for every device"), ` until ${until()}. Then it starts again by itself.`]
      : [B("Blocking is off for every device"), " until you turn it on again (or the blocker restarts)."],
  resume = (k = "ps") =>
    btn(
      "Turn on",
      work("Turning on", () => act("/api/blocking/resume")),
      { k, i: "play" },
    );
const FIX = {
  dns_down: () => restart("idns_down"),
  profiles_incomplete: () => restart("iprofiles_incomplete"),
  bans_incomplete: () => restart("ibans_incomplete"),
  blocklist_on_flash: () => restart("iblocklist_on_flash"),
  rewrites_incomplete: (e) => see("blocking", { to: "rw" })(e),
  storage_unreadable: () =>
    ask(
      "Start with empty storage?",
      [
        B("Unplug the blocker for a few seconds first."),
        " Often everything is back then. If the storage still can’t be read after this restart, it is erased: your blocklist, own sites, pauses, redirects, profiles, device names and history are lost. Settings stay, and the blocklist loads again.",
        givesUp(),
      ],
      "Restart and erase",
      async () => {
        const r = await post("/api/storage/reset");
        if (r.ok && went(r.text)) return;
        await settle(r);
        // It works by now, so there is nothing left to ask.
        return /storage works/.test(r.text);
      },
      "istorage_unreadable",
      1,
    ),
  rules_off: work("Loading", () => act("/api/rules/load", {}, "Your own sites are active again")),
  blocklist_empty: work("Starting", async () => {
    await updateList();
    if (LW) toast(loadWords());
  }),
  crashed: () => support(),
  clock_zone: (e) => useMyZone(e.currentTarget),
  fs_low: (e) => see("blocking")(e),
  // Trying again there can drop rules that stay unreadable, so the card explains it before the click.
  rules_incomplete: (e) => see("blocking")(e),
  devices_incomplete: (e) => see("devices")(e),
  follow_stale: (e) => see("settings", { to: "fw" })(e),
  queries_dropped: (e) => see("devices", { sort: "q" })(e),
};
FIX.blocklist_stale = FIX.blocklist_empty;
// The clock is one of the things that a blocker which follows gets from the other.
const fixBtn = (c, t) => t && !(c === "clock_zone" && follows()) && sm(t, FIX[c], { k: "i" + c });
const now1 = () => ((rest = 0), refresh());
function notices() {
  if (st.lost)
    return note(
      "o",
      1,
      "warn",
      [
        B(`No connection to the blocker since ${clk(st.lost)}.`),
        " The numbers below are from then. Trying again by itself.",
      ],
      sm("Try now", work("Trying", now1), { k: "try" }),
    );
  if (st.old)
    return note(
      "v",
      0,
      "info",
      [
        B("The blocker has a new version."),
        " This page is still the old one. Save or drop your changes, then load it again.",
      ],
      sm("Load again", () => ((ED = {}), location.reload()), { k: "ol" }),
    );
  if (st.busy)
    return note(
      "b",
      0,
      "warn",
      [
        B("The blocker is short of memory."),
        " Lists and settings may be out of date. Trying again by itself.",
      ],
      sm("Try now", work("Trying", now1), { k: "try" }),
    );
  const home = st.v === "home",
    paused = !S.blocking && !home ? note("p", 0, "pause", offText(), resume("on")) : null,
    I = issues(),
    c = I[0];
  const issue = (k, more) => {
    const w = issWords(k);
    return note("i" + k, 0, "warn", [B(w[0]), " " + w[1], more], fixBtn(k, w[2]));
  };
  // Settings has its own list.
  if (!home) return [paused, st.v === "settings" ? null : I.filter((k) => FAIL.test(k)).map((k) => issue(k))];
  const more = I.length > 1 ? [" ", link(`${I.length - 1} more in Settings`, "settings")] : null;
  return [updateNote(), c && c !== "ota_rolled_back" ? issue(c, more) : null, pairNote(), setupNote()];
}

// ---- settings that are changed but not saved. Only what was changed here is ever sent, so a page that
// was open during a change made elsewhere can't undo it.
let ED = {};
const cur = (k) => (k in ED ? ED[k] : CF[k]);
function edit(k, v) {
  ED[k] = v;
  if (String(v) === String(CF[k])) delete ED[k];
  draw();
}
const dirty = () => Object.keys(ED).length > 0;
// The blocker restarts for these.
const RESTARTS = /^(hostname|ip_|up_|pad$|ad$|blk_ttl|ff_canary|icloud|priv_rev|cpu_mhz$)/;
function unsaved() {
  if (!dirty()) return null;
  return h(
    "div",
    { class: "ub", role: "region", "aria-label": "Unsaved changes", "data-id": "ub" },
    h("span", {}, "You have unsaved changes."),
    h(
      "span",
      { class: "b2" },
      sm(
        "Discard",
        () => {
          ED = {};
          REV++;
          st.ownTz = 0;
          draw();
        },
        { k: "dc", cls: "ub2" },
      ),
      sm("Save", (e) => saveEdits(e.currentTarget), { k: "sv", cls: "ub1" }),
    ),
  );
}
const form1 = (o) =>
  Object.fromEntries(Object.entries(o).map(([k, v]) => [k, typeof v === "boolean" ? (v ? "1" : "0") : v]));
function saveEdits(b) {
  const own = ["up_pri", "up_sec"].some((k) => cur(k) === "custom");
  if (own && !(cur("up_cip") && cur("up_cname"))) {
    toast("Your own DNS server needs an address and a name.", null, 1);
    return fo(cur("up_cip") ? "up_cname" : "up_cip");
  }
  if (!Object.keys(ED).some((k) => RESTARTS.test(k))) return busy(b, "Saving", saveNow);
  ask("Save and restart?", DOWN, "Save and restart", saveNow, "sv");
}
async function saveNow() {
  const data = ED,
    r = await post("/api/config", form1(data));
  if (r.status === 401) return signedOut();
  if (isBad(r)) return toast(plain(r.text), null, 1);
  ED = {};
  REV++;
  Object.assign(CF, data);
  if (!went(r.text)) {
    toast("Saved");
    await fresh("full", "conf", "hist");
  }
}
// "saved; restarting ..." starts the wait for the blocker.
function went(text) {
  if (!/restarting/.test(text)) return false;
  const to = /http:\/\/[a-z0-9.-]+[a-z0-9]/i.exec(text);
  restarted({ to: to && to[0], ip: /minutes|DHCP/.test(text), trial: /minutes/.test(text) });
  return true;
}
addEventListener("beforeunload", (e) => {
  if (dirty() || hold & 1) e.preventDefault();
});

// ---- choosing and sending a file
// o: {label, hint, accept, if check() can ask, out: the button that closes the sheet, and intro: its text,
// check(file) -> "", what is wrong with it or {ask, more: what stands below it, verb}, send(file, progress, stop) -> error or ""}
function drop(o) {
  const L = h("div", { class: "dz", "aria-live": "polite" }),
    pick = async (file) => {
      if (!file) return;
      const wrong = await o.check(file);
      if (!wrong) return send(file);
      if (!wrong.ask) return end(wrong, file.name);
      // The file is fine, but does something that has to be known before.
      L.replaceChildren(
        say(B(file.name), ". ", wrong.ask),
        ...wrong.more,
        two(
          "Cancel",
          btn(wrong.verb, () => send(file), { cls: "main" }),
          () => L.closest("dialog").close(),
        ),
      );
      // One way out is enough, and a small screen has no room for both texts.
      show(o.out, "none");
      show(o.intro, "none");
      $("button", L).focus();
    },
    show = (e, how) => e && (e.style.display = how),
    again = () => {
      show(o.intro, "");
      L.replaceChildren(zone());
      $("input", L).focus();
    },
    send = async (file) => {
      show(o.out, "");
      const bar = h("i"),
        pc = h("span", { class: "tn" }, "0%"),
        P = h(
          "div",
          {
            class: "pb",
            role: "progressbar",
            "aria-label": "Upload",
            "aria-valuemin": 0,
            "aria-valuemax": 100,
          },
          bar,
        ),
        stop = {},
        S1 = sm("Stop", () => stop.go());
      L.replaceChildren(h("div", { class: "sb" }, h("span", { class: "brk" }, file.name), pc), P, S1);
      S1.focus();
      const err = await o.send(
        file,
        (a, b) => {
          const v = Math.round((100 * a) / b);
          bar.style.transform = `translateX(${v - 100}%)`;
          pc.textContent = v < 100 ? v + "%" : "Checking";
          P.setAttribute("aria-valuenow", v);
          if (v === 100) S1.disabled = true;
        },
        stop,
      );
      end(err, file.name);
    },
    end = (err, name) => {
      const more = sm("Choose another", again);
      L.replaceChildren(
        h(
          "div",
          { class: "ck" },
          h("span", { class: "dot " + (err ? "s-in" : "s-g") }, ic(err ? "x" : "ok")),
          h("div", {}, err || o.done, h("div", { class: "sub brk" }, name)),
        ),
        more,
      );
      more.focus();
    },
    zone = () => {
      const z = h(
        "label",
        {
          class: "drop",
          ondragover: (e) => {
            e.preventDefault();
            z.classList.add("on");
          },
          ondragleave: () => z.classList.remove("on"),
          ondrop: (e) => {
            e.preventDefault();
            pick(e.dataTransfer.files[0]);
          },
        },
        h("span", { class: "dic" }, ic("up")),
        h("span", {}, o.label, h("span", { class: "sub" }, o.hint)),
        h("input", { type: "file", class: "sr", accept: o.accept, onchange: (e) => pick(e.target.files[0]) }),
      );
      return z;
    };
  L.append(zone());
  L._keep = 1;
  return L;
}
// One file as the form field "f". Nothing else is asked meanwhile.
async function upload(path, file, progress, stop) {
  const d = new FormData();
  d.append("f", file, file.name);
  hold |= 1;
  clearTimeout(timer);
  if (running) await running;
  try {
    return await post(path, d, progress, stop);
  } finally {
    hold &= ~1;
    schedule();
  }
}
