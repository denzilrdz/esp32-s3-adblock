// Blocking: the list, what was turned away, own sites, redirects.
const HINT = "A name or a pasted web address.",
  STARS = "A name, a pasted web address, or a pattern like ads*.example.com.",
  covers = (v) => ["Covers ", B(v), " and everything under it."];

// ---- own sites
const rule = (add, list, d, x) => act("/api/rules/" + (add ? "add" : "remove"), { list, d, ...x });
async function addSite(F, list) {
  const i = F.elements.nr,
    box = i.closest(".fld"),
    v = site(i.value) || starred(i.value),
    verb = list === "block" ? "blocked" : "allowed",
    put = async (n) => {
      if ((S.rules[list] || []).includes(n)) return bad(i, `${n} is already ${verb}.`);
      const r = await rule(1, list, n);
      if (!r.ok) return;
      // One name, one answer: the opposite rule would win or be left behind.
      const other = list === "block" ? "allow" : "block";
      if (
        (S.rules[other] || []).includes(n) ||
        (list === "block" && S.rules.allowUntil.some((x) => x.d === n))
      )
        await rule(0, other, n);
      i.value = "";
      if (r.bad) return;
      if (list === "allow")
        return msg(
          box,
          odd(r) ? "err" : "ok",
          odd(r) || `${n} is allowed now. If the site still fails, close and reopen the page.`,
        );
      if (n.includes("*")) return msg(box, "ok", n + " is added.");
      // A site above it that is always allowed, a redirect or a pause is stronger.
      const y = await get("/api/why?name=" + n).catch(() => null);
      if (!y) msg(box, "ok", n + " is added.");
      else if (y.outcome === "blocked") msg(box, "ok", n + " is blocked now.");
      else msg(box, "err", n + " is added, but not blocked now. ", because({ data: y, r: { n } }));
    };
  if (!v)
    return bad(
      i,
      i.value.includes("*")
        ? "That pattern can’t work. Use letters, digits, dots and *, with at least two letters or digits, like ads*.example.com."
        : plain("invalid domain"),
    );
  if (v.includes("*") && !(S.rules[list] || []).includes(v)) return askPattern(v, list, () => put(v));
  const w = v.replace(/^www\./, "");
  if (w === v || !site(w)) return put(v);
  sheet(
    (list === "block" ? "Block" : "Allow") + " the whole site?",
    "Most sites use more names than the one with www.",
    (x) =>
      [
        ["All of " + w, w, "main wd"],
        ["Only " + v, v, "wd"],
      ].map(([t, n, cls]) =>
        btn(
          h("span", { class: "brk" }, t),
          work("Saving", () => put(n).then(x)),
          { cls },
        ),
      ),
    "nr",
  );
}
// What a pattern would do is shown before it is saved, by the lookups the blocker remembers.
async function askPattern(p, list, job) {
  // The blocker looks for one piece, the one with the most letters: of two the first, as the last is often ".com".
  const len = (x) => x.replace(/[^a-z0-9]/g, "").length,
    part = p.split("*").sort((a, b) => len(b) - len(a))[0],
    names = (j) => [...new Set(j.records.map((r) => r.name))];
  let text = "The latest lookups can’t be read now, so it isn’t known what this fits.",
    short = len(part) < 4,
    wide = short && /^\*.*\*$/.test(p);
  if (/^\*\.[^.*]+$/.test(p)) short = 1; // a whole ending, as *.info
  try {
    const all = await get("/api/log?limit=100"),
      few = names(all),
      hit = new Set(few.filter((x) => starFits(p, x)));
    if (few.length > 19) {
      const n = hit.size;
      short = 0;
      if (n * 10 >= few.length) wide = `${f(n)} of the latest ${f(few.length)} names`;
    }
    if (all.level === "off" || !all.available)
      text = "Lookups aren’t remembered here, so it isn’t known what this fits.";
    else {
      // Some hundred that only have the piece may come before one that fits.
      let j = { more: 1 };
      for (let i = 0; i < 8 && j.more && hit.size < 6; i++) {
        const q = new URLSearchParams({ limit: 100, q: part });
        if (i) q.set("before", j.records[j.records.length - 1].seq);
        try {
          j = await get("/api/log?" + q);
        } catch (e) {
          if (e.status === 401 || !hit.size) throw e;
          break; // what was found before still counts
        }
        for (const n of names(j)) if (starFits(p, n)) hit.add(n);
      }
      const some = [...hit];
      text = some.length
        ? [
            `Fits ${j.more ? "at least " : ""}${many(some.length, "name", "names")} that your devices asked for: `,
            B(some.slice(0, 5).join(", ")),
            some.length > 5 ? ` and ${f(some.length - 5)} more.` : ".",
          ]
        : j.more
          ? "None of the latest lookups fits it."
          : "None of the lookups remembered here fits it.";
    }
  } catch (e) {
    if (e.status === 401) return signedOut();
  }
  if (st.v !== "blocking") return; // gone on to another page meanwhile
  wide = wide || !!short;
  const block = list === "block";
  ask(
    `${block ? "Block" : "Allow"} everything that fits ${p}?`,
    [
      text,
      wide &&
        ` ${
          wide === true ? "Such a short part is in many names" : `That is a lot: ${wide}`
        }, so ${block ? "sites may stop working" : "ads and trackers may come back"}.`,
      block ? " What you allow stays allowed." : "",
    ],
    block ? "Block" : "Allow",
    job,
    "nr",
    !!wide,
  );
}
// A row that goes takes the focus with it: on to its neighbour, or to `back` after the last one.
const dropRow = (back, job) => async (e) => {
  const li = e.currentTarget.closest("li"),
    n = li.nextElementSibling || li.previousElementSibling,
    b = n && $("button", n);
  await busy(e.currentTarget, "", job);
  if (document.activeElement === document.body) fo(b && b.dataset.k) || fo(back);
};
const removeSite = (n, list, left) =>
  dropRow("nr", async () => {
    const r = await rule(0, list, n);
    if (r.ok && !r.bad)
      toast(`Removed ${n}.`, () => rule(1, list, n, left ? { s: Math.max(60, Math.min(86400, left)) } : {}));
  });
