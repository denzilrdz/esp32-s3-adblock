// The help page (/help) as the owner sees it: requests from people without the password, and devices that
// have paused ad blocking for 5 minutes. HP: /api/help, {err: status} without it. RQ: the requests on the
// screen, oldest first. While the page is open none of them goes away or moves, as its buttons may be
// under a finger just then.
let HP = null,
  RQ = new Map(),
  SEENW = 0, // the width of the window when the rows were measured
  SENDING = 0, // an answer is under way
  STANDS; // the timer of stands()
const SPOT = new Map(); // {data-k: where that button is on the page, and since when}
const helpOn = () => !!(S && S.help && S.help.on),
  helpErr = () => (HP && HP.err) || REFUSED.has("help"),
  // After a restart the numbers begin again.
  rqKey = (a) => [a.id, a.name, a.ip].join("|"),
  waits = (a) => a.state === "waiting",
  // Nothing blocks the name itself, and the blocker can't say now whether it leads to a blocked one.
  unclear = (a) => !!a.noAnswer && a.by === "none",
  // It may also point to a device at home, which a rule would open too: as long as such names are refused, or
  // nobody knows whether they are.
  risky = (a) => unclear(a) && !(CF && CF.rebind === false),
  // An hour runs, and for good the blocker allows it only once it can see where the name leads.
  shutIn = (a) => !!a.noAnswer && a.by === "allow_until" && !(CF && CF.rebind === false),
  // How long it is still open, in seconds, or 0 if the page doesn't know.
  openFor = (a) =>
    Math.max(
      0,
      ...S.rules.allowUntil.filter((x) => a.name === x.d || a.name.endsWith("." + x.d)).map((x) => x.s),
    ) -
    (Date.now() - S._at) / 1000,
  // What a rule can do for it: "both", only "always" as an hour runs already, or nothing.
  ruled = (a) =>
    a.limited
      ? ""
      : unclear(a) || (a.outcome === "blocked" && a.by === "blocklist")
        ? "both"
        : a.by === "allow_until" && !shutIn(a)
          ? "always"
          : "",
  // The device behind an address and hardware address, if it is still the same one.
  askedBy = ({ ip, mac }) => {
    const c = (mac && S.clients.find((x) => x.key !== "ip" && macOf(x) === mac)) || client(ip);
    return c && (!macOf(c) || macOf(c) === mac) ? c : null;
  },
  whoAsks = (a) => {
    const c = askedBy(a);
    return c ? label(idOf(c)) : a.ip || a.mac || "unknown device";
  },
  // Nobody the owner has named. Without its hardware address it may be the one that has the address now.
  strange = (a) => {
    const c = askedBy(a) || (!a.mac && client(a.ip));
    return !S.devicesIncomplete && !(c && (c.name || c.profile));
  },
  // For what sends at once: only if the button has stood at its place for a second, whatever moved it. A finger
  // may have been on its way to what was there before.
  calm = (f, one) => (e) => {
    const b = e.currentTarget;
    if (b._busy) return;
    stands();
    const s = SPOT.get(b.dataset.k),
      t = !s || performance.now() - s.t < 1000 ? MOVED : one && SENDING ? WAIT1 : "";
    if (!t) return f(e);
    // Said once, and not for long, as it may lie over the button.
    if (!$$(".tst").some((x) => x.textContent === t)) toast(t, null, 0, 1);
  };
const MOVED = "The list has just changed. Look again, then tap.",
  WAIT1 = "One moment, your last answer is still being sent.";
