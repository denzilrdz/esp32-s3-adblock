// Profiles: limits for some devices, shown on the Devices page. PR: /api/profiles, {err: status} without it.
let PR = null;
const profs = () => (PR && PR.profiles) || [],
  profOf = (id) => profs().find((p) => p.id === id),
  // Changes are refused while the saved ones can't be read completely.
  fixed1 = () => noStore() || PR.incomplete,
  Pn = (p) => `“${p.name}”`,
  private1 = (mac) => /^.[26ae]/i.test(mac || ""),
  // The blocker's own words for a time ("07:00", "Mon 07:00"), in the browser's 12 or 24 hours.
  tx = (t) => t.replace(/\d\d:\d\d$/, (q) => ti(q)),
  til = (q) => (q && q.untilText ? " until " + tx(q.untilText) : ""),
  thenBed = (q) => (q.then ? ", then bedtime" + til(q.then) : ""),
  join1 = (a) => new Intl.ListFormat("en").format(a),
  wday = (i, weekday = "short") =>
    new Intl.DateTimeFormat("en", { weekday, timeZone: "UTC" }).format(Date.UTC(2026, 0, 4 + i)),
  // The blocker's clock, as ms: now, and `min` minutes later. A clock change on the way counts. S.now has
  // no seconds, so they come from the real time, as far as that fits to it.
  wall = (min = 0) => {
    const z = zoneMs(),
      t = nowMs(),
      m = stampMs(S.now) + Date.now() - S._at;
    return (
      Math.max(m, Math.min(m + 59999, t + z)) +
      min * 6e4 +
      (min ? zoneAt(t + min * 6e4, z) - zoneAt(t, z) : 0)
    );
  },
  wallTi = (t) => ti(new Date(t).toISOString().slice(11, 16)),
  // Minutes until it is seven in the morning there.
  toMorning = () => {
    const at = (t) => Math.floor((t % 864e5) / 6e4),
      m = (1860 - at(wall())) % 1440 || 1440;
    return m + 420 - at(wall(m));
  },
  WEEK = [1, 2, 3, 4, 5, 6, 0],
  YT = [
    ["any", "Not filtered"],
    ["moderate", "Filtered"],
    ["strict", "Strictly filtered"],
  ];
const ytWords = (k) => YT.find((y) => y[0] === k)[1].toLowerCase();
const RUNNING =
  "Films, games and calls that are already running can go on for a while. Mobile data and VPNs aren’t affected.";
// Every change goes through here: the list is read again, also after a refusal.
async function tellP(path, data, good) {
  const r = await post("/api/profiles" + path, data);
  LAST.prof = 0;
  await settle(r, typeof good === "function" ? good(r.text) : good);
  return r.ok && !r.bad;
}
// "Sun to Thu", "Sat and Sun", "Every day"
function dayWords(d) {
  if (d.length === 7) return "Every day";
  const first = d.filter((x) => !d.includes((x + 6) % 7));
  if (first.length === 1 && d.length > 2) return `${wday(first[0])} to ${wday(first[0] + d.length - 1)}`;
  return join1(WEEK.filter((x) => d.includes(x)).map((x) => wday(x)));
}
// Before five it still is the night of the day before for most people: "Sat, 1:00 AM" would be taken for
// the end of Saturday.
const late = (b) => b.from < "05:00",
  night = (x, w = "long") => `from ${wday(x + 6, w)} to ${wday(x, w)}`,
  nightWords = (d) =>
    d.length === 7
      ? "Every night"
      : d.length === 1
        ? "Night " + night(d[0], "short")
        : "Nights, " + dayWords(d.map((x) => (x + 6) % 7)),
  bedWords = (b) =>
    `${late(b) ? nightWords(b.days) : dayWords(b.days)}, ${b.from === b.to ? `24 hours from ${ti(b.from)}` : `${ti(b.from)} to ${ti(b.to)}`}`,
  // What the owner may not expect of these times.
  bedNote = (b) => {
    if (!b.days.length || !b.from || !b.to) return null;
    const x = WEEK.find((q) => b.days.includes(q));
    return b.from === b.to
      ? b.days.length === 7
        ? "Start and end are the same, on every day: this bedtime never ends."
        : "Start and end are the same: 24 hours without internet."
      : late(b)
        ? `It starts after midnight. For ${wday(x, "long")} this is the night ${night(x)}.`
        : null;
  };
// Whether it is bedtime then, by the blocker's clock.
const inBed = (p, t) =>
  p.bedtimes.some((b) =>
    [0, 1].some((back) => {
      const day = t - (t % 864e5) - back * 864e5,
        at = (q) => day + q.split(":").reduce((h1, m) => h1 * 60 + +m, 0) * 6e4,
        to = at(b.to) + (b.to <= b.from ? 864e5 : 0);
      return b.days.includes(new Date(day).getUTCDay()) && at(b.from) <= t && t < to;
    }),
  );