// Problems with the stored lists. What a button gives up is said before the click.
function ruleNotes() {
  const p = S.rulesState,
    again = (k, d) =>
      sm(
        "Try again",
        work("Loading", async () => {
          const r = await act("/api/rules/load", d);
          if (r.ok && !r.bad)
            toast(
              /removed/.test(r.text) ? "Loaded again. What couldn’t be read is removed." : "Loaded again",
            );
        }),
        { k },
      ),
    box = (k, t, b) => note("r" + k, 0, "warn", t, b),
    part = "couldn’t be read completely. Only the ones shown here apply.";
  if (noStore()) return null; // said at the top of the page
  if (p.skipped)
    return box(
      0,
      [B("Your own sites are switched off after a failed start."), " They are still stored."],
      again("rl0"),
    );
  return [
    p.blockIncomplete ? box(1, [B("Your blocked sites"), " " + part], again("rl1")) : null,
    p.allowIncomplete || p.timedIncomplete || p.stale
      ? box(
          2,
          [
            p.allowIncomplete ? [B("Your allowed sites"), ` ${part} `] : null,
            p.timedIncomplete
              ? [
                  B("Some sites allowed for a while couldn’t be read."),
                  " Try again reads them once more, and removes what still can’t be read. ",
                ]
              : null,
            p.stale
              ? [
                  B("Your last change is saved but doesn’t apply yet:"),
                  " the blocker is out of memory. It keeps trying.",
                ]
              : null,
          ],
          again("rl2", p.timedIncomplete ? { timed: 1 } : {}),
        )
      : null,
  ];
}
function rulesCard() {
  const R = S.rules,
    p = S.rulesState,
    // What can't be read completely can't be changed either. The notes say so.
    fixed = { block: p.blockIncomplete || follows(), allow: p.allowIncomplete || follows() },
    gaps = p.skipped || p.timedIncomplete || p.blockIncomplete || p.allowIncomplete,
    all = [
      ...R.allowUntil.map((x) => [
        x.d,
        "allow",
        x.wait ? "Allowed for a while, waiting for the clock" : `Allowed until ${clk(S._at + x.s * 1000)}`,
        x.s,
      ]),
      ...R.block.map((d) => [d, "block", d.includes("*") ? "Everything that fits is blocked" : "Blocked"]),
      ...R.allow.map((d) => [d, "allow", d.includes("*") ? "Everything that fits is allowed" : "Allowed"]),
    ],
    q = st.rq || "",
    hit = all.filter(([d]) => d.includes(q)),
    cut = st.all || hit.length <= 50 ? hit : hit.slice(0, 50);
  return card(
    "x7",
    h("span", { id: "rules" }),
    head("Allowed and blocked sites"),
    ruleNotes(),
    copied(),
    all.length > 12 || q || inUse("rq")
      ? fld({
          id: "rq",
          label: "Find a site",
          type: "search",
          ph: "Part of a name",
          icon: "search",
          clear: 1,
          val: q,
          oninput: (e) => go("rq", e.target.value.trim().toLowerCase()),
        })
      : null,
    all.length
      ? h(
          "ul",
          { class: "set top0" },
          cut.map(([d, k, t, left]) =>
            h(
              "li",
              { "data-id": "r" + k + (left != null) + d },
              h(
                "span",
                { class: "dot " + (k === "block" ? "s-or" : "s-ye") },
                ic(k === "block" ? "blocking" : "ok"),
              ),
              h("div", { class: "l brk gr" }, d, h("span", {}, t)),
              (left == null ? fixed[k] : p.timedIncomplete)
                ? null
                : rnd("x", "Remove " + d, removeSite(d, k, left), "x" + k + d),
            ),
          ),
        )
      : gaps
        ? null
        : say("None yet.", follows() ? "" : " Allow a site that the blocklist breaks, or block one more."),
    q && !hit.length ? sub("No site fits.") : null,
    cut.length < hit.length ? acts(sm(`Show all ${f(hit.length)}`, () => go("all", 1), { k: "ra" })) : null,
    fixed.block && fixed.allow
      ? null
      : h(
          "form",
          {
            class: "inp",
            novalidate: true,
            onsubmit: async (e) => {
              e.preventDefault();
              const b = e.submitter || $("button.main", e.currentTarget),
                F = e.currentTarget;
              // "Block" and "Allow" are one question: the second click waits for the first.
              if (F._busy) return;
              F._busy = 1;
              try {
                await (site(F.elements.nr.value) || starred(F.elements.nr.value)
                  ? busy(b, "", () => addSite(F, b.value))
                  : addSite(F, b.value));
              } finally {
                F._busy = 0;
              }
            },
          },
          fld({
            id: "nr",
            label: "Add a site",
            ph: "shop.example",
            clear: 1,
            hint: STARS,
            max: 2000,
            oninput: (e) => {
              const v = site(e.target.value),
                p = v ? "" : starred(e.target.value);
              msg(
                e.target.closest(".fld"),
                "",
                ...(v
                  ? covers(v)
                  : p
                    ? ["Every name that fits ", B(p), ". A * stands for anything."]
                    : [STARS]),
              );
            },
          }),
          h(
            "div",
            { class: "b2" },
            h("button", { class: "btn main", value: "block", disabled: !!fixed.block }, "Block"),
            h("button", { class: "btn", value: "allow", disabled: !!fixed.allow }, "Allow"),
          ),
        ),
  );
}

