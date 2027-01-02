// Activity: the lookups, and why one was answered the way it was.
let WY = null; // the open row's answer: {id, r, data | err, did: what was done here, undo, note}
// Lines that match "Let through" are picked here, the blocker filters the rest.
const shown = () => group(LG.rows).filter((g) => st.flt !== "ok" || !"bpfcq".includes(g.o));
// A name breaks at its dots; the part people recognise stands out. Names like shop.co.uk have three.
function nm(n) {
  const p = n.split("."),
    c = p.length > 2 && p[p.length - 1].length === 2 && p[p.length - 2].length < 4 ? 3 : 2,
    u = p.slice(0, -c);
  return h(
    "span",
    { class: "n brk" },
    u.length
      ? h(
          "span",
          {},
          u.map((q) => [q + ".", h("wbr")]),
        )
      : null,
    h("b", {}, p.slice(-c).join(".") || "."),
  );
}
const ago = (t) =>
  (new Date(t).toDateString() === new Date().toDateString() ? "" : df.format(t) + ", ") + clk(t);
function logRow(r, home) {
  const [c, i, l] = OUT[r.o],
    open = st.open === r.id && !home,
    inline = !home && !wide(),
    who = r.ip ? label(r.ip) : "";
  return h(
    "button",
    {
      type: "button",
      class: "lg",
      "data-k": "o" + r.id,
      "aria-expanded": home ? null : String(open),
      onclick: (e) => {
        if (!home) return openRow(open ? "" : r.id, r);
        WY = { id: r.id, r };
        see("activity", { open: r.id, flt: "b" })(e);
        askWhy(WY);
      },
    },
    h("span", { class: "dot " + c }, ic(i)),
    h(
      "span",
      {},
      nm(r.n),
      h(
        "span",
        { class: "sub brk" },
        [inline && l, who, r.x > 1 && (inline ? r.x + "×" : r.x + " times")].filter(Boolean).join(", "),
      ),
    ),
    h("span", { class: "e tn" }, home || inline ? null : [l, h("br")], h("span", { class: "sub" }, clk(r.t))),
  );
}
function openRow(id, r) {
  st.open = id;
  WY = id ? { id, r } : null;
  draw();
  if (!id) return;
  askWhy(WY);
  // Beside the list it isn't the next thing after the row, so the focus goes there.
  const t = wide() && $(".why h2");
  if (t) t.focus({ preventScroll: true });
}
async function askWhy(w) {
  try {
    const q = new URLSearchParams({ name: w.r.n });
    if (w.r.ip) q.set("client", w.r.ip);
    w.data = await get("/api/why?" + q);
    w.err = "";
  } catch (e) {
    if (e.status === 401) return signedOut();
    w.err = plain(e.status ? e.message : "");
  }
  if (WY === w) draw();
}
const KNOWN = "Only allow it if you know this name, such as your own server.";
// What decides about this name now, in words, by the layer that /api/why names.
function because({ data: y, r }) {
  const rule = B(y.rule || r.n),
    covers =
      !y.rule || y.rule === r.n
        ? ""
        : y.rule.includes("*")
          ? ", and this name fits"
          : ", which covers every name under it",
    own = "The blocker answers this name itself.";
  if (noStore() && (y.rulesOff || y.by === "none"))
    return "Nothing is blocked right now, because the blocker can’t read its storage.";
  if (y.rulesOff)
    return "Your own sites are switched off after a failed start, so only the blocklist decides.";
  const who = B(y.profile),
    // Not another word about a name that isn't blocked: a limit may be missing.
    less = [
      y.profilesIncomplete &&
        " Limits of this device may be missing, because the saved profiles can’t be read.",
      y.bansIncomplete &&
        " A pause may be missing or on the wrong device, because the saved pauses can’t be read.",
    ];
  // A name can lead to another one, or to an address: that is what decides then.
  const to = B(y.leadsTo),
    leads =
      y.leadsTo &&
      {
        blocklist: "which is on your blocklist.",
        block: ["and you block ", rule, "."],
        profile_block: ["and the profile ", who, " blocks ", rule, "."],
        service: ["and that belongs to ", B(y.service), ", blocked for ", who, "."],
      }[y.by];
  if (leads) return ["This name only leads to ", to, ", ", leads, less];
  const t = {
    rebind: [
      "This name points to ",
      to,
      " in your home network. Websites can use that to reach your devices, so the blocker refuses it. ",
      KNOWN,
    ],
    no_address: ["Your DNS provider gave no real address (", to, "). It may block this name itself."],
    none:
      y.noAnswer && /[bq]/.test(r.o)
        ? "Nothing blocks the name itself, but the blocker can’t say right now where it leads."
        : r.o === "m"
          ? "Asked for a moment ago, so the blocker still knew the answer."
          : "Not on any list, so the blocker looked it up.",
    own,
    local: own,
    private: ["A name for use at home. ", own],
    ban: [B(label(r.ip)), " is paused, so it gets no answers."],
    rewrite: ["You redirect ", rule, "."],
    device_pause: [
      "Ad blocking is paused for this device, from the help page, for ",
      many(Math.max(1, Math.ceil(y.secondsLeft / 60)), "more minute", "more minutes"),
      y.next && /^block/.test(y.next.outcome) ? ". After that this name is blocked again." : ".",
    ],
    paused: "Blocking is off right now, so every name gets an answer.",
    allow: ["You always allow ", rule, covers, "."],
    allow_until: [
      "You allow ",
      rule,
      covers,
      y.secondsLeft ? ` until ${clk(Date.now() + y.secondsLeft * 1000)}.` : ".",
    ],
    block: ["You block ", rule, covers, "."],
    blocklist: covers
      ? ["Your blocklist has ", rule, covers, "."]
      : ["This name is ", B("on your blocklist"), "."],
    bedtime: ["Bedtime of ", who, `${til(y)}.`],
    profile_pause: ["The internet of ", who, ` is paused${til(y)}${thenBed(y)}.`],
    profile_allow: ["The profile ", who, " allows ", rule, covers, "."],
    profile_block: ["The profile ", who, " blocks ", rule, covers, "."],
    service: ["Blocked for ", who, ": ", B(y.service), "."],
    safe_search:
      y.outcome === "rewritten"
        ? [who, " gets it with safe search."]
        : ["It has no safe search, so it is blocked for ", who, "."],
    private_relay: ["Apple’s Private Relay is off for ", who, ", because lookups would get past the limits."],
  }[y.by];
  return t && [t, less];
}
// The blocker knew then where the name leads, but not now: only the line can say it, and nothing about now.
const ledTo = ({ data: y, r }) =>
  y.noAnswer && y.by === "none" && r.leads
    ? r.by === "rebind"
      ? ["It pointed to ", B(r.leads), " in your home network. ", KNOWN]
      : r.by === "no_address"
        ? ["Your DNS provider gave no real address (", B(r.leads), "). It may block this name itself."]
        : [
            "It led to ",
            B(r.leads),
            r.by === "profile" ? ", which a limit of its profile blocked." : ", which is blocked.",
          ]
    : null;