// When the next bedtime starts, by the blocker's clock: "21:00", "tomorrow 21:00", "Sun 21:00".
function nextBed(p) {
  if (!PR.clock || !stampMs(S.now)) return "";
  const now = wall();
  const day = now - (now % 864e5);
  let best = Infinity;
  for (const b of p.bedtimes)
    for (let k = 0; k < 8; k++) {
      const [H, m] = b.from.split(":"),
        at = day + k * 864e5 + H * 36e5 + m * 6e4;
      if (at > now && b.days.includes(new Date(at).getUTCDay())) best = Math.min(best, at);
    }
  if (best === Infinity) return "";
  const k = Math.floor((best - day) / 864e5),
    t = new Date(best);
  return (
    (k === 0 ? "" : k === 1 ? "tomorrow " : wday(t.getUTCDay()) + " ") +
    ti(t.getUTCHours() + ":" + p2(t.getUTCMinutes()))
  );
}
// Why there is no internet, and when it is back.
const shutWords = (p) =>
  p.state === "paused"
    ? "Paused" + (til(p.pause) || " until you resume it") + thenBed(p.pause)
    : "Bedtime" + til(p.bedtime);
// Which devices are in a profile: {xs: as they are stored, d: the device in the list, if it is known}.
// One that is stored by address and by hardware address is one device.
function inProf(p, L) {
  const out = [];
  for (const x of p.devices) {
    const d = L.find((q) => x === q.ip || (q.mac && q.key !== "ip" && x === q.mac)),
      o = d && out.find((q) => q.d === d);
    if (o) o.xs.push(x);
    else out.push({ xs: [x], d });
  }
  return out;
}
const byMac = (d) => d.mac && d.key !== "ip",
  // The same device, also if it is stored in another way or has another address by now.
  same1 = (a, b) =>
    a.xs.some((x) => b.xs.includes(x)) ||
    !!(a.d && b.d && (byMac(a.d) && byMac(b.d) ? a.d.mac === b.d.mac : a.d.ip === b.d.ip));
// The profile that has this device ({xs, d}) on the blocker, as it was read last. One device can be stored in
// two, by each of its addresses: then the one that counts there.
function place(o) {
  const L = devices().list,
    P = profs().filter((p) => inProf(p, L).some((q) => same1(q, o)));
  return P.find((p) => o.d && p.id === (client(o.d.ip) || {}).profile) || P[0];
}
// The same for the device list. What the blocker says about a device it knows counts: after a restart it
// can know one by its address only, and then finds another profile than place() does.
const listed = (d) => {
  const c = (d.key === "mac" && S.clients.find((x) => x.key === "mac" && macOf(x) === d.mac)) || client(d.ip);
  return c ? profOf(c.profile) : place({ xs: byMac(d) ? [d.mac, d.ip] : [d.ip], d });
};
// Numbers are used again, so the name counts too.
const samePl = (a, b) => (a ? !!b && a.id === b.id && a.name === b.name : !b),
  isIn = (names, p) =>
    `${join1(names)} ${names.length > 1 ? "are" : "is"} ${p ? "in " + Pn(p) : "in no profile"} now`;
const nameOfDev = ({ xs, d }) => (d ? label(d.ip) : xs[0]);

// ---- pausing
// During a bedtime only a pause that lasts longer changes anything, so that is what is offered then.
const pauseP = (p) => {
  const mine = inProf(p, devices().list).some((o) => o.d && isMe(o.d.ip)),
    bed = p.bedtime,
    from = bed ? Math.max(0, Math.ceil((bed.until * 1000 - nowMs()) / 6e4)) : 0,
    go1 = (minutes, x) =>
      work("Pausing", async () => {
        if (!(await sure("prof"))) return;
        const now = profOf(p.id);
        // Not shorter or longer than what somebody else has just decided.
        if (now && now.name === p.name && now.pause) {
          x();
          return toast(`${Pn(p)} is already paused${til(now.pause)}. Nothing was changed.`, null, 1);
        }
        if (await tellP("/pause", { id: p.id, was: p.name, minutes })) x();
      });
  sheet(
    bed ? `Keep ${Pn(p)} offline after the bedtime?` : `Pause the internet of ${Pn(p)}`,
    [
      bed
        ? bed.untilText
          ? `The bedtime lasts${til(bed)}. A pause can last longer. `
          : "This bedtime never ends. If you change it, a pause still goes on. "
        : "",
      mine ? ["The ", B("device you’re using"), " is one of them. It loses internet too."] : "",
      onBoth("To take a child offline, pause on both blockers."),
    ],
    (x) => [
      !PR.clock
        ? sub("The blocker doesn’t know the time yet, so a pause can’t end by itself.")
        : bed && !bed.until
          ? null
          : h(
              "div",
              { class: "g" },
              (bed
                ? [1, 2, 4, 8].map((n) => [many(n, "hour", "hours") + " longer", from + n * 60])
                : [
                    ["30 minutes", 30],
                    ["1 hour", 60],
                    ["2 hours", 120],
                    ["Until morning", toMorning()],
                  ]
              )
                .filter((q) => q[1] <= 10080)
                .map(([l, m]) =>
                  h(
                    "button",
                    { type: "button", class: "btn two", onclick: go1(m, x) },
                    l,
                    h(
                      "span",
                      { class: "sub" },
                      `until ${wallTi(wall(m))}${inBed(p, wall(m)) ? ", then bedtime" : ""}`,
                    ),
                  ),
                ),
            ),
      btn("Until I resume it", go1("until_resumed", x), { cls: "wd" }),
      sub(RUNNING),
      btn("Cancel", x, { cls: "main wd" }),
    ],
    "pp" + p.id,
  );
};
const endPause = (p) =>
  work("Resuming", async () => {
    if (!(await sure("prof"))) return;
    const now = profOf(p.id);
    // Not another pause than the one that was shown: somebody may have made it longer.
    if (now && now.name === p.name && (!now.pause || now.pause.until !== p.pause.until))
      return toast(
        `${Pn(p)} ${now.pause ? "is paused" + (til(now.pause) || " until you resume it") : "isn’t paused any more"}. Nothing was changed.`,
        null,
        1,
      );
    return tellP("/pause", { id: p.id, was: p.name, minutes: 0 }, resumed(p));
  });