// ---- redirects (the firmware calls them rewrites)
const FOR = [
  [0, "Always"],
  [15, "For 15 minutes"],
  [30, "For 30 minutes"],
  [60, "For 1 hour"],
  [120, "For 2 hours"],
  [240, "For 4 hours"],
  [480, "For 8 hours"],
  [720, "For 12 hours"],
  [1440, "For 24 hours"],
];
const lasts = (r) => (r.wait ? "waiting for the clock" : r.s ? "until " + clk(S._at + r.s * 1000) : "always");
// The name part may start with *. here: that covers everything under it, but not the name itself.
const rname = (v) => {
  v = v.trim();
  if (/\s/.test(v)) return "";
  const star = v.startsWith("*."),
    n = site(v, !star);
  return n && (star ? "*." : "") + n;
};
function redirect(r, k) {
  // A timed one stays timed, rounded up to the next choice; it never turns into "Always" by itself.
  const left = r && (r.s || (r.wait && 3600));
  let sure = "",
    m = left ? (FOR.find(([v]) => v * 60 >= left) || FOR[8])[0] : follows() ? 60 : 0;
  sheet(
    r ? "Change this redirect" : "Add a redirect",
    r ? null : "Give something at home a short name, or send a name somewhere else.",
    (x) =>
      form(
        async (el, b) => {
          const d = rname(el.rd.value),
            t = el.rt.value.trim();
          if (!d) return bad(el.rd, "Try something like nas.home, or *.example.com for everything under it.");
          if (!t) return bad(el.rt, "Enter where this name should lead.");
          const kind = /^[\d.]+$/.test(t) ? "ipv4" : t.includes(":") ? "ipv6" : "alias",
            always = S.rewrites.items.some((i) => i.d === d && i.k === kind && !i.s && !i.wait);
          if (m && always && !(r && r.d === d) && sure !== d) {
            sure = d;
            return bad(el.rd, `${d} is there for good already. Save again to replace it with this one.`);
          }
          const res = await busy(b, "Saving", async () => {
            const a = await post("/api/rewrites/add", { d, t, m });
            // A new name or target is a new redirect: the old one goes once the new one is stored.
            if (
              a.ok &&
              r &&
              (r.d !== d || (r.t !== t && S.rewrites.items.some((i) => i.d === r.d && i.t === r.t)))
            )
              await post("/api/rewrites/remove", { d: r.d, t: r.t });
            return a;
          });
          if (res.status === 401) return signedOut();
          if (!res.ok) return bad(/answer|alias|duration/.test(res.text) ? el.rt : el.rd, plain(res.text));
          if (isBad(res)) toast(plain(res.text), null, 1);
          else if (/replaces/.test(res.text)) toast(plain(res.text));
          else toast(`${d} leads to ${t}.`);
          x();
          fresh("full");
        },
        fld({ id: "rd", label: "Name", ph: "nas.home", val: r && r.d, max: 260, clear: 1 }),
        fld({
          id: "rt",
          label: "Leads to",
          ph: "192.168.1.20",
          val: r && r.t,
          max: 260,
          clear: 1,
          hint: "An address, or another name.",
        }),
        h(
          "div",
          { class: "fr" },
          h("span", { class: "lab" }, "How long"),
          sel("How long", follows() ? FOR.slice(1) : FOR, m, (v) => (m = +v), "rm"),
        ),
        two("Cancel", submit("Save"), x),
      ),
    k,
  );
}
const dropRedirect = (r) =>
  dropRow("ar", async () => {
    const x = await act("/api/rewrites/remove", { d: r.d, t: r.t });
    if (x.ok && !x.bad)
      toast(`Removed ${r.d}.`, () =>
        act("/api/rewrites/add", {
          d: r.d,
          t: r.t,
          m: r.s ? Math.max(1, Math.min(1440, Math.round(r.s / 60))) : r.wait ? 60 : 0,
        }),
      );
  });