// Where the buttons are that send at once. Looked at after each drawing, four times a second and at the press,
// so it doesn't matter what moved them. One that does something else now ("Pause", "Resume") has just come. Places on the page, not in the window: scrolling doesn't count.
function stands() {
  const now = performance.now(),
    gone = new Set(SPOT.keys());
  for (const e of $$(".rq .acts button,[data-k^=pp],.dv .rnd")) {
    const r = e.getBoundingClientRect(),
      k = e.dataset.k,
      x = r.left + r.width / 2,
      y = r.top + r.height / 2 + scrollY,
      l = e.getAttribute("aria-label") || e.textContent,
      s = SPOT.get(k);
    gone.delete(k);
    // Heights are fractions, so a place can be rounded another way without having moved.
    if (!s || s.l !== l || Math.abs(x - s.x) > 2 || Math.abs(y - s.y) > 2) SPOT.set(k, { x, y, l, t: now });
  }
  for (const k of gone) SPOT.delete(k);
  clearTimeout(STANDS);
  if (SPOT.size) STANDS = setTimeout(stands, 250);
}
async function readHelp() {
  const j = await get("/api/help"),
    now = new Map(j.asks.map((a) => [rqKey(a), { ...a, at: Date.now() }]));
  HP = { ...j, at: Date.now() };
  for (const [k, was] of RQ) {
    const a = now.get(k) || (waits(was) ? { ...was, state: "gone" } : was);
    RQ.set(k, { ...a, px: was.px });
  }
  for (const [k, a] of now) if (!RQ.has(k) && waits(a)) RQ.set(k, a);
}
// The rows on the screen, without the copies that fade out (flip()).
const rqLis = () => $$(".rq li").filter((e) => !e.closest("[inert]"));
// After each drawing. No row gets smaller again, so what is below it stays where it is. y: how far the page was
// scrolled before. If it got too short for that, everything is somewhere else in the window.
function steady(y = scrollY) {
  const L = rqLis();
  if (SEENW !== innerWidth) {
    SEENW = innerWidth;
    for (const e of L) {
      e.style.minHeight = "";
      RQ.get(e.dataset.id).px = 0;
    }
  }
  for (const e of L) {
    const a = RQ.get(e.dataset.id);
    a.px = Math.max(a.px || 0, e.offsetHeight || 0);
    e.style.minHeight = a.px + "px";
  }
  if (Math.abs(scrollY - y) > 2) SPOT.clear();
  stands();
}
// The Devices page is opened: what was answered before is over.
function openHelp() {
  RQ = new Map([...RQ].filter(([, a]) => waits(a)));
  LAST.help = 0;
}
// A card that comes while something is open or read further down would push it away.
const helpBeat = () =>
  !helpOn() || (HP && !HP.err && !RQ.size && (st.dopen || scrollY > 600 || inUse("dq"))) ? 0 : 20;
// The end of a device's own pause, in ms, or 0.
function pausedTil(d) {
  const p = helpOn() && HP && (HP.paused || []).find((x) => idOf(askedBy(x) || {}) === d.ip),
    end = p ? HP.at + p.left * 1000 : 0;
  return end > Date.now() ? end : 0;
}
// asked: the owner has read that the name may point into the home.
async function answerRq(k, how, asked) {
  const a = RQ.get(k);
  if (!a) return false;
  // The setting may have changed since this page read it.
  if (unclear(a) && /hour|always/.test(how) && !asked) {
    if (!(await sure("conf"))) return false;
    if (risky(a)) return (askRisky(k), true);
  }
  let r;
  SENDING++;
  try {
    r = await post("/api/help/answer", { id: a.id, name: a.name, answer: how });
    LAST.help = 0;
    await settle(r);
  } finally {
    SENDING--;
  }
  // The question stays open only while the request can still be answered.
  if (!r.ok || r.bad) return r.status === 404 || !waits(RQ.get(k) || {});
  const but = /hour|always/.test(how) && odd(r);
  toast(but || DID[how], null, !!but);
  draw();
  fo("ra" + k);
  return true;
}
function askRisky(k) {
  const a = RQ.get(k);
  if (!a) return;
  ask(
    "Allow it for 1 hour?",
    [
      "The blocker can’t see right now where ",
      nm(a.name),
      " leads. If you allow it, it may also point to devices in your home for this hour. Only allow it if you know this site.",
    ],
    "Allow for 1 hour",
    () => answerRq(k, "hour", 1),
    "rhour" + k,
    1,
  );
}
const DID = {
  hour: "Allowed for 1 hour",
  always: "Always allowed",
  no: "Answered: no",
  done: "Answered: try again",
};
const rqState = (a) =>
  a.state === "gone"
    ? "No longer waiting"
    : a.state === "hour" && a.left
      ? `Allowed until ${clk(a.at + a.left * 1000)}`
      : DID[a.state] || "Answered";