// Ending a pause during a bedtime changes nothing yet. The blocker knows, this page may be older.
const resumed = (p) => (t) => {
  const why = / has no internet: (.*)$/.exec(t);
  return why
    ? `The pause is over, but ${Pn(p)} still has no internet: ${why[1].replace(/\d\d:\d\d/g, (q) => ti(q))}.`
    : `${Pn(p)} has internet again`;
};

// ---- one profile
function profCard(p, cls) {
  const shut = p.state !== "open",
    q = shut && p[p.state === "paused" ? "pause" : "bedtime"],
    next = !shut && nextBed(p),
    D = inProf(p, devices().list),
    has = [
      p.services.length &&
        (p.services.length > 3
          ? many(p.services.length, "service", "services")
          : join1(p.services.map((s) => serviceName(s)))) + " blocked",
      p.safeSearch && "safe search",
      p.youtube !== "any" && !p.services.includes("youtube") && "YouTube " + ytWords(p.youtube),
    ].filter(Boolean);
  return h(
    "section",
    { class: "card pf " + cls, "data-id": "pf" + p.id },
    head(
      p.name,
      fixed1() || follows()
        ? null
        : sm("Edit", () => editP(p), { k: "pe" + p.id, l: "Edit the profile " + p.name }),
    ),
    big(shut ? "Off" : "On", h("small", {}, shut ? til(q.then || q).trim() : next ? "until " + next : "")),
    say(
      shut
        ? (q.then
            ? shutWords(p)
            : p.state === "bedtime"
              ? "It is bedtime"
              : "Paused" + (q.untilText ? "" : " until you resume it")) + "."
        : !p.bedtimes.length
          ? "Internet is on, without a bedtime."
          : PR.clock
            ? "Internet is on until the next bedtime."
            : "Internet is on. Bedtimes start once the blocker knows the time.",
    ),
    shut ? h("div", { class: "hb hatch" }) : null,
    h(
      "div",
      { class: "chips" },
      D.length
        ? [
            ...D.slice(0, 4).map((o) => h("span", { class: "pill brk" }, nameOfDev(o))),
            D.length > 4 && h("span", { class: "pill" }, `${D.length - 4} more`),
          ]
        : h("span", { class: "sub" }, "No devices yet"),
    ),
    has.length ? sub(sentence(join1(has))) : null,
    fill(),
    fixed1()
      ? null
      : acts(
          p.pause
            ? [
                btn(p.bedtime ? "End the pause" : "Resume", calm(endPause(p)), {
                  k: "pp" + p.id,
                  i: "play",
                  cls: "main",
                  l: "Resume the internet of " + p.name,
                }),
                p.bedtime ? sub(`Bedtime goes on${til(p.bedtime)}.`) : null,
              ]
            : btn(p.bedtime ? "Keep off longer" : "Pause", () => pauseP(p), {
                k: "pp" + p.id,
                i: "pause",
                l: (p.bedtime ? "Keep off longer: " : "Pause the internet of ") + p.name,
              }),
        ),
  );
}
const serviceName = (id, L = PR.services) => (L.find((s) => s.id === id) || { name: id }).name;
const newBtn = () => btn("New profile", () => editP(), { k: "pn" });
// Above the device list.
function profiles() {
  // The notice about the storage says that no limits are in effect.
  if (noStore() || !S.family) return null;
  if (!PR) return S.family.profiles ? card("all", grey(40, 70)) : null;
  if (PR.err)
    return card(
      "all",
      head("Profiles"),
      say("The profiles can’t be shown right now. Trying again by itself."),
    );
  const P = profs(),
    others = devices().list.filter((d) => !d.profile).length,
    n = P.length + 1,
    cls = n === 2 || n === 4 ? "x6" : "x4";
  return [
    PR.incomplete ? damagedP() : null,
    !PR.clock && P.some((p) => p.bedtimes.length)
      ? note("pc", 0, "mem", [
          B("The blocker doesn’t know the time yet."),
          " Bedtimes start once it does. Until then the internet stays on.",
        ])
      : null,
    P.map((p) => profCard(p, cls)),
    PR.incomplete
      ? null
      : P.length
        ? h(
            "section",
            { class: "card pf " + cls, "data-id": "pf0" },
            head("Everyone else"),
            big(others, h("small", {}, others === 1 ? "device" : "devices")),
            say("No limits. New devices start here too."),
            fill(),
            follows()
              ? copied()
              : acts(P.length < PR.limits.profiles ? newBtn() : sub("There can’t be more than 8 profiles.")),
          )
        : card(
            "all lim",
            head("Limits for some devices"),
            say(
              "Make a profile for the children’s devices, for example: with bedtimes, blocked apps and safe search. All other devices stay as they are.",
            ),
            follows() ? copied() : acts(newBtn()),
          ),
  ];
}
const damagedP = () =>
  !profs().length
    ? broken1(
        "profiles",
        "The saved profiles",
        "so no limits apply, and no bedtimes. Restart the blocker first, under Settings. If this stays, start again without profiles.",
        "Start again without profiles?",
        "All saved profiles are lost. Make them anew afterwards.",
      )
    : broken1(
        "profiles",
        "Some profiles or limits",
        "so limits may be missing. The ones below apply. Restart the blocker first, under Settings. If this stays, start again with these.",
        "Start again with these profiles?",
        "What can’t be read is lost. Check the limits and devices afterwards.",
      );