const mendRedirects = () =>
  ask(
    "Keep what can be read?",
    "The blocker reads the stored redirects once more. What still can’t be read is removed for good; a backup file can bring back those that last always." +
      givesUp(),
    "Keep the rest",
    async () => {
      const r = await act("/api/rewrites/reset");
      if (r.ok && !r.bad) toast(plain(r.text));
      return r.ok || r.status === 409; // 409: nothing is missing any more
    },
    "re0",
  );
function redirectsCard() {
  // Their stored file can't be read: the blocker then refuses changes until the user gives it up.
  const w = S.rewrites || { items: [], max: 0 },
    lost = w.incomplete && !noStore();
  return card(
    "x7",
    head("Redirects"),
    say(
      "Short names for things at home. Experts call them DNS rewrites.",
      w.max ? ` ${w.items.length} of ${w.max} in use.` : "",
    ),
    copied(),
    lost
      ? h(
          "div",
          { class: "note bad", role: "alert", tabindex: -1, "data-k": "rw" },
          ic("warn"),
          h(
            "span",
            { class: "nx" },
            B("Some of your redirects couldn’t be read."),
            " Nothing can be added or removed now.",
          ),
          follows() ? null : sm("Keep what can be read", mendRedirects, { k: "re0" }),
        )
      : null,
    w.items.length
      ? h(
          "ul",
          { class: "set" },
          w.items.map((r) =>
            row(
              r.d,
              `${r.t}, ${lasts(r)}`,
              lost || (follows() && !r.s && !r.wait)
                ? null
                : h(
                    "div",
                    { class: "b2" },
                    sm("Edit", () => redirect(r, "e" + r.d + r.t), { k: "e" + r.d + r.t, l: "Edit " + r.d }),
                    rnd("x", "Remove " + r.d, dropRedirect(r), "q" + r.d + r.t),
                  ),
              "q" + r.d + "|" + r.t,
            ),
          ),
        )
      : null,
    lost ? null : acts(btn("Add a redirect", () => redirect(null, "ar"), { k: "ar" })),
    h(
      "details",
      {},
      h("summary", {}, "How redirects work"),
      h(
        "ul",
        {},
        [
          "*.example.com covers every name under example.com, but not example.com itself. An exact name wins.",
          "With an address like 192.168.1.20, lookups for the newer kind of address (IPv6) stay empty, and the other way round. A name can have one of each.",
          "Redirects win over your blocklist and your own sites, also while blocking is off. Paused devices get no answers at all.",
          "They stay after a restart. One that ends by itself then waits until the clock is set.",
          "A device may keep an older answer for a few minutes.",
        ].map((t) => h("li", {}, t)),
      ),
    ),
  );
}

