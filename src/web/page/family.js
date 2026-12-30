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
  await settle(r, good);
  return r.ok && !r.bad;
}
// "Sun to Thu", "Sat and Sun", "Every day"
function dayWords(d) {
  if (d.length === 7) return "Every day";
  const first = d.filter((x) => !d.includes((x + 6) % 7));
  if (first.length === 1 && d.length > 2) return `${wday(first[0])} to ${wday(first[0] + d.length - 1)}`;
  return join1(WEEK.filter((x) => d.includes(x)).map((x) => wday(x)));
}
const bedWords = (b) => `${dayWords(b.days)}, ${ti(b.from)} to ${ti(b.to)}`;
// When the next bedtime starts, by the blocker's clock: "21:00", "tomorrow 21:00", "Sun 21:00".
function nextBed(p) {
  const now = PR.clock && stampMs(S.now);
  if (!now) return "";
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
// Which devices are in a profile: {x: as it is stored, d: the device in the list, if it is known}
const inProf = (p, L) =>
  p.devices.map((x) => ({
    x,
    d: L.find((d) => x === d.ip || (d.mac && d.key !== "ip" && x === d.mac)),
  }));
const nameOfDev = ({ x, d }) => (d ? label(d.ip) : x);

// ---- pausing
// During a bedtime only a pause that lasts longer changes anything, so that is what is offered then.
const pauseP = (p) => {
  const mine = inProf(p, devices().list).some((o) => o.d && isMe(o.d.ip)),
    bed = p.bedtime,
    from = bed ? Math.max(0, Math.ceil((bed.until * 1000 - nowMs()) / 6e4)) : 0,
    go1 = (minutes, x) =>
      work("Pausing", async () => {
        if (await tellP("/pause", { id: p.id, was: p.name, minutes })) x();
      });
  sheet(
    bed ? `Keep ${Pn(p)} offline after the bedtime?` : `Pause the internet of ${Pn(p)}`,
    [
      bed ? `The bedtime lasts${til(bed) || " on"}. A pause can last longer. ` : "",
      mine ? ["The ", B("device you’re using"), " is one of them. It loses internet too."] : "",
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
                    ["Until morning", tillMorning() / 60],
                  ]
              )
                .filter((q) => q[1] <= 10080)
                .map(([l, m]) =>
                  h(
                    "button",
                    { type: "button", class: "btn two", onclick: go1(m, x) },
                    l,
                    h("span", { class: "sub" }, "until " + clk(nowMs() + m * 6e4)),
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
  work("Resuming", () => tellP("/pause", { id: p.id, was: p.name, minutes: 0 }, resumed(p)));
// Ending a pause during a bedtime changes nothing yet, and that has to be said.
const resumed = (p) =>
  p.bedtime
    ? `The pause is over, but it is bedtime for ${Pn(p)}${til(p.bedtime)}.`
    : `${Pn(p)} has internet again`;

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
          : join1(p.services.map(serviceName))) + " blocked",
      p.safeSearch && "safe search",
      p.youtube !== "any" && !p.services.includes("youtube") && "YouTube " + ytWords(p.youtube),
    ].filter(Boolean);
  return h(
    "section",
    { class: "card pf " + cls, "data-id": "pf" + p.id },
    head(
      p.name,
      fixed1() ? null : sm("Edit", () => editP(p), { k: "pe" + p.id, l: "Edit the profile " + p.name }),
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
                btn(p.bedtime ? "End the pause" : "Resume", endPause(p), {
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
const serviceName = (id) => (PR.services.find((s) => s.id === id) || { name: id }).name;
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
            acts(P.length < PR.limits.profiles ? newBtn() : sub("There can’t be more than 8 profiles.")),
          )
        : card(
            "all lim",
            head("Limits for some devices"),
            say(
              "Make a profile for the children’s devices, for example: with bedtimes, blocked apps and safe search. All other devices stay as they are.",
            ),
            acts(newBtn()),
          ),
  ];
}
const damagedP = () =>
  note(
    "pd",
    0,
    "warn",
    [
      B("Not all saved profiles could be read,"),
      " so limits may be missing. The ones below apply. Restart the blocker first, under Settings. If that doesn’t help, start again with these.",
    ],
    sm(
      "Start again",
      () =>
        ask(
          "Start again with these profiles?",
          "What can’t be read is lost. Check the limits and devices afterwards.",
          "Start again",
          () => tellP("/reset", {}, "Check the limits and devices now"),
          "pz",
          1,
        ),
      { k: "pz" },
    ),
  );

// ---- making and changing one. e: what is chosen; only what differs from p is sent, so a change made
// elsewhere meanwhile stays.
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
    e = {
      id: p && p.id,
      was: p && p.name,
      name: "",
      services: [],
      safeSearch: false,
      youtube: "any",
      allow: [],
      block: [],
      ...p,
      bedtimes: ((p && p.bedtimes) || []).map((b) => ({ ...b, id: ++UID })),
      gone: new Set(), // stored addresses that were unticked
      more: new Map(), // devices that were ticked
    },
    D = p ? inProf(p, L) : [];
  let d;
  const again = () => d._live(),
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
            { class: "days", role: "group", "aria-label": "Evenings of bedtime " + (i + 1) },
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
        ),
      ),
      e.bedtimes.length < PR.limits.bedtimes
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
      sub("No internet between these times. Choose the evenings on which it starts. ", RUNNING),
    ],
    who1 = () => {
      const on = [...D.filter((o) => !e.gone.has(o.x)), ...[...e.more.values()].map((q) => ({ d: q }))],
        priv = on.filter((o) => private1(o.d ? o.d.mac : o.x));
      return [
        on.map(nameOfDev),
        [
          [...D.filter((o) => !o.d), ...L.map((q) => D.find((o) => o.d === q) || { d: q })].map((o) =>
            tick(
              o.x ? !e.gone.has(o.x) : e.more.has(o.d),
              [nameOfDev(o), o.d && mineTag(o.d.ip)],
              !o.x && o.d.profile && profOf(o.d.profile) ? "Now in " + Pn(profOf(o.d.profile)) : "",
              (v) => (o.x ? e.gone[v ? "delete" : "add"](o.x) : e.more[v ? "set" : "delete"](o.d, o.d)),
            ),
          ),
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
              if (e.allow.length + e.block.length >= PR.limits.rules)
                return bad(i, `There can’t be more than ${PR.limits.rules} sites.`);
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
    (x) => {
      const [on, list] = who1(),
        ownSites = e.allow.length + e.block.length;
      return form(
        (el, b) => saveP(e, p, D, el, b, x),
        e.note ? note("pw", 1, "warn", e.note) : null,
        fld({ id: "fn", label: "Name", ph: "Kids", val: e.name, max: 64, clear: 1 }),
        h(
          "div",
          { class: "pts" },
          part("fd", "Devices", on.length ? join1(on) : "None yet", list),
          part("fb", "Bedtimes", e.bedtimes.length ? e.bedtimes.map(bedNow).join("; ") : "None", beds()),
          part(
            "fv",
            "Blocked apps and services",
            e.services.length ? join1(e.services.map(serviceName)) : "None",
            h(
              "div",
              { class: "cks" },
              PR.services.map((s) =>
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
          part("fo", "Own sites", ownSites ? many(ownSites, "site", "sites") : "None", sites()),
          part(
            "fc",
            "What this can’t do",
            "It makes breaking the rules harder, not impossible",
            set(CANT.map(([a, q]) => row(a, q))),
            sub("The parental controls of the phone or tablet add to this."),
          ),
        ),
        two("Cancel", submit(p ? "Save" : "Create"), x),
        p ? btn("Delete this profile", () => (x(), removeP(p, D.length)), { cls: "wd lt", k: "fx" }) : null,
      );
    },
    p ? "pe" + p.id : "pn",
    1,
  );
}
const bedNow = (b) => (b.days.length && b.from && b.to ? bedWords(b) : "not complete");
const removeP = (p, n) =>
  ask(
    `Delete ${Pn(p)}?`,
    n ? `${many(n, "device goes", "devices go")} back to Everyone, without limits.` : "It has no devices.",
    "Delete",
    () => tellP("/remove", { id: p.id, was: p.name }, Pn(p) + " is deleted"),
    "pe" + p.id,
    1,
  );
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
    return toast("A bedtime needs at least one evening, a start and an end.", null, 1);
  }
  if (el.fs.value.trim()) {
    open("fo");
    return bad(el.fs, "Choose “Block” or “Allow” for this site, or clear the field.");
  }
  return busy(b, "Saving", async () => {
    const all = {
        name,
        services: e.services,
        safeSearch: e.safeSearch,
        youtube: e.youtube,
        bedtimes: e.bedtimes.map(({ days, from, to }) => ({ days, from, to })),
        allow: e.allow,
        block: e.block,
      },
      out = {},
      same = (k) => p && !e.all && JSON.stringify(all[k]) === JSON.stringify(p[k]);
    for (const k in all) if (!same(k)) out[k] = all[k];
    // These two only come together.
    if (out.allow || out.block) Object.assign(out, { allow: e.allow, block: e.block });
    if (e.gone.size || e.more.size || e.all) {
      // Who has which address, and which devices are in it by now.
      if (!(await sure("live", "prof"))) return;
      for (const q of e.more.values()) if (await moved(q)) return;
      const now = !e.all && profOf(e.id);
      out.devices = [
        ...new Set([
          ...(now ? now.devices : D.map((o) => o.x)).filter((q) => !e.gone.has(q)),
          ...[...e.more.values()].map((q) => target(q).mac || target(q).ip),
        ]),
      ];
    }
    if (e.id) Object.assign(out, { id: e.id, was: e.was });
    const r = await post("/api/profiles", JSON.stringify(out));
    LAST.prof = 0;
    await settle(r);
    if (r.ok && !r.bad) {
      x();
      return toast(p ? "Saved" : `“${name}” is ready`);
    }
    // Changed or removed in another browser: what is typed stays, and saving again is a decision.
    if (r.status !== 404 && !/^this profile was/.test(r.text)) return;
    const now = profOf(e.id);
    e.all = 1;
    if (now) {
      e.was = now.name;
      e.note = [
        B(`This profile was changed elsewhere and is ${Pn(now)} now.`),
        " Nothing was saved. Save again to replace it with what is shown here.",
      ];
    } else {
      e.id = 0;
      e.note = [B("This profile was deleted elsewhere."), " Save again to create it anew."];
    }
  });
}
// ---- in the device list
async function moveTo(d, id) {
  const p = profOf(+id);
  if (!(await whoNow(d)) || (await moved(d))) return draw();
  const r = await tell("/api/profiles/device", d, { id, ...(p && { was: p.name }) });
  LAST.prof = 0;
  await settle(r);
  if (r.ok && !r.bad) toast(plain(r.text));
  draw();
}
const profRow = (d) =>
  profs().length
    ? row(
        "Profile",
        d.profile ? "" : "No limits",
        fixed1()
          ? (profOf(d.profile) || { name: "Everyone" }).name
          : sel(
              "Profile of " + label(d.ip),
              [[0, "Everyone"], ...profs().map((p) => [p.id, p.name])],
              d.profile || 0,
              (v) => moveTo(d, v),
              "pr" + d.ip,
              "lt",
            ),
      )
    : null;