// Why a rule would not help, and where the owner can change it.
function rqWhy(a) {
  const c = askedBy(a),
    p = c && profOf(c.profile);
  if (noStore()) return "The blocker can’t read its storage, so nothing is blocked right now.";
  if (a.limited)
    return [
      `The limits of ${p ? Pn(p) : "its profile"} block it. `,
      p && !fixed1() && !follows()
        ? h("button", { type: "button", class: "lk", onclick: () => editP(p) }, "Change them")
        : null,
    ];
  if (a.by === "block") return ["You blocked this yourself. ", link("Look under Blocking", "blocking")];
  if (a.by === "rebind")
    return [
      "This site points into your home network, so the blocker refuses it. If you know it, allow it yourself under ",
      link("Blocking", "blocking"),
      ".",
    ];
  if (a.by === "no_address")
    return "Your DNS provider seems to block this site: it answers without a real address. A rule here can’t change that.";
  if (shutIn(a)) {
    const s1 = openFor(a);
    return `Open for ${s1 > 0 ? span(s1) + " more" : "a while already"}. The blocker can’t see right now where this name leads, so it can’t be allowed for good. Answer when that time is over.`;
  }
  if (ruled(a) && S.rulesState.blockIncomplete)
    return [
      "Nothing can be allowed now, because some sites you blocked couldn’t be read. ",
      link("Look under Blocking", "blocking"),
    ];
  const all1 =
    "Allowing it holds for everyone at home, and for everything below this name." +
    (follows() ? " For good only on the main blocker." : "");
  if (ruled(a) && !unclear(a)) return (ruled(a) === "both" ? "" : "Open for a while already. ") + all1;
  return [
    risky(a)
      ? "The blocker can’t see right now where this name leads. Allowing helps if it leads to a blocked one, but it may also open the way to devices in your home. "
      : unclear(a)
        ? `It isn’t clear right now what blocks this. Allowing helps if the name leads to a blocked one. ${all1} `
        : "Nothing blocks this name itself right now, but perhaps something it needs or leads to. ",
    CF && CF.qlog === "full" && c && c.ip
      ? link(`See what ${label(c.ip)} was refused`, "activity", { dev: c.ip, flt: "b" })
      : "Look in Activity for what was refused.",
  ];
}
function rqRow([k, a]) {
  const w = waits(a),
    p = S.rulesState,
    say1 = (t, how, words, cls, x) =>
      sm(
        t,
        calm(
          work("", () => answerRq(k, how)),
          1,
        ),
        {
          l: `${words}: ${a.name}`,
          cls,
          k: "r" + how + k,
          ...x,
        },
      ),
    rules =
      ruled(a) && !noStore() && !p.blockIncomplete
        ? [
            p.timedIncomplete || ruled(a) !== "both"
              ? null
              : risky(a)
                ? sm("Allow for 1 hour", () => askRisky(k), {
                    l: "Allow for 1 hour: " + a.name,
                    k: "rhour" + k,
                  })
                : say1("Allow for 1 hour", "hour", "Allow for 1 hour", "main"),
            p.allowIncomplete || follows() || risky(a)
              ? null
              : sm(
                  "Always allow",
                  () =>
                    ask(
                      "Always allow this site?",
                      [nm(a.name), " and everything below it, for everyone at home."],
                      "Always allow",
                      () => answerRq(k, "always"),
                      "ra" + k,
                      1,
                    ),
                  { l: "Always allow: " + a.name, k: "ra" + k },
                ),
          ].filter(Boolean)
        : [];
  return h(
    "li",
    {
      "data-id": k,
      class: w ? null : "off",
      // The focus comes here when the buttons go.
      tabindex: -1,
      "data-k": w ? null : "ra" + k,
      style: a.px ? `min-height:${a.px}px` : null,
    },
    nm(a.name),
    sub(
      "Asked by ",
      B(whoAsks(a)),
      foundName(askedBy(a))
        ? ", a name the device chose itself"
        : strange(a)
          ? ", a device without a name"
          : "",
      `, ${span(a.ago)} ago`,
    ),
    w ? sub(rqWhy(a)) : sub(rqState(a)),
    w
      ? acts(
          rules,
          // Not the first choice while something still blocks it: they would only ask again.
          rules.length && ruled(a) === "both" && !unclear(a)
            ? null
            : say1(
                "Tell them to try again",
                "done",
                "Tell them to try again",
                a.outcome === "blocked" || a.limited || rules.length ? "" : "main",
              ),
          say1("No", "no", "Say no", ""),
        )
      : null,
  );
}
function clearHelp() {
  const go1 = (x, d) =>
    work("Clearing", async () => {
      const r = await post("/api/help/clear", d);
      LAST.help = 0;
      await settle(r, plain(r.text));
      if (!r.ok || r.bad) return;
      x();
      fo("rc") || fo("rq");
    });
  sheet(
    "Clear the requests?",
    "Nobody gets an answer. Devices that you named or gave a profile are the ones you know.",
    (x) => [
      btn("Only devices you don’t know", go1(x, { unknown: 1 }), { cls: "wd" }),
      btn("All requests", go1(x, {}), { cls: "wd" }),
      btn("Cancel", x, { cls: "main wd" }),
    ],
    "rc",
  );
}
// On top of the Devices page, only while there is something in it.
function requests() {
  if (!helpOn()) return null;
  if (!RQ.size && (!HP || helpErr()) && S.help.waiting)
    return card(
      "all",
      helpErr()
        ? [head("Requests"), say("They can’t be shown right now. Trying again by itself.")]
        : grey(40, 70),
    );
  if (!RQ.size) return null;
  const n = [...RQ.values()].filter(waits).length;
  return h(
    "section",
    { class: "card all", "data-id": "rq", "data-k": "rq", tabindex: -1 },
    head("Requests", n > 1 ? sm("Clear", clearHelp, { k: "rc", l: "Clear the requests" }) : null),
    h("ul", { class: "rq" }, [...RQ].map(rqRow)),
  );
}