// ---- keeping the list up to date
// The project's lists, mildest first. Their files keep these names for good.
const LISTS = [
  [
    "light",
    "Light",
    "blocklist.bin",
    "Blocks ads, trackers and known bad sites. Almost never gets in the way.",
  ],
  [
    "balanced",
    "Balanced",
    "blocklist-balanced.bin",
    "Blocks more trackers and fake shops too. Now and then a link or a site may not open.",
  ],
  [
    "strong",
    "Strong",
    "blocklist-strong.bin",
    "Blocks the most, including many scam and malware sites. Some links in newsletters, sites, parts of apps or a shop’s checkout may stop working. You can allow a site at any time. If a checkout hangs, allow forter.com, signifyd.com, riskified.com or js.datadome.co.",
  ],
];
const urlOf = (l) => S.updateUrl + l[2],
  listName = (u) => (LISTS.find((l) => urlOf(l) === u) || [])[1];
let LW = 0; // {at, u: address, n: name if it was chosen}: a download asked for here, until its result is known
// The list that is active, if it isn't the one that is set. "" also if it isn't known.
const active = (b) => (b.entries && b.from && b.from !== b.url ? listName(b.from) || "the old list" : ""),
  goesOn = (b) => (b.entries ? ` Blocking goes on with ${active(b) || "the old list"}.` : "");