// A limit of a profile stopped it then, but isn't what decides now: "" or what it was.
const then1 = ({ data: y, r }) =>
  r.o === "c" && !/^(bedtime|profile_pause)$/.test(y.by)
    ? "There was a bedtime or pause then."
    : r.o === "q" && !/^(profile_block|service|safe_search|private_relay)$/.test(y.by)
      ? "A limit of its profile blocked it then."
      : "";
// First what the log knows, then what holds now. That it would get an answer now is said by why().
const reason = (w) => {
  const led = ledTo(w);
  if (led) return led;
  const t =
    then1(w) ||
    (w.r.o === "o" ? "No DNS provider answered then, so the blocker gave the last answer it knew." : "");
  return !t
    ? because(w)
    : [t, w.data.by === "none" && !noStore() ? "" : [w.data.by === "paused" ? " " : " Now: ", because(w)]];
};
const RETRY = [
  "Try the page again. If it still fails, ",
  B("close and reopen it"),
  ": some devices remember the old answer for a minute.",
];
function whyActs(w) {
  const { data: y, r } = w,
    d = r.n,
    A = "/api/rules/add",
    X = "/api/rules/remove",
    main = (t, on) => btn(t, on, { cls: "bk", k: "a1" }),
    // One change, with its way back.
    did = (text, path, data, back) =>
      work("Saving", async () => {
        const x = await act(path, data);
        if (x.bad || !x.ok) return;
        if (data.list === "allow" && path === A && odd(x)) toast(odd(x), null, 1);
        Object.assign(w, { did: text, undo: back });
        await askWhy(w);
      }),
    then = (text, job) => work(text, async () => (await job(), await askWhy(w)));
  if (w.did)
    return main(
      "Undo",
      work("Undoing", async () => {
        const x = await act(...w.undo);
        if (x.bad || !x.ok) return;
        w.did = "";
        await askWhy(w);
      }),
    );
  // What is offered would only fit the reason of now, and that didn't stop it.
  if (then1(w)) return;
  if (noStore() && y.by !== "paused") return;
  // Stored lists that can't be read completely can't be changed: Blocking says what to do.
  const p = S.rulesState,
    gap = {
      blocklist: p.allowIncomplete && p.timedIncomplete,
      block: p.blockIncomplete,
      none: p.blockIncomplete,
      allow: p.allowIncomplete,
      allow_until: p.timedIncomplete,
    }[y.by];
  if (y.rulesOff || gap) return main("Go to Blocking", see("blocking"));
  // What lasts is changed on the main blocker.
  if (follows() && /^(block|allow|none|ban)$/.test(y.by) && !ledTo(w)) return copied();
  const allow = (s) => {
    const o = { list: "allow", d };
    return did(
      s ? "Allowed for 1 hour" : "Always allowed",
      A,
      { ...o, ...(s && { s }), ...(r.ip && { client: r.ip }) },
      [X, o],
    );
  };
  switch (ledTo(w) ? (r.by === "no_address" ? r.by : "blocklist") : y.by) {
    case "rebind":
    case "blocklist":
      return [
        p.timedIncomplete ? null : main("Allow for 1 hour", allow(3600)),
        p.allowIncomplete || follows() ? null : btn("Always allow", allow(0), { cls: "ol", k: "a2" }),
      ];
    case "block":
    case "allow":
    case "allow_until": {
      const o = { list: y.by === "block" ? "block" : "allow", d: y.rule },
        left = y.by === "allow_until" && { s: Math.max(60, Math.min(86400, y.secondsLeft || 3600)) },
        verb = y.by === "block" ? "blocking " : "allowing ";
      return main(
        "Stop " + verb + (y.rule === d ? "it" : y.rule),
        did(y.by === "block" ? "No longer blocked by you" : "No longer allowed by you", X, o, [
          A,
          { ...o, ...left },
        ]),
      );
    }
    case "ban": {
      // The Devices page says why, and what to do.
      if (S.bansIncomplete) return main("Go to Devices", see("devices"));
      // The device that is named here, by the list the page has now.
      const d = { ip: r.ip, mac: macOf(client(r.ip)) };
      return main(
        "Resume " + label(r.ip),
        // Both answers may be old, and another device may have the address meanwhile: pauseDevice() compares
        // the one named with a new list.
        then("Resuming", async () => {
          if (!(await sure("live"))) return;
          await askWhy(w);
          if (w.data && w.data.by === "ban") await pauseDevice(d, false);
        }),
      );
    }
    case "paused":
      return main(
        "Turn blocking on",
        then("Turning on", () => act("/api/blocking/resume")),
      );
    case "rewrite":
      return main("Go to Redirects", see("blocking"));
    // Allowing the name wouldn't help against these; the profile has what decides.
    case "bedtime":
    case "profile_pause":
    case "profile_allow":
    case "profile_block":
    case "service":
    case "safe_search":
      return main("Go to profiles", see("devices"));
    case "none": {
      const o = { list: "block", d };
      return main("Block this name", did("Blocked by you", A, o, [X, o]));
    }
  }
}
function why(w) {
  const { r, data: y } = w,
    g = shown().find((x) => x.id === w.id) || r,
    was = "bpcq".includes(g.o),
    now = y ? /^(block|bann)/.test(y.outcome) : was;
  return h(
    "div",
    {
      "data-id": "y" + w.id,
      class: "why " + (now ? "c-or" : "c-ye"),
      role: "region",
      "aria-label": "About this lookup",
    },
    h(
      "div",
      { class: "hd" },
      h("h3", {}, w.did || OUT[g.o][2]),
      rnd(
        "x",
        "Close",
        () => {
          const k = "o" + st.open;
          openRow("");
          fo(k);
        },
        "cl",
        "inv",
      ),
    ),
    h("h2", { class: "brk", tabindex: -1 }, r.n),
    h(
      "p",
      { class: "say brk" },
      w.err
        ? w.err
        : !y
          ? "Asking the blocker…"
          : w.did && was && !now
            ? RETRY
            : reason(w) || "The blocker gave no reason.",
      // What it was and what it would be now can differ: a rule or the list changed since.
      y && !w.did && was !== now && !(y.noAnswer && y.by === "none")
        ? now
          ? " It would be blocked now."
          : y.by === "paused"
            ? null // said already
            : " It would get an answer now."
        : null,
    ),
    y ? acts(whyActs(w)) : null,
    h(
      "dl",
      { class: "fx tn" },
      [
        // The log has the address; who has it now need not be who asked.
        [
          "Asked by",
          g.ip
            ? g.ip +
              (label(g.ip) === g.ip
                ? ""
                : `, ${foundName(client(g.ip)) ? "a device that calls itself " : ""}${nameOf(client(g.ip))} has this address now`)
            : "not stored",
        ],
        g.leads && ["Led to", g.leads],
        ["Last asked", ago(g.t)],
        ["Times asked", f(g.x)],
        ["Answer took", took(g.ms)],
      ]
        .filter(Boolean)
        .map(([a, q]) => h("div", {}, h("dt", {}, a), h("dd", { class: "brk" }, q))),
    ),
  );
}
let typing;
function filter(o) {
  Object.assign(st, o, { open: "", help: 0 });
  WY = null;
  draw();
  fresh("log");
}
const older = work("Loading", async () => {
  const n = shown().length;
  if (running) await running;
  try {
    // "Let through" is picked in the page: read on until something fits, but not without an end.
    for (let i = 0; i < 4 && LG.more && LG.rows.length < LOGMAX; i++) {
      await readLog(1);
      if (shown().length >= n + 10) break;
    }
  } catch (e) {
    if (e.status === 401) signedOut();
    else toast(plain(e.status ? e.message : ""), null, 1);
  }
});
const clearLog = (k) =>
  ask(
    "Clear the activity?",
    "All stored lookups are removed. The counters on Home stay.",
    "Clear",
    async () => {
      const r = await act("/api/log/clear", {}, "The activity is cleared");
      JB = null;
      LG.reset = null;
      await fresh("log");
      return r.ok;
    },
    k,
  );