// ---- making and changing one. e: what is chosen; only what differs from p is sent, and only if nobody
// changed the same meanwhile: a limit must not disappear without a word.
const nz = (v) => JSON.stringify(Array.isArray(v) && typeof v[0] === "string" ? [...v].sort() : v);
const FIELDS = ["services", "safeSearch", "helpPause", "youtube", "bedtimes", "allow", "block", "devices"];
const SIDE = {
  xbox: "Blocking Xbox also stops signing in to Minecraft, including Minecraft Education.",
  youtube: "Blocking YouTube also stops school videos that come from there.",
  facebook: "Blocking Facebook also stops “Log in with Facebook”.",
};
const CANT = [
  ["Mobile data", "The limits hold in your Wi-Fi only. A phone may switch to mobile data by itself."],
  ["Ways around it", "A VPN, secure DNS in a browser and some apps, like Telegram, get past the blocker."],
  [
    "iPhone and iPad",
    "iCloud Private Relay is off for devices with a profile. They show a message about it.",
  ],
  [
    "Calls over Wi-Fi",
    "They stay open during a bedtime, but not with every operator. Don’t rely on them in an emergency.",
  ],
  [
    "Alarms and messages",
    "Apps that need the internet for them stop during a bedtime or pause. Leave such devices out.",
  ],
  ["Power", "After the blocker was unplugged, bedtimes only start again once it knows the time."],
];
let UID = 0;
function editP(p) {
  const L = devices().list.sort(byName),
    // Kept: the list may be missing for a while, after a new login for example.
    { limits, services } = PR,
    e = {
      seen: p, // how it is on the blocker, as far as this form knows
      id: p && p.id,
      was: p && p.name,
      name: "",
      services: [],
      safeSearch: false,
      helpPause: false,
      youtube: "any",
      allow: [],
      block: [],
      ...p,
      bedtimes: ((p && p.bedtimes) || []).map((b) => ({ ...b, id: ++UID })),
      gone: new Set(), // devices of D that were unticked
      more: new Map(), // devices that were ticked
      at: new Map(), // the profile of each device, as this form shows it
    },
    D = p ? inProf(p, L) : [];
  // `on`, the chosen ones, exactly as elsewhere() looks for them: else it could ask about them for ever.
  e.look = (on = []) => {
    for (const k of [...D, ...L]) e.at.set(k, place(k.xs ? k : { xs: [], d: k }));
    for (const o of on) e.at.set(o.k, place(o));
  };
  e.look();
  let d, first;
  const again = () => d._live(),
    // What would be lost without saving.
    snap = () =>
      JSON.stringify([
        ...["#fn", "#fs"].map((q) => $(q, d).value.trim()),
        ...FIELDS.map((k) => (k === "bedtimes" ? e[k].map(({ id, ...b }) => b) : nz(e[k]))),
        [...e.gone].map((o) => D.indexOf(o)),
        [...e.more.keys()].map((q) => L.indexOf(q)).sort(),
      ]),
    chosen1 = () => chosen(e, D),
    // A part of the form: what is chosen now, and the rest when it is opened.
    part = (id, t, now, ...k) =>
      h(
        "details",
        { "data-id": id },
        h(
          "summary",
          { "data-k": "s" + id },
          h("span", { class: "l" }, t, h("span", { class: "sub brk" }, now)),
        ),
        h("div", { class: "in" }, k),
      ),
    tick = (on, l, small, cb) =>
      h(
        "label",
        { class: "ck" },
        h("input", { type: "checkbox", checked: on, onchange: (x) => (cb(x.target.checked), again()) }),
        h("span", { class: "brk" }, l, small ? h("span", { class: "sub" }, small) : null),
      ),
    beds = () => [
      e.bedtimes.map((b, i) =>
        h(
          "div",
          { class: "bt1", "data-id": "b" + b.id },
          h(
            "div",
            { class: "days", role: "group", "aria-label": "Days of bedtime " + (i + 1) },
            WEEK.map((x) =>
              h(
                "button",
                {
                  type: "button",
                  "aria-pressed": String(b.days.includes(x)),
                  "aria-label": wday(x, "long"),
                  "data-k": `b${b.id}${x}`,
                  onclick: () => {
                    b.days = b.days.includes(x) ? b.days.filter((y) => y !== x) : [...b.days, x].sort();
                    again();
                  },
                },
                wday(x).slice(0, 2),
              ),
            ),
          ),
          h(
            "div",
            { class: "tm" },
            [
              ["from", "From"],
              ["to", "Until"],
            ].map(([k, l]) =>
              fld({
                id: `b${b.id}${k}`,
                label: l,
                type: "time",
                val: b[k],
                oninput: (x) => ((b[k] = x.target.value), again()),
              }),
            ),
            rnd("x", "Remove bedtime " + (i + 1), () => {
              e.bedtimes = e.bedtimes.filter((y) => y !== b);
              again();
              fo("ba");
            }),
          ),
          bedNote(b) ? sub(bedNote(b)) : null,
        ),
      ),
      e.bedtimes.length < limits.bedtimes
        ? sm(
            e.bedtimes.length ? "Add another" : "Add a bedtime",
            () => {
              const l = e.bedtimes[0] ? [5, 6] : [0, 1, 2, 3, 4];
              e.bedtimes.push({ id: ++UID, days: l, from: e.bedtimes[0] ? "22:00" : "21:00", to: "07:00" });
              again();
            },
            { k: "ba" },
          )
        : null,
      sub("No internet between these times. Choose the days on which it starts. ", RUNNING),
    ],
    who1 = () => {
      const on = chosen1(),
        // Where it is now, if that isn't the profile of this form.
        was1 = (o) => {
          const w = e.at.get(o.xs ? o : o.d);
          return w && !samePl(w, e.id ? e.seen : null) ? "Now in " + Pn(w) : "";
        },
        priv = on.filter((o) => private1(o.d ? o.d.mac : o.xs[0])),
        off = e.id && (profOf(e.id) || p);
      return [
        on.map(nameOfDev),
        [
          [...D.filter((o) => !o.d), ...L.map((q) => D.find((o) => o.d === q) || { d: q })].map((o) =>
            tick(
              o.xs ? !e.gone.has(o) : e.more.has(o.d),
              [nameOfDev(o), o.d && mineTag(o.d.ip)],
              [was1(o), foundName(o.d) && "Name found by itself"].filter(Boolean).join(". "),
              (v) => (o.xs ? e.gone[v ? "delete" : "add"](o) : e.more[v ? "set" : "delete"](o.d, o.d)),
            ),
          ),
          off && off.state !== "open" && [...e.more.keys()].some((q) => isMe(q.ip))
            ? sub(B("This is the device you’re using."), ` It loses internet: ${shutWords(off)}.`)
            : null,
          priv.length
            ? sub(
                `${join1(priv.map(nameOfDev))}: private Wi-Fi address. If it changes, the device is back at Everyone. Turn it off for your Wi-Fi on the device.`,
              )
            : null,
        ],
      ];
    },
    sites = () => [
      h(
        "div",
        { class: "inp" },
        fld({ id: "fs", label: "Only for this profile", ph: "school.example", clear: 1, hint: HINT }),
        h(
          "div",
          { class: "b2" },
          [
            ["block", "Block"],
            ["allow", "Allow"],
          ].map(([k, l]) =>
            btn(l, () => {
              const i = $("#fs", d),
                v = site(i.value);
              if (!v) return bad(i, "Enter a web address, like school.example.");
              for (const o of ["allow", "block"]) e[o] = e[o].filter((x) => x !== v);
              if (e.allow.length + e.block.length >= limits.rules)
                return bad(i, `There can’t be more than ${limits.rules} sites.`);
              e[k].push(v);
              i.value = "";
              again();
              i.focus();
            }),
          ),
        ),
      ),
      set(
        ["block", "allow"].flatMap((k) =>
          e[k].map((x) =>
            row(
              x,
              k === "block" ? "Blocked" : "Allowed",
              rnd("x", "Remove " + x, () => {
                e[k] = e[k].filter((y) => y !== x);
                again();
                $("#fs", d).focus();
              }),
              "fs" + x,
            ),
          ),
        ),
      ),
      sub("Allowing a site doesn’t open it during a bedtime or pause."),
    ];
  d = sheet(
    p ? "Edit " + Pn(p) : "New profile",
    p ? "" : "Only the name is needed. The rest can follow later.",
    (x, leave) => {
      const [on, list] = who1(),
        asNew = e.other && !e.common,
        ownSites = e.allow.length + e.block.length;
      return form(
        (el, b) => saveP(e, p, D, el, b, x),
        e.note || putWords(e, chosen1())
          ? note("pw", 1, "warn", [
              e.note,
              putWords(e, chosen1()),
              e.note && e.id && backWords(e, chosen1()),
              e.note && outWords(e, chosen1()),
            ])
          : null,
        fld({ id: "fn", label: "Name", ph: "Kids", val: e.name, max: 64, clear: 1 }),
        h(
          "div",
          { class: "pts" },
          part("fd", "Devices", on.length ? join1(on) : "None yet", list),
          part("fb", "Bedtimes", e.bedtimes.length ? e.bedtimes.map(bedNow).join("; ") : "None", beds()),
          part(
            "fv",
            "Blocked apps and services",
            e.services.length ? join1(e.services.map((s) => serviceName(s, services))) : "None",
            h(
              "div",
              { class: "cks" },
              services.map((s) =>
                tick(e.services.includes(s.id), s.name, "", (v) => {
                  e.services = v ? [...e.services, s.id] : e.services.filter((y) => y !== s.id);
                }),
              ),
            ),
            e.services.map((s) => SIDE[s] && sub(SIDE[s])),
          ),
          part(
            "fq",
            "Search and YouTube",
            [e.safeSearch ? "Safe search on" : "Safe search off", "YouTube " + ytWords(e.youtube)].join(", "),
            set(
              row(
                "Safe search",
                "Google, Bing, DuckDuckGo, Brave, Ecosia, Pixabay",
                tgl(e.safeSearch, "Safe search", () => ((e.safeSearch = !e.safeSearch), again()), "fsf"),
              ),
              row(
                "YouTube",
                "Hides mature videos and all comments",
                sel("YouTube", YT, e.youtube, (v) => ((e.youtube = v), again()), "fy", "lt"),
              ),
            ),
            sub(
              "Other search engines, like Yahoo, Qwant and Yandex, aren’t filtered. Block them under own sites.",
            ),
          ),
          S.help &&
            part(
              "fh",
              "Help page",
              e.helpPause ? "May pause ad blocking" : "May not pause ad blocking",
              set(
                row(
                  "May pause ad blocking for 5 minutes",
                  "The blocklist also protects from malware and phishing. That is off for these 5 minutes too. Limits, bedtimes and sites you blocked stay on.",
                  tgl(
                    e.helpPause,
                    "May pause ad blocking for 5 minutes",
                    () => ((e.helpPause = !e.helpPause), again()),
                    "fhp",
                  ),
                ),
              ),
              helpOn() ? null : sub("The help page is off. You can switch it on under Settings."),
            ),
          part("fo", "Own sites", ownSites ? many(ownSites, "site", "sites") : "None", sites()),
          part(
            "fc",
            "What this can’t do",
            "It makes breaking the rules harder, not impossible",
            set(CANT.map(([a, q]) => row(a, q))),
            sub("The parental controls of the phone or tablet add to this."),
          ),
        ),
        two("Cancel", saveBtn(e, asNew, "main"), leave),
        e.other ? saveBtn(e, !asNew, "wd") : null,
        p && e.id && !e.other ? btn("Delete this profile", removeP(p, x), { cls: "wd lt", k: "fx" }) : null,
      );
    },
    p ? "pe" + p.id : "pn",
    1,
    null,
    () => e.note || snap() !== first,
  );
  first = snap();
}
// `n`: as a new profile, although it was opened as an old one.
const saveBtn = (e, n, cls) =>
  h(
    "button",
    { class: "btn " + cls, "data-n": n ? 1 : null },
    n ? "Save as a new profile" : e.other ? "Replace " + Pn(e.seen) : e.id ? "Save" : "Create",
  );