function loadWords() {
  const t = DL && Date.now() - DL,
    b = S.blocklist;
  return (
    (t > 36e4
      ? "The blocker hasn’t been able to start or finish the download. It will do so when it can."
      : t > 12e4
        ? "Still loading. You can leave this page."
        : `Loading ${listName(b.url) || "the list"}. This can take a minute or two.`) + goesOn(b)
  );
}
// The address is saved before the download, so what blocks is the list in `from` ("" = not known).
function failWords(b) {
  const other = b.from !== b.url,
    n = other && listName(b.url),
    why = listWords(b.lastResult);
  return (
    (!n
      ? why
      : /^not enough/.test(b.lastResult)
        ? `There isn’t enough storage for ${n}.`
        : `${n} couldn’t be loaded. ${why}`) +
    (b.entries ? ` ${(other && listName(b.from)) || "The old list"} is still active.` : "")
  );
}
// `asked`: when the request for these statistics went out. Only the `full` ones have the address that is set,
// and it may be another browser's choice by now, so no list is named without them.
function watchList(asked, full) {
  const b = S.blocklist,
    w = LW;
  const news = !DL !== !b.downloading;
  DL = b.downloading ? DL || Date.now() : 0;
  if (!full) {
    if (news || (w && !DL && asked >= w.at)) LAST.full = 0;
    return;
  }
  if (!w || DL || asked < w.at) return;
  LW = 0;
  if (b.source === "uploaded") return toast("An uploaded list is in use now.");
  if (!b.lastOk) return toast(failWords(b) + " The blocker keeps trying.", null, 1);
  const n = listName(b.from),
    names = f(b.entries) + " names.";
  toast(
    b.from !== w.u
      ? // Someone chose another one meanwhile, or it isn't known.
        n
        ? `The blocker now uses ${n}.`
        : "The blocker uses a list with " + names
      : w.n
        ? `${w.n} is active: ${names}`
        : b.lastResult.startsWith("unchanged")
          ? "The blocklist is already the newest one."
          : "The blocklist is up to date: " + names,
  );
}
const ownFile = () => S.blocklist.source === "uploaded";
// Runs `job`, which loads a list from the web. Asks first if that replaces an uploaded file, also one that
// was uploaded in another browser a moment ago.
async function overOwn(job, back) {
  if (!(await sure("live"))) return;
  if (!ownFile()) return job();
  ask(
    "Replace your own file?",
    "The blocker then uses the list from the web. To go back to your file, upload it again.",
    "Replace my file",
    async () => !((await job()) || {}).bad,
    back,
  );
}
const loadList = () => post("/api/blocklist/update");
// Changes to the list at this address (and to the time in `more`). Always sent, also if this page knows no
// other address: another browser may have set one. The blocker loads it only if that changed something, so
// otherwise it is asked to.
async function setList(u, n, more) {
  let r = await post("/api/blocklist/settings", { u: u === urlOf(LISTS[0]) ? "" : u, ...more });
  if (!isBad(r)) {
    // Also if that can't be read now: asking twice does no harm, not asking would look like success.
    if (!(await fresh("live")) || !S.blocklist.downloading) r = await loadList();
    if (!isBad(r)) LW = { at: Date.now(), u: u || urlOf(LISTS[0]), n };
  }
  return r;
}
const useList = async (u, n) => settle(await setList(u, n)),
  updateList = (back) =>
    overOwn(async () => {
      const r = await loadList();
      if (!isBad(r)) LW = { at: Date.now(), u: S.blocklist.url };
      return settle(r);
    }, back);