function activity() {
  const w = wide(),
    L = shown(),
    open = WY && WY.id === st.open ? WY : null,
    ready = LG.key === logKey() && LG.reset != null,
    off = CF && CF.qlog === "off",
    anon = CF && CF.qlog === "anon",
    title = h(
      "div",
      {},
      h("h1", {}, "Activity"),
      h(
        "p",
        {},
        st.help
          ? "Open the broken page again, then allow the name that fits it."
          : "Every lookup your devices made",
      ),
    );
  if (off)
    return [
      h("div", { class: "pg" }, title),
      card(
        "all",
        none(
          "eye",
          "Nothing is stored",
          "The activity page stays empty, because the activity log is off. ",
          link("Change it under Privacy", "settings"),
        ),
      ),
    ];
  return [
    h(
      "div",
      { class: "pg" },
      title,
      h(
        "div",
        { class: "flt" },
        seg(
          "Show",
          [
            ["all", "All"],
            ["b", "Blocked"],
            ["ok", "Let through"],
          ],
          st.flt,
          (v) => filter({ flt: v }),
          "f",
        ),
        anon
          ? null
          : sel(
              "Device",
              [
                ["", "All devices"],
                ...devices()
                  .list.filter((d) => !d.ip.includes(":"))
                  .sort(byName)
                  .map((d) => [d.ip, label(d.ip) + (isMe(d.ip) ? " (this one)" : "")]),
              ],
              st.dev,
              (v) => filter({ dev: v }),
              "dv",
            ),
      ),
    ),
    h(
      "section",
      { class: "card " + (w ? "x7" : "all"), "data-id": "log" },
      fld({
        id: "sq",
        label: "Find a name",
        type: "search",
        ph: "Part of a name, like shop",
        icon: "search",
        clear: 1,
        max: 100,
        val: st.q,
        oninput: (e) => {
          const v = e.target.value.trim().toLowerCase();
          clearTimeout(typing);
          typing = setTimeout(() => v !== st.q && st.v === "activity" && filter({ q: v }), 350);
        },
      }),
      !ready
        ? grey(54, 88, 70)
        : L.length
          ? h(
              "ul",
              { class: "list" },
              L.map((r) =>
                h(
                  "li",
                  { "data-id": "l" + r.id },
                  logRow(r),
                  !w && open && open.id === r.id ? why(open) : null,
                ),
              ),
            )
          : none(
              "search",
              "Nothing here",
              LG.available === false
                ? "The blocker has no memory left for the activity."
                : st.flt === "b"
                  ? "No blocked names for this choice, so the blocker isn’t what stops the site."
                  : st.flt === "all" && !st.dev && !st.q
                    ? "Lookups show up here as soon as a device asks for a name."
                    : "No lookups fit this choice.",
            ),
      ready && (LG.more || L.length)
        ? h(
            "div",
            { class: "acts end" },
            LG.more && LG.rows.length < LOGMAX ? btn("Show older", older, { k: "old" }) : null,
            btn("Clear", () => clearLog("clr"), { k: "clr", l: "Clear the activity" }),
          )
        : null,
      anon ? sub("Names only: the privacy setting leaves out which device asked.") : null,
    ),
    w
      ? h(
          "div",
          { class: "x5" },
          open
            ? why(open)
            : h(
                "div",
                { "data-id": "y", class: "why card" },
                none("activity", "Choose a lookup", "See why it was blocked, and allow it from here."),
              ),
        )
      : null,
  ];
}