// The devices that the form shows as chosen. k: their key in e.at.
const chosen = (e, D) => [
  ...D.filter((o) => !e.gone.has(o)).map((o) => ({ ...o, k: o })),
  ...[...e.more.keys()].map((q) => ({ xs: [target(q).mac || target(q).ip], d: q, k: q })),
];
// Who leaves another profile by saving. A new one takes its devices from the one on the blocker, too.
const outWords = (e, on) =>
  profs()
    .map((p) => {
      const a = on.filter((o) => samePl(e.at.get(o.k), p)),
        own = e.id && samePl(p, e.seen);
      return a.length && (!own || e.other)
        ? ` ${own ? "If you save a new one, " : "Then "}${join1(a.map(nameOfDev))} ${a.length > 1 ? "leave" : "leaves"} ${Pn(p)}.`
        : "";
    })
    .join("");
// Who loses the limits if the one on the blocker is replaced by what the form shows.
function backWords(e, on) {
  const a = inProf(e.seen, devices().list).filter((o) => !on.some((q) => same1(o, q)));
  return a.length
    ? ` If you replace it, ${join1(a.map(nameOfDev))} ${a.length === 1 ? "goes" : "go"} back to Everyone, without limits.`
    : "";
}
const bedNow = (b) => (b.days.length && b.from && b.to ? bedWords(b) : "not complete");
const removeP = (p, x) =>
  work("Checking", async () => {
    if (!(await sure("prof"))) return;
    const now = profOf(p.id);
    if (!now || now.name !== p.name)
      return toast(`${Pn(p)} was renamed or deleted elsewhere. Nothing was changed.`, null, 1);
    const n = inProf(now, devices().list).length;
    ask(
      `Delete ${Pn(p)}?`,
      n ? `${many(n, "device goes", "devices go")} back to Everyone, without limits.` : "It has no devices.",
      "Delete",
      async () => {
        // Not with devices that came in while the question was open.
        if (!(await sure("prof"))) return false;
        const q = profOf(p.id);
        if (!q || q.name !== p.name || nz(q.devices) !== nz(now.devices)) {
          toast(
            `${Pn(p)} was changed elsewhere in the meantime. Nothing was deleted. Look at it again.`,
            null,
            1,
          );
          return false;
        }
        const ok = await tellP("/remove", { id: p.id, was: p.name }, Pn(p) + " is deleted");
        if (ok) x();
        return ok;
      },
      "fx",
      1,
    );
  });