let LJ; // which lists there are and how many names they have (0 = not known); null = being asked
async function askLists() {
  LJ = null;
  await fresh("full"); // what is set now, perhaps in another browser
  if (st.ph !== "in") return;
  let there = { light: 0, balanced: 0, strong: 0 };
  try {
    const r = await fetch(S.updateUrl + "lists.json", { signal: AbortSignal.timeout(8000) });
    // Without this file the stricter lists aren't published either.
    if (r.status === 404) there = { light: 0 };
    else if (r.ok) {
      const j = await r.json(),
        got = {};
      if (j.schema === 1)
        for (const x of j.lists) if (Object.hasOwn(there, x.id)) got[x.id] = x.count > 0 ? +x.count : 0;
      if (Object.keys(got).length) there = got;
    }
  } catch {}
  LJ = there;
  draw();
}
function pickList(k) {
  let id;
  askLists();
  sheet(
    "Choose a blocklist",
    "The big messaging, shopping and payment sites stay off all of them.",
    (x) => {
      if (!LJ) return [sub("Looking at the lists…"), btn("Cancel", x, { cls: "wd" })];
      const b = S.blocklist,
        own = ownFile(),
        offer = LISTS.filter((l) => l[0] in LJ),
        l = offer.find((l) => (id ? l[0] === id : urlOf(l) === b.url)) || offer[0],
        u = urlOf(l),
        used = b.url === u && b.from === u;
      return [
        seg(
          "Blocklist",
          offer,
          l[0],
          (v) => {
            id = v;
            draw();
          },
          "pl",
        ),
        h("p", { class: "gap" }, l[3]),
        LJ[l[0]] ? sub(f(LJ[l[0]]) + " names") : null,
        own
          ? h("p", { class: "gap" }, "This replaces your own file. To go back to it, upload it again.")
          : b.url && !listName(b.url)
            ? h(
                "p",
                { class: "gap brk" },
                `This replaces the list from ${b.url}. To go back to it, enter that address under “Change”.`,
              )
            : null,
        two(
          "Cancel",
          h(
            "button",
            {
              type: "button",
              class: "btn main",
              disabled: used,
              "data-k": "plu",
              onclick: work("Starting", async () => {
                // Uploaded meanwhile: the dialog says so now, and its button too.
                if (!(await sure("live")) || (ownFile() && !own)) return;
                const r = await useList(u, l[1]);
                if (r.ok && !r.bad) x();
              }),
            },
            used ? "In use" : own ? "Replace my file" : "Use " + l[1],
          ),
          x,
        ),
      ];
    },
    k,
    1,
  );
}
const hostOf = (u) => {
  try {
    return new URL(u).hostname;
  } catch {
    return u;
  }
};
async function listSource(k) {
  await fresh("full");
  if (st.ph !== "in") return;
  const was = S.blocklist,
    timeOnly = noStore();
  sheet(
    timeOnly ? "Daily list update" : "Where the list comes from",
    timeOnly
      ? "Where the list comes from can’t be changed until the storage works again."
      : "Only lists made for this blocker work. If a download fails, the current list stays.",
    (x) =>
      form(
        async (el, b) => {
          const o = {},
            u = timeOnly ? was.url || "" : el.bu.value.trim(),
            t = el.bt.value;
          if (!/^\d\d:\d\d$/.test(t)) return bad(el.bt, "Enter a time, like 02:00.");
          if (u !== (was.url || "")) o.u = u;
          if (t !== was.time) o.t = t;
          if (!Object.keys(o).length) return x();
          const save = async () => {
            const r = await ("u" in o ? setList(u, "", o.t && { t }) : post("/api/blocklist/settings", o));
            if (r.status === 401) return signedOut();
            if (!r.ok) return bad(/time/i.test(r.text) || timeOnly ? el.bt : el.bu, plain(r.text));
            if (isBad(r)) toast(plain(r.text), null, 1);
            else if (!("u" in o)) toast("Saved");
            x();
            fresh("full");
          };
          return busy(b, "Saving", () => ("u" in o ? overOwn(save) : save()));
        },
        timeOnly
          ? null
          : fld({
              id: "bu",
              label: "Address of the list",
              type: "url",
              val: S.blocklist.url,
              max: 300,
              clear: 1,
            }),
        fld({
          id: "bt",
          label: "Every day at",
          type: "time",
          val: S.blocklist.time,
          hint: "By the blocker’s clock, up to 10 minutes later.",
        }),
        two("Cancel", submit("Save"), x),
      ),
    k,
  );
}
// The blocker refuses every change of what is in its storage. The time is a setting.
const lockedCard = () =>
  card(
    "all",
    head("Waiting for the storage"),
    say(
      "Your blocklist, your own sites and your redirects can’t be read or changed until the storage works again.",
    ),
    h(
      "ul",
      { class: "set" },
      row(
        "Daily list update",
        S.blocklist.time ? `Every day at ${ti(S.blocklist.time)}` : "",
        follows()
          ? null
          : sm(
              "Change",
              work("Opening", () => listSource("ls")),
              { k: "ls", l: "Change when the list is updated" },
            ),
      ),
    ),
  );
