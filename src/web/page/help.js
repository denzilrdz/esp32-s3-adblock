// The help page (/help) as the owner sees it: requests from people without the password, and devices that
// have paused ad blocking for 5 minutes. HP: /api/help, {err: status} without it. RQ: the requests on the
// screen, oldest first. While the page is open none of them goes away or moves, as its buttons may be
// under a finger just then.
let HP = null,
  RQ = new Map();
const helpOn = () => !!(S && S.help && S.help.on),
  // After a restart the numbers begin again.
  rqKey = (a) => [a.id, a.name, a.ip].join("|"),
  waits = (a) => a.state === "waiting",
  // What a rule can do for it: "both", only "always" as an hour runs already, or nothing.
  ruled = (a) =>
    a.limited
      ? ""
      : a.outcome === "blocked" && a.by === "blocklist"
        ? "both"
        : a.by === "allow_until"
          ? "always"
          : "",
  // The device behind an address and hardware address, if it is still the same one.
  askedBy = ({ ip, mac }) => {
    const c = (mac && S.clients.find((x) => x.key !== "ip" && macOf(x) === mac)) || client(ip);
    return c && (!mac || !macOf(c) || macOf(c) === mac) ? c : null;
  },
  whoAsks = (a) => {
    const c = askedBy(a);
    return c ? label(idOf(c)) : a.ip || a.mac || "unknown device";
  };
async function readHelp() {
  const j = await get("/api/help"),
    now = new Map(j.asks.map((a) => [rqKey(a), { ...a, at: Date.now() }]));
  HP = { ...j, at: Date.now() };
  for (const [k, was] of RQ) {
    const a = now.get(k) || (waits(was) ? { ...was, state: "gone" } : was),
      e = $$(".rq li").find((x) => x.dataset.id === k);
    RQ.set(k, {
      ...a,
      // Its height stays when the buttons go, and buttons that turned into others wait for a moment.
      px: waits(was) ? e && e.offsetHeight : was.px,
      hold: ruled(a) === ruled(was) ? was.hold : Date.now() + 1000,
    });
  }
  for (const [k, a] of now) if (!RQ.has(k) && waits(a)) RQ.set(k, a);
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
async function answerRq(k, how) {
  const a = RQ.get(k);
  if (!a || a.hold > Date.now()) return false;
  const r = await post("/api/help/answer", { id: a.id, name: a.name, answer: how });
  LAST.help = 0;
  await settle(r);
  if (!r.ok || r.bad) return false;
  const but = /hour|always/.test(how) && odd(r);
  toast(but || DID[how], null, !!but);
  draw();
  fo("ra" + k);
  return true;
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
      p && !fixed1()
        ? h("button", { type: "button", class: "lk", onclick: () => editP(p) }, "Change them")
        : null,
    ];
  if (a.by === "block") return ["You blocked this yourself. ", link("Look under Blocking", "blocking")];
  if (ruled(a) && S.rulesState.blockIncomplete)
    return [
      "Nothing can be allowed now, because some sites you blocked couldn’t be read. ",
      link("Look under Blocking", "blocking"),
    ];
  if (ruled(a))
    return (
      (ruled(a) === "both" ? "" : "Open for a while already. ") +
      "Allowing it holds for everyone at home, and for everything below this name."
    );
  return [
    "The site itself isn’t blocked, but perhaps something it needs. ",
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
        work("Answering", () => answerRq(k, how)),
        { l: `${words}: ${a.name}`, cls, k: "r" + how + k, ...x },
      ),
    rules =
      ruled(a) && !noStore() && !p.blockIncomplete
        ? [
            p.timedIncomplete || ruled(a) !== "both"
              ? null
              : say1("Allow for 1 hour", "hour", "Allow for 1 hour", "main"),
            p.allowIncomplete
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
      ...(!w && { tabindex: -1, "data-k": "ra" + k }),
      style: !w && a.px ? `min-height:${a.px}px` : null,
    },
    nm(a.name),
    sub("Asked by ", B(whoAsks(a)), `, ${span(a.ago)} ago`),
    w ? sub(rqWhy(a)) : sub(rqState(a)),
    w
      ? acts(
          rules,
          // It is open, or nothing can be done here.
          rules.length && ruled(a) === "both"
            ? null
            : say1("Try again", "done", "Say that they can try again", rules.length ? "" : "main"),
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
      await settle(r, "The requests are cleared");
      if (r.ok && !r.bad) x();
    });
  sheet(
    "Clear the requests?",
    "Nobody gets an answer. Devices with a name or profile are the ones you know.",
    (x) => [
      btn("Only devices without a name or profile", go1(x, { unknown: 1 }), { cls: "wd" }),
      btn("All requests", go1(x, {}), { cls: "wd" }),
      btn("Cancel", x, { cls: "main wd" }),
    ],
    "rc",
  );
}
// On top of the Devices page, only while there is something in it.
function requests() {
  if (!helpOn()) return null;
  if (!RQ.size && (!HP || HP.err) && S.help.waiting)
    return card(
      "all",
      HP ? [head("Requests"), say("They can’t be shown right now. Trying again by itself.")] : grey(40, 70),
    );
  if (!RQ.size) return null;
  const n = [...RQ.values()].filter(waits).length;
  return h(
    "section",
    { class: "card all", "data-id": "rq" },
    head("Requests", n > 1 ? sm("Clear", clearHelp, { k: "rc", l: "Clear the requests" }) : null),
    h("ul", { class: "rq" }, [...RQ].map(rqRow)),
  );
}

// ---- the switch under Settings
const helpRow = () => {
  const n = helpOn() ? S.help.waiting : 0;
  return CF.help === undefined
    ? null
    : row(
        "Help page",
        [
          "People at home can open it without the password. They can pause ad blocking for their own device for 5 minutes and ask you to unblock a site. They see nothing else.",
          CF.help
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
        ],
        tgl(CF.help, "Help page", () => setHelp(!CF.help), "ghelp"),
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
  CF.help = on;
  draw();
  const r = await act("/api/config", { help: on ? 1 : 0 });
  if (!r.ok || r.bad) {
    if (CF) CF.help = !on;
  } else if (!on) {
    HP = null;
    RQ.clear();
  }
  draw();
}