// What was changed there: `b` is how it was.
function diff1(b, a) {
  const L = devices().list,
    A = inProf(a, L),
    D = inProf(b, L),
    less = (x, y) => x.filter((q) => !y.includes(q)),
    not = (x, y) => x.filter((o) => !y.some((q) => same1(o, q))).map(nameOfDev),
    say1 = (x, one, more, end) =>
      x.length &&
      `${join1(x.length > 5 ? [...x.slice(0, 4), x.length - 4 + " more"] : x)} ${x.length > 1 ? more : one} ${end}`,
    apps = (x, y) => PR.services.filter((s) => x.includes(s.id) && !y.includes(s.id)).map((s) => s.name),
    beds = a.bedtimes.map(bedWords);
  return [
    say1(apps(a.services, b.services), "is", "are", "blocked"),
    say1(apps(b.services, a.services), "isn’t", "aren’t", "blocked any more"),
    a.safeSearch !== b.safeSearch && "safe search is " + (a.safeSearch ? "on" : "off"),
    !a.helpPause !== !b.helpPause &&
      `its devices ${a.helpPause ? "may" : "may not"} pause ad blocking on the help page`,
    a.youtube !== b.youtube && "YouTube is " + ytWords(a.youtube),
    nz(a.bedtimes) !== nz(b.bedtimes) &&
      (beds.length ? `${beds.length > 1 ? "bedtimes" : "bedtime"}: ${join1(beds)}` : "there are no bedtimes"),
    say1(less(a.block, b.block), "is", "are", "blocked"),
    say1(less(a.allow, b.allow), "is", "are", "allowed"),
    // Not once more for a site that is on the other side now.
    say1(less(b.block, [...a.block, ...a.allow]), "isn’t", "aren’t", "blocked any more"),
    say1(less(b.allow, [...a.block, ...a.allow]), "isn’t", "aren’t", "allowed any more"),
    say1(not(A, D), "was", "were", "added"),
    say1(not(D, A), "was", "were", "removed"),
  ].filter(Boolean);
}
// The note stands at the top of the form. A message would lie on the buttons.
function toTop() {
  const d = $$("dialog[open]").at(-1);
  toastBox().replaceChildren();
  if (d) $("h2", d).focus();
}
// Somebody has put chosen devices into another profile than the form shows: true, and it says which.
// Saving again is a decision then. to: the profile that is changed; who is in it already is fine.
function elsewhere(e, on, to, name) {
  const X = on.filter((o) => !samePl(place(o), e.at.get(o.k)) && !(to && samePl(place(o), to)));
  if (!X.length) return false;
  e.look(on);
  e.put = { ks: X.map((o) => o.k), name };
  toTop();
  return true;
}
// The words for that, for those that are still ticked.
function putWords(e, on) {
  const X = e.put ? on.filter((o) => e.put.ks.includes(o.k)) : [],
    P = [...new Set(X.map((o) => e.at.get(o.k)))];
  return X.length
    ? [
        e.note && " ",
        B(P.map((p) => isIn(X.filter((o) => e.at.get(o.k) === p).map(nameOfDev), p)).join(". ") + "."),
        ` Nothing was saved. Save again to move ${X.length > 1 ? "them" : "it"} to “${e.put.name}”.`,
      ]
    : null;
}
// The profile isn't any more what this form began with. now: how it is, or nothing. Saving again is a
// decision then, and everything that is shown is sent.
function clash(e, D, now) {
  e.all = 1;
  e.put = null;
  e.look(chosen(e, D));
  toTop();
  if (!now) {
    Object.assign(e, { id: 0, other: 0 });
    e.note = [B("This profile was deleted elsewhere."), " Nothing was saved. Save again to create it anew."];
    return;
  }
  const what = diff1(e.seen, now),
    N = inProf(now, devices().list);
  // Numbers are used again: with another name it can be a new one that has nothing to do with this.
  e.other ||= now.name !== e.was;
  e.common = D.some((o) => N.some((q) => same1(o, q)));
  Object.assign(e, { was: now.name, seen: now });
  e.note = e.other
    ? [
        B(`This profile is ${Pn(now)} now.`),
        " Someone renamed it, or it is another profile. Nothing was saved.",
      ]
    : [
        B(`${Pn(now)} was changed elsewhere in the meantime.`),
        what.length ? ` There: ${what.join("; ")}.` : "",
        " Nothing was saved. Save again to replace that with what is shown here.",
      ];
}
async function saveP(e, p, D, el, b, x) {
  const name = el.fn.value.trim(),
    open = (id) => {
      const q = $(`dialog[open] [data-id=${id}]`);
      if (q) q.open = true;
    };
  if (!name) return bad(el.fn, "Give the profile a name.");
  if ([...name].length > 32) return bad(el.fn, "Use up to 32 characters.");
  if (e.bedtimes.some((q) => !(q.days.length && q.from && q.to))) {
    open("fb");
    return toast("A bedtime needs at least one day, a start and an end.", null, 1);
  }
  if (el.fs.value.trim()) {
    open("fo");
    return bad(el.fs, "Choose “Block” or “Allow” for this site, or clear the field.");
  }
  const anew = !e.id || !!b.dataset.n;
  return busy(b, "Saving", async () => {
    const all = {
        name,
        services: e.services,
        safeSearch: e.safeSearch,
        // Older firmware doesn't know it.
        ...(S.help && { helpPause: e.helpPause }),
        youtube: e.youtube,
        bedtimes: e.bedtimes.map(({ days, from, to }) => ({ days, from, to })),
        allow: e.allow,
        block: e.block,
      },
      out = {},
      devs = e.gone.size || e.more.size || e.all;
    for (const k in all) if (!p || e.all || nz(all[k]) !== nz(p[k])) out[k] = all[k];
    // These two only come together.
    if (out.allow || out.block) Object.assign(out, { allow: e.allow, block: e.block });
    // How it is now, and who has which address.
    if ((e.id || devs) && !(await sure(...(devs ? ["live", "prof"] : ["prof"])))) return;
    const now = profOf(e.id);
    if (
      !anew &&
      (!now ||
        now.name !== e.was ||
        [...Object.keys(out), e.all && "devices"].some((k) => k && nz(now[k]) !== nz(e.seen[k])))
    )
      return clash(e, D, now);
    if (devs) {
      for (const q of e.more.keys()) if (await moved(q)) return;
      const L = devices().list,
        on = chosen(e, D),
        more = on.filter((o) => e.more.has(o.k));
      if (elsewhere(e, e.all || !e.id ? on : more, !anew && now, name)) return;
      // Without a decision about all of it, devices that were added elsewhere stay.
      const out1 = [...e.gone, ...more];
      out.devices = (e.all ? D : inProf(now || { devices: [] }, L))
        .filter((o) => !out1.some((q) => same1(o, q)))
        .concat(more)
        .flatMap((o) => o.xs);
    }
    if (!anew) Object.assign(out, { id: e.id, was: e.was });
    const r = await post("/api/profiles", JSON.stringify(out));
    LAST.prof = 0;
    await settle(r);
    if (r.ok && !r.bad) {
      x();
      return toast(anew ? `“${name}” is ready` : "Saved");
    }
    // Changed in the moment between.
    if (!anew && (r.status === 404 || /^this profile was/.test(r.text)) && !REFUSED.has("prof"))
      clash(e, D, profOf(e.id));
  });
}
// ---- in the device list
// p: the profile that was chosen, as it was shown; its number may mean another one by now. from: the one
// that was shown before.
async function moveTo(d, id, p, from, sure1) {
  if (+id && !p) return draw();
  if (p && p.state !== "open" && isMe(d.ip) && !sure1) {
    ask(
      "Move your own device?",
      `This is the device you’re using. ${Pn(p)} has no internet now: ${shutWords(p)}.`,
      "Move it",
      () => moveTo(d, id, p, from, 1),
      "pr" + d.ip,
    );
    return draw();
  }
  if (!(await sure("live", "prof")) || (await moved(d))) return draw();
  const now = listed(d);
  if (!samePl(now, from) && !(now && samePl(now, p))) {
    draw();
    return toast(`${isIn([label(d.ip)], now)}. Nothing was changed. Choose again to move it.`, null, 1);
  }
  const r = await tell("/api/profiles/device", d, { id, ...(p && { was: p.name }) });
  LAST.prof = 0;
  await settle(r);
  if (r.ok && !r.bad) toast(plain(r.text));
  draw();
}
const profRow = (d, P = profs(), from = listed(d)) =>
  P.length
    ? row(
        "Profile",
        from ? "" : "No limits",
        fixed1() || follows()
          ? (from || { name: "Everyone" }).name
          : sel(
              "Profile of " + label(d.ip),
              [[0, "Everyone"], ...P.map((p) => [p.id, p.name])],
              from ? from.id : 0,
              (v) =>
                moveTo(
                  d,
                  v,
                  P.find((p) => p.id === +v),
                  from,
                ),
              "pr" + d.ip,
              "lt",
            ),
      )
    : null;