function updatesCard() {
  const b = S.blocklist,
    err = listWords(b.lastResult),
    tried = when(b.lastAttempt),
    none1 = !tried,
    // The chosen list didn't arrive, and this one goes on.
    act = active(b),
    old = err && act;
  return card(
    "x7",
    head("List updates"),
    h(
      "ul",
      { class: "set top0" },
      row(
        "Blocklist",
        b.source === "uploaded" ? "Your own file" : listName(b.url) || "From another address",
        follows() ? null : sm("Choose", () => pickList("pk"), { k: "pk", l: "Choose a blocklist" }),
      ),
      row(
        "Newest version",
        b.downloading
          ? loadWords()
          : none1
            ? "Not asked yet since the clock was set."
            : !err && !b.entries
              ? "No blocklist is loaded."
              : (err
                  ? failWords(b) + " Tried "
                  : b.lastResult.startsWith("unchanged")
                    ? "Nothing new "
                    : "Updated ") +
                tried +
                "." +
                (act && !err ? ` ${sentence(act + " is still active")}` : ""),
        b.downloading
          ? null
          : sm(
              old ? "Try again" : "Update now",
              work("Starting", () => updateList("un")),
              { k: "un" },
            ),
      ),
      old && !follows()
        ? row(
            "Keep the old one",
            "Stops trying to load the new list",
            sm(
              "Back to " + old,
              work("Starting", () => overOwn(() => useList(b.from, listName(b.from)), "bk")),
              { k: "bk" },
            ),
          )
        : null,
      row(
        "From the web",
        b.source === "uploaded"
          ? "Off while your own file is in use. “Update now” goes back to the web."
          : (b.url ? hostOf(b.url) : "No address set") + (b.time ? `, every day at ${ti(b.time)}` : ""),
        follows()
          ? null
          : sm(
              "Change",
              work("Opening", () => listSource("ls")),
              { k: "ls", l: "Change where the list comes from" },
            ),
      ),
    ),
    copied(),
    fill(),
    h(
      "div",
      { class: "gap" },
      drop({
        label: "Use your own list",
        hint: "A blocklist.bin file. Choose it, or drop it here.",
        accept: ".bin",
        done: "The list is in use",
        check: (file) => (file.size < 16 ? "This file is empty." : ""),
        send: async (file, progress, stop) => {
          const r = await upload("/api/blocklist/upload", file, progress, stop);
          if (r.status === 401) return (signedOut(), " ");
          if (r.text === "stopped") return "Stopped. The current list stays active.";
          if (r.ok) fresh("full", "health");
          if (!isBad(r)) return "";
          return /^updated/.test(r.text)
            ? "The list is in use, but couldn’t be stored. A restart may replace it."
            : /^(invalid|not enough|filesystem|install|network|http|no url)/.test(r.text)
              ? listWords(r.text) + " The current list stays active."
              : plain(r.text);
        },
      }),
    ),
  );
}
function topCard() {
  const t = HI && HI.today;
  if (!t || !t.names || !t.top.length) return null;
  const N = t.top,
    day = sinceWords(),
    mx = N[0].n;
  return card(
    "x5 tall",
    head(day === "today" ? "Turned away most today" : "Turned away most"),

    say(
      B(N[0].d),
      " was asked for most",
      N[0].ip ? [", mainly by ", label(N[0].ip)] : null,
      day === "today" ? "." : `, counted ${day}.`,
    ),
    h(
      "ul",
      // Spread over the height of the card, but never far apart.
      { class: "tops", style: `max-height:${Math.min(10, N.length) * 76}px` },
      N.slice(0, 10).map((x) =>
        h(
          "li",
          { "data-id": "t" + x.d },
          h("div", { class: "sb" }, h("span", { class: "brk" }, x.d), h("span", { class: "tn" }, f(x.n))),
          h(
            "div",
            { class: "hb", "aria-hidden": "true" },
            h("i", { class: "s-or", style: `transform:translateX(-${100 - (x.n / mx) * 100}%)` }),
          ),
        ),
      ),
    ),
  );
}
const blocking = () => {
  const t = topCard();
  return [
    h(
      "div",
      { class: "pg" },
      h("div", {}, h("h1", {}, "Blocking"), h("p", {}, "What gets no answer at home")),
    ),
    noStore() ? lockedCard() : [listCard("x5"), updatesCard()],
    t,
    noStore()
      ? null
      : [rulesCard(), redirectsCard()].map((c) => {
          if (!t) c.className = "card x6";
          return c;
        }),
  ];
};