// ---- the switch under Settings. /api/stats is read more often than the settings, so it knows better.
const helpRow = () => {
  const n = helpOn() ? S.help.waiting : 0,
    on = S.help ? S.help.on : CF.help;
  return CF.help === undefined
    ? null
    : row(
        "Help page",
        [
          "People at home can open it without the password. They can pause ad blocking for their own device for 5 minutes and ask you to unblock a site. They see nothing else.",
          on
            ? h(
                "span",
                { class: "gap" },
                B(`${S.hostname}.local/help`),
                " or ",
                B(`${S.ip}/help`),
                h("br"),
                n
                  ? link(many(n, "request is", "requests are") + " waiting", "devices")
                  : "Nobody is asking for anything.",
              )
            : null,
          follows() ? h("span", { class: "gap" }, copied()) : null,
        ],
        lock(tgl(on, "Help page", () => setHelp(!on), "ghelp")),
      );
};
async function setHelp(on, sure1) {
  if (!on && !sure1 && helpOn() && S.help.waiting)
    return ask(
      "Switch the help page off?",
      "The requests that are waiting are forgotten.",
      "Switch off",
      () => setHelp(on, 1),
      "ghelp",
    );
  const was = S.help,
    mine1 = { on, waiting: 0 };
  CF.help = on;
  if (was) S.help = mine1;
  draw();
  const r = await act("/api/config", { help: on ? 1 : 0 });
  if (!r.ok || r.bad) {
    if (CF) CF.help = !on;
    // Unless the blocker has said by now how it is.
    if (S && S.help === mine1) S.help = was;
  } else if (!on) {
    HP = null;
    RQ.clear();
  }
  draw();
}
