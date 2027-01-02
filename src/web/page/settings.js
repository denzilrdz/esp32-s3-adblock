// Settings. What needs a restart waits in ED (parts.js) for the bar at the bottom.
// Time zones: name | rule for the blocker | the same in a browser. The first match wins.
const TZ = `
(UTC) Coordinated Universal Time|UTC0|UTC Etc/UTC
(UTC−10) Honolulu|HST10|Pacific/Honolulu
(UTC−09) Anchorage|AKST9AKDT,M3.2.0,M11.1.0|America/Anchorage
(UTC−08) Los Angeles, Vancouver|PST8PDT,M3.2.0,M11.1.0|America/Los_Angeles America/Vancouver
(UTC−07) Denver|MST7MDT,M3.2.0,M11.1.0|America/Denver America/Edmonton
(UTC−07) Phoenix|MST7|America/Phoenix
(UTC−06) Chicago|CST6CDT,M3.2.0,M11.1.0|America/Chicago America/Winnipeg
(UTC−06) Mexico City|CST6|America/Mexico_City
(UTC−05) New York, Toronto|EST5EDT,M3.2.0,M11.1.0|America/New_York America/Toronto America/Detroit
(UTC−05) Bogotá, Lima|<-05>5|America/Bogota America/Lima
(UTC−04) Halifax|AST4ADT,M3.2.0,M11.1.0|America/Halifax
(UTC−04) Caracas, La Paz|<-04>4|America/Caracas America/La_Paz
(UTC−04) Santiago|<-04>4<-03>,M9.1.6/24,M4.1.6/24|America/Santiago
(UTC−03:30) St. John's|NST3:30NDT,M3.2.0,M11.1.0|America/St_Johns
(UTC−03) São Paulo, Buenos Aires|<-03>3|America/Sao_Paulo America/Argentina/Buenos_Aires America/Montevideo
(UTC−01) Azores|<-01>1<+00>,M3.5.0/0,M10.5.0/1|Atlantic/Azores
(UTC+00) London|GMT0BST,M3.5.0/1,M10.5.0|Europe/London
(UTC+00) Dublin|IST-1GMT0,M10.5.0,M3.5.0/1|Europe/Dublin
(UTC+00) Lisbon|WET0WEST,M3.5.0/1,M10.5.0|Europe/Lisbon
(UTC+01) Berlin, Paris, Rome, Madrid, Amsterdam|CET-1CEST,M3.5.0,M10.5.0/3|Europe/Berlin Europe/Paris Europe/Rome Europe/Madrid Europe/Amsterdam Europe/Brussels Europe/Vienna Europe/Zurich Europe/Stockholm Europe/Oslo Europe/Copenhagen Europe/Warsaw Europe/Prague Europe/Budapest
(UTC+01) Lagos|WAT-1|Africa/Lagos
(UTC+02) Athens, Kyiv, Helsinki, Bucharest|EET-2EEST,M3.5.0/3,M10.5.0/4|Europe/Athens Europe/Kyiv Europe/Kiev Europe/Helsinki Europe/Bucharest Europe/Sofia
(UTC+02) Cairo|EET-2EEST,M4.5.5/0,M10.5.4/24|Africa/Cairo
(UTC+02) Johannesburg|SAST-2|Africa/Johannesburg
(UTC+02) Jerusalem|IST-2IDT,M3.4.4/26,M10.5.0|Asia/Jerusalem
(UTC+03) Moscow|MSK-3|Europe/Moscow
(UTC+03) Istanbul, Riyadh|<+03>-3|Europe/Istanbul Asia/Riyadh Asia/Qatar Asia/Baghdad
(UTC+03) Nairobi|EAT-3|Africa/Nairobi
(UTC+03:30) Tehran|<+0330>-3:30|Asia/Tehran
(UTC+04) Dubai|<+04>-4|Asia/Dubai Asia/Muscat
(UTC+04:30) Kabul|<+0430>-4:30|Asia/Kabul
(UTC+05) Karachi|PKT-5|Asia/Karachi
(UTC+05:30) India|IST-5:30|Asia/Kolkata Asia/Calcutta
(UTC+05:30) Colombo|<+0530>-5:30|Asia/Colombo
(UTC+05:45) Kathmandu|<+0545>-5:45|Asia/Kathmandu
(UTC+06) Dhaka|<+06>-6|Asia/Dhaka
(UTC+06:30) Yangon|<+0630>-6:30|Asia/Yangon
(UTC+07) Bangkok, Ho Chi Minh City|<+07>-7|Asia/Bangkok Asia/Ho_Chi_Minh
(UTC+07) Jakarta|WIB-7|Asia/Jakarta
(UTC+08) Beijing, Shanghai, Taipei|CST-8|Asia/Shanghai Asia/Taipei
(UTC+08) Hong Kong|HKT-8|Asia/Hong_Kong
(UTC+08) Singapore, Kuala Lumpur|<+08>-8|Asia/Singapore Asia/Kuala_Lumpur
(UTC+08) Manila|PST-8|Asia/Manila
(UTC+08) Perth|AWST-8|Australia/Perth
(UTC+09) Seoul|KST-9|Asia/Seoul
(UTC+09) Tokyo|JST-9|Asia/Tokyo
(UTC+09:30) Darwin|ACST-9:30|Australia/Darwin
(UTC+09:30) Adelaide|ACST-9:30ACDT,M10.1.0,M4.1.0/3|Australia/Adelaide
(UTC+10) Brisbane|AEST-10|Australia/Brisbane
(UTC+10) Sydney, Melbourne|AEST-10AEDT,M10.1.0,M4.1.0/3|Australia/Sydney Australia/Melbourne Australia/Canberra
(UTC+12) Auckland|NZST-12NZDT,M9.5.0,M4.1.0/3|Pacific/Auckland`
  .trim()
  .split("\n")
  .map((l) => l.split("|"));
// The entry for the browser's own zone. A place that isn't in the table gets one with the same clock,
// compared over this year, summer time included.
function myZone() {
  let me;
  try {
    me = Intl.DateTimeFormat().resolvedOptions().timeZone;
  } catch {}
  const exact = TZ.find((z) => z[2].split(" ").includes(me));
  if (exact || !me) return exact;
  const y = new Date().getFullYear(),
    clock = (zone) => {
      const f = new Intl.DateTimeFormat("en-GB", { timeZone: zone, dateStyle: "short", timeStyle: "short" });
      return Array.from({ length: 26 }, (_, i) => f.format(Date.UTC(y, 0, 5 + i * 14, 12))).join();
    };
  try {
    const mineIs = clock(me);
    return TZ.find((z) => {
      try {
        return clock(z[2].split(" ")[0]) === mineIs;
      } catch {}
    });
  } catch {}
}
function useMyZone(b) {
  const z = myZone();
  if (!z)
    return toast("Your time zone isn’t in the list. Choose it in Settings under Technical details.", null, 1);
  return busy(b, "Saving", async () => {
    const r = await act("/api/config", { tz: z[1] });
    if (!r.ok || r.bad) return;
    if (CF) CF.tz = z[1];
    delete ED.tz;
    toast("The blocker uses your time zone now");
    await fresh("hist");
  });
}

const mb = (n) => n1.format(n / 1048576) + " MB",
  // The blocker says itself when it is weak, by the mean of some minutes. Older ones don't.
  signal = (r = S.rssi, w = S.wifi) =>
    (w ? w.weak : r < -80) ? "Weak" : r >= -60 ? "Strong" : r >= -70 ? "Good" : "Fair",
  sw = (key, l, n) =>
    row(
      l,
      n,
      tgl(cur(key), l, () => edit(key, !cur(key)), "g" + key),
    ),
  pick = (key, l, n, x) =>
    row(
      l,
      n,
      sel(l, x, cur(key), (v) => edit(key, v), "s" + key, "lt"),
    ),
  dl = (...x) =>
    h(
      "dl",
      { class: "kv" },
      x
        .filter((a) => a && a[1] != null && a[1] !== "")
        .map(([a, b]) => h("div", {}, h("dt", {}, a), h("dd", { class: "brk" }, b))),
    );

function healthCard() {
  const I = issues();
  return card(
    "x7",
    head("Health"),
    I.length
      ? big(I.length, h("small", {}, I.length > 1 ? "things to look at" : "thing to look at"))
      : big("Healthy", pill("g", "ok", "No problems")),
    say("Running for ", B(span(S.uptimeSec)), " without a restart."),
    I.length
      ? h(
          "ul",
          { class: "set" },
          I.map((c) => {
            const [t, x, b] = issWords(c);
            return row(t, x, fixBtn(c, b), "is" + c);
          }),
        )
      : null,
    fill(),
    h(
      "div",
      { class: "three tn" },
      [
        ["Memory free", mb(S.psram)],
        HL && HL.fsUsedPct != null && !noStore()
          ? ["Storage free", 100 - HL.fsUsedPct + "%"]
          : ["Temperature", S.temp + " °C"],
        ["Wi-Fi signal", signal()],
      ].map(([a, b]) => h("div", {}, h("span", {}, a), h("b", {}, b))),
    ),
  );
}
// The notes of every version that is newer than this one, or else of this one. They come as plain text
// (tools/make_changes_json.py); ** is bold.
async function whatsNew() {
  const u = UP,
    bold = (t) => t.split("**").map((x, i) => (i % 2 ? B(x) : x)),
    gone = () => !S || st.v !== "settings"; // the session has ended, or another page is open
  let notes = [];
  try {
    const r = await fetch(S.updateUrl + "changes.json", {
      cache: "no-store",
      signal: AbortSignal.timeout(15000),
    });
    const all = (await r.json()).versions;
    if (gone()) return;
    notes = all
      .filter(({ version: v }) => (u.state === "latest" ? v === S.version : newer(v, S.version)))
      .map((v) => [
        h("h3", {}, "Version " + v.version),
        sub(ds.format(new Date(v.date))),
        v.text.map((x) =>
          Array.isArray(x)
            ? h(
                "ul",
                {},
                x.map((y) => h("li", {}, bold(y))),
              )
            : x.h
              ? h("h4", {}, x.h)
              : h("p", {}, bold(x)),
        ),
      ]);
  } catch {
    if (gone()) return;
  }
  sheet(
    "What’s new",
    notes.length ? "" : "The notes can’t be shown here right now.",
    (x) => [
      notes.length
        ? h("div", { class: "wn", tabindex: 0, role: "group", "aria-label": "Notes" }, notes)
        : null,
      h(
        "div",
        { class: "g" },
        h("a", { class: "btn", href: u.release, target: "_blank", rel: "noopener noreferrer" }, "On GitHub"),
        btn("Close", x, { cls: "main" }),
      ),
    ],
    "wn",
  );
}
function updateCard() {
  const u = UP || { state: "asking" },
    fresh1 = u.state === "new",
    again = (cls) => btn("Check again", work("Checking", checkUpdate), { cls, k: "uc" });
  return card(
    "x5 c-in upc",
    head("Update"),
    big(
      h("span", {}, fresh1 ? u.version : S.version),
      u.release ? sm("What’s new", work("Loading", whatsNew), { cls: "gh1", k: "wn" }) : null,
    ),
    say(
      {
        asking: "Looking for a newer version…",
        failed: [B("Couldn’t check for updates."), " This needs internet on the device you’re using."],
        latest: [B("This is the newest version."), u.at ? ` Checked at ${clk(u.at)}.` : ""],
        new: [B("A new version is ready."), ` You have ${S.version}. Your settings stay.`],
        cable: [
          B(`Version ${u.version} is out,`),
          ` but it can’t be installed directly from ${S.version}. What’s new says what to do.`,
        ],
      }[u.state],
      fresh1 && keep("undone") === u.version
        ? " It was undone last time because it didn’t start properly."
        : null,
    ),
    S.signedUpdates === false
      ? sub("This version was built without signing keys, so it can’t check who made an update.")
      : null,
    fill(),
    acts(
      fresh1
        ? btn("Install", () => getUpdate("ui"), { cls: "main inv", k: "ui" })
        : u.state === "asking"
          ? null
          : again("main inv"),
      fileBtn("Use a file", "gh1", "uf"),
    ),
  );
}
const looks = () =>
  card(
    "x6",
    h("span", { id: "look" }),
    head("Appearance"),
    say("Only for this browser. Everyone at home can pick their own."),
    h(
      "ul",
      { class: "set" },
      row(
        "Accent",
        null,
        h(
          "span",
          { class: "sel btn pal" },
          h("span", { class: "sp", "aria-hidden": "true" }),
          h(
            "select",
            { "aria-label": "Accent", "data-k": "pal", onchange: (e) => look("pal", e.target.value) },
            PAL.map(([k, n, a, b]) =>
              h("option", { value: k, style: `--c:${a};--d:${b}`, selected: pal() === k }, n),
            ),
          ),
          ic("down"),
        ),
      ),
      h(
        "li",
        { class: "wrap" },
        "Light or dark",
        seg("Light or dark", TH, RT.dataset.theme, (v) => look("theme", v), "lk"),
      ),
    ),
  );
const privacyCard = () =>
  card(
    "x6",
    head("Privacy"),
    say("What the blocker remembers about who asked for what."),
    copied(),
    lock(
      h(
        "div",
        { class: "sg" },
        seg(
          "Activity log",
          [
            ["full", "Everything"],
            ["anon", "No devices"],
            ["off", "Nothing"],
          ],
          CF.qlog,
          (v) => setLog(v),
          "lv",
        ),
      ),
    ),
    h(
      "p",
      { class: "sub gap" },
      {
        full: "Names and devices, kept until a restart.",
        anon: "Names only, without the device.",
        off: "The activity page stays empty.",
      }[CF.qlog],
    ),
    h(
      "ul",
      { class: "set" },
      CF.qlog === "off"
        ? null
        : row(
            "Stored activity",
            "Removes all of it now",
            sm("Clear", () => clearLog("cl2"), { k: "cl2", l: "Clear the activity" }),
          ),
      CF.find_names === undefined
        ? null
        : lock(
            now2(
              "find_names",
              "Find names of devices",
              "Devices without a name from you show what they call themselves, and a guess of what they are. Nothing of this goes to the internet. Switching this off forgets it.",
              null,
              "Names appear little by little",
              "Switched off. What it found is gone. Once it is on again, names come back little by little.",
            ),
          ),
    ),
  );
// A setting that holds at once, without the bar for saving.
let SAVING = 0;
async function setNow(k, v, ...good) {
  if (SAVING) {
    draw(); // a list to choose from shows the old choice again
    return toast("One moment, your last change is still being saved.", null, 0, 1);
  }
  const was = CF[k];
  SAVING = 1;
  CF[k] = v;
  draw();
  try {
    const r = await act("/api/config", { [k]: typeof v === "boolean" ? +v : v });
    if (r.ok && !r.bad) return toast(...good);
    if (!CF) return;
    CF[k] = was;
    draw();
    // Without an answer it may have been saved all the same: what holds is what the blocker says.
    await fresh("conf");
  } finally {
    SAVING = 0;
  }
}
// A switch of that kind. on: the question before it is switched on, and what is said afterwards. gone: said
// after switching off if that can't be undone.
const now2 = (k, l, n, on, good, gone) =>
  row(
    l,
    n,
    tgl(
      CF[k],
      l,
      () =>
        CF[k]
          ? setNow(k, false, gone || "Switched off", gone ? null : () => setNow(k, true, good))
          : !on
            ? setNow(k, true, good)
            : ask(on[0], on[1], "Turn on", () => void setNow(k, true, good), "g" + k),
      "g" + k,
    ),
  );
const protectCard = () => {
  if (CF.cname === undefined) return null;
  const n = (S.dns || {}).disguised,
    m = S.dns.rebind;
  return card(
    "x6",
    head("Protection"),
    copied(),
    lock(
      h(
        "ul",
        { class: "set top0" },
        now2(
          "cname",
          "Block disguised trackers",
          [
            "Some sites hide a tracker behind a name of their own. The blocker looks where a name leads, and blocks it if that is blocked. If a site stops working, allow its name under Activity.",
            CF.cname && n ? h("span", { class: "gap" }, `${f(n)} stopped since the last start.`) : null,
          ],
          null,
          "Disguised trackers are blocked",
        ),
        now2(
          "rebind",
          "Refuse names that point into your home",
          [
            "A website can use a name that points into your home to reach your router or other devices through your browser. The blocker can refuse such names.",
            CF.rebind && m ? h("span", { class: "gap" }, `${f(m)} refused since the last start.`) : null,
          ],
          [
            "Refuse names that point into your home?",
            [
              "A home server with a public name, fritz.box, and some programs that reach themselves over a public name, such as Dropbox or MEGA, ",
              B("stop working until you allow their names"),
              ". Your redirects, names such as nas.home or nas.lan, Plex and Synology’s direct QuickConnect go on working. Sites you allow aren’t checked. Pausing the blocker doesn’t switch this off.",
            ],
          ],
          "Names that point into your home are refused",
        ),
      ),
    ),
  );
};
async function setLog(v, sure) {
  const was = CF.qlog;
  if (v === was) return;
  const levels = ["off", "anon", "full"];
  if (!sure && levels.indexOf(v) < levels.indexOf(was))
    return ask(
      v === "off" ? "Store nothing?" : "Store no devices?",
      "This removes the activity that is stored now.",
      "Change",
      () => setLog(v, 1),
      "lv" + was,
    );
  CF.qlog = v;
  draw();
  const r = await act("/api/config", { qlog: v });
  if (!r.ok || r.bad) {
    if (CF) CF.qlog = was;
    return draw();
  }
  Object.assign(LG, { rows: [], reset: null });
  JB = null;
  if (v !== "full") st.dev = "";
  fresh("hist", "log");
}

// ---- DNS provider
const PRO = { cloudflare: "Cloudflare", quad9: "Quad9", custom: "Your own", none: "None" };
// "quad9-dot-2" is what the blocker calls Quad9's second address.
const proName = (n) => PRO[n.split("-")[0]] || n;
// The last answer times as a small line.
const trend = (a) => {
  if (!a || a.length < 3) return null;
  const mx = Math.max(1, ...a);
  return s(
    "svg",
    { class: "trd", viewBox: "-1 -1 82 24", "aria-hidden": "true" },
    s("polyline", {
      points: a
        .map((v, i) => `${((80 * i) / (a.length - 1)).toFixed(1)},${(22 - (22 * v) / mx).toFixed(1)}`)
        .join(" "),
    }),
  );
};
let REV = 0; // counts up when typed settings are thrown away or saved, so the fields start over
function choosePrimary(v) {
  // The two can't be the same: the other one takes the free place.
  if (cur("up_sec") === v) edit("up_sec", cur("up_pri"));
  edit("up_pri", v);
}
function providerCard() {
  const p = cur("up_pri"),
    own = p === "custom" || cur("up_sec") === "custom",
    down = S.upstreams.filter(isDown).length,
    via = S.upstreams.find((u) => u.state === "up"),
    text = (k, label, o) =>
      fld({ id: k, label, val: cur(k), oninput: (e) => edit(k, e.target.value.trim()), ...o });
  return card(
    "x6",
    head("DNS provider"),
    say("Lookups that aren’t blocked are answered here, encrypted."),
    copied(),
    lock(
      h(
        "div",
        { class: "sg" },
        seg(
          "Provider",
          ["cloudflare", "quad9", "custom"].map((k) => [k, PRO[k]]),
          p,
          choosePrimary,
          "pv",
        ),
      ),
      own
        ? h(
            "div",
            { class: "ow", "data-id": "own" + REV },
            text("up_cip", "Address", { ph: "9.9.9.9", max: 15 }),
            text("up_cip2", "Second address, if there is one", { max: 15 }),
            text("up_cname", "Name on its certificate", { ph: "dns.example.com", max: 253 }),
          )
        : null,
      h(
        "ul",
        { class: "set" },
        pick(
          "up_sec",
          "If it doesn’t answer",
          "Asked instead",
          ["cloudflare", "quad9", "custom", "none"].filter((k) => k !== p).map((k) => [k, PRO[k]]),
        ),
        sw("up_plain", "If encryption fails", "Keep the internet working, not encrypted"),
        CF.stale === undefined
          ? null
          : now2(
              "stale",
              "If no provider answers",
              "Give the last known answer, up to a day after it ran out",
              null,
              "Old answers help out when no provider answers",
            ),
      ),
    ),
    h(
      "ul",
      { class: "set" },
      row(
        "Connections",
        [
          via ? `${via.encrypted ? "Encrypted" : "Not encrypted"}, via ${proName(via.name)}` : "None works",
          down ? `. ${down} of ${S.upstreams.length} not answering` : "",
        ].join(""),
        sm("Show", () => connections("cn"), { k: "cn", l: "Show the connections" }),
      ),
    ),
  );
}
function tested(t) {
  if (!t) return "";
  if (t.result === "pending") return ", testing…";
  if (t.result === "ok") return `, test passed in ${t.ms} ms`;
  return `, test failed: ${t.result}${t.tlsError ? ` (TLS -0x${(-t.tlsError).toString(16)})` : ""}`;
}
const connections = (k) =>
  sheet(
    "Connections",
    "Others take over by themselves when one stops answering.",
    (x) => [
      h(
        "ul",
        { class: "set" },
        S.upstreams.map((u, i) =>
          row(
            u.name,
            [
              u.encrypted ? "" : "not encrypted, ",
              u.latencyMs ? u.latencyMs + " ms, " : "",
              `${f(u.ok)} answered, ${f(u.failed)} failed`,
              tested(u.test),
              trend(LAT[u.name]),
            ],
            u.state === "up"
              ? pill("g", "ok", "Works")
              : isDown(u)
                ? pill("er", "warn", "No answer")
                : h("span", { class: "pill np" }, "In reserve"),
            "up" + i,
          ),
        ),
      ),
      two(
        "Close",
        h(
          "button",
          {
            type: "button",
            class: "btn main",
            disabled: S.upstreamTest,
            onclick: work("Starting", async () => {
              const r = await act("/api/upstreams/test");
              if (r.ok) S.upstreamTest = true;
            }),
          },
          S.upstreamTest ? "Testing…" : "Test all",
        ),
        x,
      ),
    ],
    k,
    1,
  );

// ---- network
const hostRe = /^[A-Za-z0-9]([A-Za-z0-9-]{0,29}[A-Za-z0-9])?$/,
  ipRe = /^(25[0-5]|2[0-4]\d|1?\d?\d)(\.(25[0-5]|2[0-4]\d|1?\d?\d)){3}$/;
// Sends settings that restart the blocker, from a dialog of their own.
async function sendConfig(b, data, x, where) {
  const r = await busy(b, "Saving", () => post("/api/config", data));
  if (r.status === 401) return signedOut();
  if (isBad(r)) return bad(where(r.text), plain(r.text));
  x();
  if (CF) Object.assign(CF, data);
  if (went(r.text)) return;
  toast("Saved");
  fresh("full", "conf");
}
const rename = (k) =>
  sheet(
    "Name of the blocker",
    "You open it with this name and “.local” at the end. Saving restarts the blocker.",
    (x) =>
      form(
        (el, b) => {
          const v = el.hn.value.trim().replace(/\.local$/i, "");
          if (!hostRe.test(v)) return bad(el.hn, "Use 1 to 31 letters, digits or hyphens.");
          if (v === CF.hostname) return x();
          return sendConfig(b, { hostname: v }, x, () => el.hn);
        },
        fld({ id: "hn", label: "Name", val: CF.hostname, max: 37, clear: 1 }),
        two("Cancel", submit("Save and restart"), x),
      ),
    k,
  );
function address(k) {
  let mode = CF.ip_mode;
  // The fields stay the same ones, so what is typed survives a look at the other choice.
  const part = h("div", {}),
    mask = CF.ip_mask || "255.255.255.0",
    gw = CF.ip_gw || S.ip.replace(/\d+$/, "1"),
    fields = [
      fld({ id: "ia", label: "Address", val: CF.ip_addr || S.ip, max: 15 }),
      fld({ id: "ig", label: "Router", val: gw, max: 15 }),
      fld({ id: "is", label: "Subnet mask", val: mask, max: 15 }),
    ],
    show = () => {
      kids(part, [
        seg(
          "Who gives the address",
          [
            ["dhcp", "The router"],
            ["static", "Always the same"],
          ],
          mode,
          (v) => {
            mode = v;
            show();
          },
          "im",
        ),
        ...(mode === "static"
          ? [
              tip(
                "inf",
                "info",
                "Choose an address the router doesn’t give away itself. After the restart, ",
                B("log in at the new address within 10 minutes"),
                ". Otherwise the blocker goes back to an address from the router.",
              ),
              ...fields,
              sub(B("Locked out?"), " ", BOOT),
            ]
          : [
              sub(
                "If you reserve the address in the router, it stays the same as well. That is the safer way.",
              ),
            ]),
      ]);
      marks();
    };
  const d = sheet(
    "Address of the blocker",
    `It is ${S.ip} now. Your router’s DNS setting has to match it.`,
    (x) =>
      form(
        (el, b) => {
          const data = { ip_mode: mode };
          if (mode === "static") {
            for (const i of [el.ia, el.ig, el.is])
              if (!ipRe.test(i.value.trim()))
                return bad(i, "Enter four numbers with dots, like 192.168.1.53.");
            Object.assign(data, {
              ip_addr: el.ia.value.trim(),
              ip_gw: el.ig.value.trim(),
              ip_mask: el.is.value.trim(),
            });
          }
          if (Object.entries(data).every(([q, v]) => CF[q] === v)) return x();
          return sendConfig(
            b,
            data,
            x,
            (t) => (/gateway|router/i.test(t) ? el.ig : /mask/i.test(t) ? el.is : el.ia) || b,
          );
        },
        part,
        two("Cancel", submit("Save and restart"), x),
      ),
    k,
  );
  show();
  return d;
}
const changeWifi = (k) =>
  ask(
    "Change the Wi-Fi?",
    [
      "The blocker forgets your Wi-Fi, restarts and opens its own, called ",
      B("S3-AdBlock-…"),
      ". Join that one with your phone to choose the new Wi-Fi. Until then, ",
      B("websites won’t load at home"),
      ".",
    ],
    "Forget this Wi-Fi",
    async () => {
      const r = await post("/api/wifi/forget");
      if (r.status === 401) return signedOut();
      if (!r.ok) {
        toast(plain(r.text), null, 1);
        return false;
      }
      restarted({ wifi: 1 });
    },
    k,
  );
const networkCard = () =>
  card(
    "x6",
    head("Network"),
    h(
      "ul",
      { class: "set top0" },
      row(
        "Wi-Fi",
        `Connected, signal ${signal().toLowerCase()}${S.wifi && S.wifi.weak ? ". A restart looks for the strongest access point" : ""}`,
        sm("Change", () => changeWifi("wf"), { k: "wf", l: "Change Wi-Fi" }),
      ),
      row(
        "Address",
        `${S.ip}, ${CF.ip_mode === "static" ? "always the same" : "given by the router"}`,
        sm("Edit", () => address("ad"), { k: "ad", l: "Edit address" }),
      ),
      row(
        "Name",
        `Opens as ${S.hostname}.local`,
        sm("Edit", () => rename("hn"), { k: "hn", l: "Edit name" }),
      ),
    ),
  );

// ---- care
function save(name, text) {
  const a = h("a", {
    href: URL.createObjectURL(new Blob([text], { type: "application/json" })),
    download: name,
  });
  document.body.append(a);
  a.click();
  a.remove();
  setTimeout(() => URL.revokeObjectURL(a.href), 60000);
}
const backup = work("Saving", async () => {
  try {
    const r = await fetch("/api/settings/export", { cache: "no-store", signal: AbortSignal.timeout(30000) }),
      t = await r.text();
    if (r.status === 401) return signedOut();
    // A backup that lacks something is refused by the blocker: never save that text as a file.
    if (!r.ok) return toast(plain(t), null, 1);
    const n = /filename="([\w.-]+)"/.exec(r.headers.get("Content-Disposition") || "");
    save(n ? n[1] : "s3adblock-settings.json", t);
    // "rewrites, device names": what the blocker couldn't read completely and left out.
    const less = r.headers.get("X-Not-Exported");
    if (less)
      toast(
        `Backup saved, but without ${new Intl.ListFormat("en").format(
          less.split(/, */).map(
            (x) =>
              ({
                rewrites: "your redirects",
                "device names": "the device names",
                profiles: "the profiles",
              })[x] || x,
          ),
        )}: not everything could be read.`,
        null,
        1,
      );
    else toast("Backup saved to your downloads");
  } catch {
    toast(plain(""), null, 1);
  }
});
// Backups of old versions have this address. It stands for the usual list, like none (backup.h).
const OLDLIST = "https://github.com/denzilrdz/esp32-s3-adblock/releases/download/blocklist/blocklist.bin";
// A backup has the address of the blocklist too, and another address is loaded at once.
const strOf = (v) => (typeof v === "string" ? v.trim() : "");
// Lasting redirects as the blocker reads them: by name and kind (of two, the last counts), with one way to
// write each. Every one: [name, target, 0 a public address, 1 another name, 2 at home]. One with a wrong type makes the blocker
// refuse the whole file.
function redirectsOf(list) {
  const m = new Map();
  for (const x of list) {
    let [d, t] = [x && x.name, x && x.answer].map((v) => strOf(v).toLowerCase().replace(/\.$/, ""));
    const six = t.includes(":"),
      four = /^[\d.]+$/.test(t);
    if (!d || !t) continue;
    if (six)
      try {
        t = new URL(`http://[${t}]`).hostname.slice(1, -1);
      } catch {} // not an address: refused by the blocker
    const near = six
      ? /^(::1?$|f[cd][\da-f]{2}:|fe[89ab][\da-f]:)/
      : /^(0\.0\.0\.0$|10\.|127\.|169\.254\.|192\.168\.|172\.(1[6-9]|2\d|3[01])\.)/;
    m.set(d + (six ? " 6" : four ? " 4" : " n"), [d, t, six || four ? (near.test(t) ? 2 : 0) : 1]);
  }
  return m;
}
async function checkBackup(file) {
  if (file.size > 1e6) return "This file is too big for a backup.";
  let s, b, r;
  try {
    ({ settings: s, blocklist: b, rewrites: r } = JSON.parse(await file.text()));
  } catch {
    return "This isn’t a backup file, or it is damaged. Nothing changed.";
  }
  if (b && b.url === undefined) b = 0; // the address stays
  if (!s && !b && !r) return "";
  if (!(await sure("full", "conf"))) return "Nothing changed.";
  // The own DNS server, if one is used: name and addresses. What the file leaves out stays as it is.
  const ask = [],
    own = (c) => {
      const [p, q, name, ...ip] = ["up_pri", "up_sec", "up_cname", "up_cip", "up_cip2"].map((k) =>
        strOf(c[k]),
      );
      const at = ip.filter(Boolean).join(", ");
      return p !== "custom" && q !== "custom" ? "" : name && at ? `${name} (${at})` : name || at;
    },
    dns = own({ ...CF, ...s }),
    u = b && b.url && b.url !== OLDLIST ? b.url : urlOf(LISTS[0]),
    list = b && u !== S.blocklist.url,
    strong = (x) => h("b", { class: "brk" }, x),
    // One that ends by itself isn't the same: the file's stays.
    now = redirectsOf(
      S.rewrites.items.filter((i) => !i.s && !i.wait).map((i) => ({ name: i.d, answer: i.t })),
    ),
    other = [...redirectsOf(Array.isArray(r) ? r : [])]
      .filter(([k, x]) => !now.has(k) || now.get(k)[1] !== x[1])
      .map(([, x]) => x)
      .sort((x, y) => x[2] - y[2]),
    n = other.length;
  if (dns && dns !== own(CF))
    ask.push(
      "Lookups then go to another DNS server: ",
      strong(dns),
      ". It sees every site opened at home and can lead people to a wrong one. Only restore this if you know it. ",
    );
  if (list)
    ask.push(
      "The blocklist then comes from ",
      strong(u),
      ownFile() ? ". This replaces your own file. To go back to it, upload it again. " : ". ",
    );
  if (!n && !ask.length) return "";
  const verb = list && ownFile() ? "Replace my file" : "Restore";
  if (!n) return { ask, more: [], verb };
  return {
    ask: `${many(n, "redirect is", "redirects are")} new or different. A redirect can lead to a fake copy of a site. Only restore what you know.`,
    // All of them: behind "and 5 more" one could hide. Before the rest, to be on a small screen.
    more: [
      h(
        "div",
        { class: "rl", tabindex: 0, role: "region", "aria-label": "Redirects" },
        other.map(([d, t]) => h("div", { class: "brk" }, d, " leads to ", t)),
      ),
      ask.length ? say(ask) : "",
    ],
    verb,
  };
}
const restore = (k) =>
  sheet(
    "Restore a backup",
    "",
    (
      x,
      _,
      out = btn("Close", x, { cls: "wd" }),
      intro = say(
        "What is in the file replaces what is here: settings, sites, lasting redirects, device names, pauses and profiles. The blocker keeps its own name. A file with an error changes nothing. The blocker may restart afterwards.",
      ),
    ) => [
      intro,
      h(
        "div",
        { class: "gap" },
        drop({
          out,
          intro,
          label: "Choose a backup file",
          hint: "It ends in .json",
          accept: ".json,application/json",
          done: "Restored",
          check: checkBackup,
          send: async (file, progress, stop) => {
            const r = await upload("/api/settings/import", file, progress, stop);
            if (r.status === 401) return (signedOut(), " ");
            if (r.text === "stopped") return "Stopped. Nothing changed.";
            const err = isBad(r) ? plain(r.text) : "";
            ED = {};
            REV++;
            if (r.ok && went(r.text)) {
              if (err) toast(err, null, 1);
            } else if (r.ok) fresh("full", "conf", "hist");
            // Something went that wasn't in the file, or something in the file was left out.
            // The last of these is for the owner to do, so it stays.
            const todo = /shares? (its|their)/.test(r.text);
            if (r.ok && !err && (todo || /ended|skipped/.test(r.text))) toast(plain(r.text), null, todo);
            return err;
          },
        }),
      ),
      out,
    ],
    k,
  );
const password = (k) =>
  sheet(
    "Change the password",
    [
      "You need it to open this page. Every other device is logged out.",
      CF.key || CF.pause_key
        ? " Keys for other programs stay valid. If somebody else knows one, replace it too."
        : null,
    ],
    (x) =>
      form(
        (el, b) => newPassword(el.p0, el.p1, el.p2, b, x),
        userName(),
        fld({ id: "p0", label: "Password now", type: "password", ac: "current-password" }),
        fld({
          id: "p1",
          label: "New password",
          type: "password",
          ac: "new-password",
          max: 64,
          hint: "At least 10 characters.",
        }),
        fld({ id: "p2", label: "Once more", type: "password", ac: "new-password", max: 64 }),
        two("Cancel", submit("Save"), x),
      ),
    k,
  );
const careCard = () =>
  card(
    "x6",
    head("Care"),
    h(
      "ul",
      { class: "set top0" },
      noStore()
        ? row("Backup and restore", "Not possible while the storage can’t be read")
        : [
            row(
              "Backup",
              "Settings, sites, lasting redirects, device names, pauses and profiles. No passwords, Wi-Fi or name of the blocker",
              sm("Save file", backup, { k: "bk" }),
            ),
            row(
              "Restore",
              follows() ? "Only on the main blocker while this one follows it" : "From a backup file",
              follows() ? null : sm("Choose", () => restore("re"), { k: "re", l: "Restore a backup" }),
            ),
          ],
      row(
        "Restart",
        "Websites won’t load until it is back",
        sm("Restart", () => restart("rs"), { k: "rs" }),
      ),
    ),
  );
async function logOut() {
  const r = await post("/api/logout");
  if (r.status !== 200 && r.status !== 401)
    return toast("You are still logged in: that didn’t reach the blocker. Try again.", null, 1);
  ED = {};
  tabKeep("why", "left");
  signedOut("left");
  location.reload(); // nothing of it stays in memory
}
// ---- the keys for other programs: read-only and pause. A key is only ever in the open dialog: not in a
// variable that stays, not in the address, not in what the browser stores, and not in a message.
const guide = () =>
  h(
    "p",
    { class: "gap" },
    h(
      "a",
      {
        class: "lk",
        href: "https://github.com/denzilrdz/esp32-s3-adblock/blob/main/docs/HOME_ASSISTANT.md",
        target: "_blank",
        rel: "noopener noreferrer",
      },
      "How to set it up",
    ),
  );
// cf: its field in the settings, k: the button that gets the focus back.
const READKEY = {
    cf: "key",
    path: "/api/key/",
    k: "ky",
    name: "read-only key",
    title: "Read-only key",
    row: "Shows the numbers in Home Assistant and similar programs",
    about: () =>
      "Home Assistant, Prometheus and similar programs can show the blocker’s numbers with it. They get totals only, no devices or websites. They can’t change anything and can’t pause blocking.",
    copy: " Copy it into the program that shows the numbers.",
    gone: "Programs with the old key get no more numbers",
  },
  PAUSEKEY = {
    cf: "pause_key",
    path: "/api/key/pause/",
    k: "kp",
    name: "pause key",
    title: "Pause key",
    row: "Pauses blocking from Home Assistant and similar programs",
    about: () => [
      "Home Assistant and similar programs can pause blocking with it, for 24 hours at most, turn it on again and see whether it is on. They see and change nothing else. Bedtimes and limits of profiles stay on.",
      onBoth("It counts for this blocker only. The other one needs a key of its own."),
    ],
    copy: " Copy it into the program that pauses blocking.",
    gone: "Programs with the old key can’t pause blocking any more",
    runs: " A running pause goes on: end it on Home.",
  };
const keyRow = (K) =>
  CF[K.cf] === undefined
    ? null
    : row(
        K.title,
        CF[K.cf]
          ? CF[K.cf + "_used"] < 0
            ? "Not used since the last start"
            : "Last used " + agoW(CF[K.cf + "_used"])
          : K.row,
        CF[K.cf]
          ? sm("Manage", () => manageKey(K), { k: K.k, l: "Manage the " + K.name })
          : sm("Create", () => createKey(K), { k: K.k, l: "Create a " + K.name }),
      );
const createKey = (K) =>
  sheet(
    K.title,
    K.about(),
    (x) => [
      guide(),
      two(
        "Cancel",
        btn("Create key", (e) => busy(e.currentTarget, "Working", () => newKey(K, {}, x)), { cls: "main" }),
        x,
      ),
    ],
    K.k,
  );
// A key that the blocker says only once. then(key) shows it. kind: what has to be read again.
async function newSecret(path, data, kind, then) {
  const r = await post(path, data);
  let key = "";
  try {
    if (r.ok) key = JSON.parse(r.text).key || "";
  } catch {}
  // Its text has the key in it, so it is never shown as a message.
  if (r.ok) r.text = "";
  if (key && S && CF) {
    // It is said only once, so it is shown before anything else is asked for.
    then(key);
    void settle(r).then(() => S && fresh(kind));
    return true;
  }
  await settle(r);
  if (!S || !CF) return false; // the session has ended
  if (r.ok) toast(plain(""), null, 1);
  await fresh(kind);
  // 409: there is one by now, so this question is over.
  return r.status === 409;
}
const newKey = async (K, data, x) => {
  const ok = await newSecret(K.path + "new", data, "conf", (v) => {
    x();
    CF[K.cf] = true;
    draw();
    showKey(v, K.k, "Your " + K.name, K.copy, guide());
  });
  if (ok) x();
  return ok;
};
function showKey(key, k, title, text, more) {
  let safe = 0;
  // Not a message: on a small screen it would lie over the key.
  const how = h("p", { class: "sub", role: "status" });
  const box = h(
    "textarea",
    {
      class: "ta",
      readonly: true,
      rows: 2,
      autocomplete: "off",
      spellcheck: "false",
      "aria-label": "Key",
    },
    key,
  );
  return sheet(
    title,
    [B("It is shown only now."), text],
    (x, leave) => [
      box,
      how,
      more,
      two(
        "Done",
        btn(
          "Copy",
          () => {
            safe = copy(key);
            how.textContent = "";
            if (safe) return toast("Copied");
            how.textContent = "Select the key and copy it: this browser doesn’t let the page do it.";
            box.focus();
            box.select();
            safe = 1; // it is up to them now
          },
          { cls: "main" },
        ),
        leave,
      ),
    ],
    k,
    0,
    0,
    () =>
      !safe && {
        title: "Close without copying?",
        text: "The key isn’t shown again. You would have to make a new one.",
        verb: "Close",
        no: "Keep it open",
      },
  );
}
const manageKey = (K) =>
  sheet(
    K.title,
    K.about(),
    (x) => [
      sub(
        "It stays when you change the password or the Wi-Fi. It goes when you hold BOOT for 10 seconds, and it isn’t in a backup.",
      ),
      guide(),
      h(
        "div",
        { class: "g" },
        btn(
          "Remove",
          () =>
            ask(
              "Remove the key?",
              K.gone + "." + (K.runs || ""),
              "Remove key",
              async () => {
                const r = await act(K.path + "remove", {}, "The key is removed");
                await fresh("conf");
                if (!r.ok || r.bad) return false;
                x();
              },
              "kr",
              1,
            ),
          { k: "kr" },
        ),
        btn(
          "Replace",
          () =>
            ask(
              "Replace the key?",
              K.gone + " until they have the new one." + (K.runs || ""),
              "Replace key",
              () => newKey(K, { replace: 1 }, x),
              "kn",
              1,
            ),
          { k: "kn" },
        ),
      ),
      btn("Close", x, { cls: "main wd" }),
    ],
    K.k,
  );
const accessCard = () =>
  card(
    "x6",
    head("Access and setup"),
    h(
      "ul",
      { class: "set top0" },
      row(
        "Password",
        "For this page",
        sm("Change", () => password("pw"), { k: "pw", l: "Change password" }),
      ),
      helpRow(),
      keyRow(READKEY),
      keyRow(PAUSEKEY),
      row(
        "Finish setup",
        "Router and test, step by step",
        sm("Open", openSetup, { k: "fs", l: "Finish setup" }),
      ),
      row("Log out", "On this device", sm("Log out", work("Logging out", logOut), { k: "lo" })),
    ),
  );

// ---- what is on the blocker itself
const LIGHT = {
  off: null,
  problems: "Quick red blinking: a problem, such as no Wi-Fi. Otherwise it is dark, also while paused.",
  always:
    "Steady green: all is well. Slow yellow blinking: paused. Quick red blinking: a problem, such as no Wi-Fi.",
};
const boxCard = () =>
  CF.led === undefined
    ? null
    : card(
        "x6",
        head("Button and light"),
        h(
          "ul",
          { class: "set top0" },
          now2(
            "btn_pause",
            "Pause with the button",
            CF.btn_pause
              ? [
                  "A short press on the button marked BOOT turns blocking off for everyone for 5 minutes. Press again to end any pause.",
                  h(
                    "span",
                    { class: "gap" },
                    "Let go at once: holding it for 10 seconds resets the blocker.",
                  ),
                ]
              : "A short press on the blocker turns blocking off for everyone for 5 minutes",
            [
              "Let the button pause blocking?",
              [
                "Anyone who can touch the blocker can then turn blocking off for everyone, for 5 minutes at a time. That also opens the sites you blocked yourself. Profiles, bedtimes and paused devices go on.",
                h(
                  "span",
                  { class: "gap", style: "display:block" },
                  "A press takes half a second. Nothing happens on a double press, in the first 10 seconds after a start, while the blocklist is updated, or after 6 pauses in 10 minutes.",
                ),
              ],
            ],
            "The button works in 10 seconds",
          ),
          row(
            "Status light",
            "Shows on the blocker whether it works",
            sel(
              "Status light",
              [
                ["off", "Off"],
                ["problems", "Only for problems"],
                ["always", "Always"],
              ],
              CF.led,
              (v) => setNow("led", v, "Saved"),
              "sled",
              "lt",
            ),
          ),
        ),
        CF.led === "off"
          ? null
          : [
              far(LIGHT[CF.led]),
              far(
                "Still dark? Not every board has this light, and on some it is on the other pin under Technical details. If red and green are swapped, go by the rhythm.",
              ),
            ],
      );

// ---- technical details, closed by default
const WD = ["Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"];
function crashText(c) {
  if (!c) return "";
  const who = /^Task watchdog/.test(c.reason)
    ? c.reason
    : `task ${c.task || "?"}${c.reason ? ", " + c.reason : ""}`;
  return [
    (c.thisBoot ? "" : "earlier error, ") + who,
    c.backtrace && `backtrace: ${c.backtrace}${c.corrupted ? " (incomplete)" : ""}`,
    c.elf && "elf: " + c.elf,
  ]
    .filter(Boolean)
    .join("\n");
}
// Nothing personal in it: no addresses, names or lists.
const facts = () => [
  ["Version", `${S.version}${HL && HL.build ? " (" + HL.build + ")" : ""}`],
  ["Running for", S.uptime],
  ["Last restart", S.restart && S.restart.summary],
  ["Error record", crashText(S.restart && S.restart.crash)],
  [
    "Blocklist",
    `made ${S.blocklist.built}, ${S.blocklist.inMemory ? "in memory" : "read from flash"}, last result: ${S.blocklist.lastResult}`,
  ],
  ["Reported", ((HL && HL.issues) || []).join(", ") || "nothing"],
  [
    "Memory",
    `${f(S.heap)} B free, lowest ${f(S.heapMin)} B, largest block ${f(S.heapBlock)} B, PSRAM ${mb(S.psram)} free`,
  ],
  ["Temperature", S.temp + " °C"],
  S.cpuMhz == null ? null : ["CPU speed", S.cpuMhz + " MHz"],
  ["Wi-Fi signal", S.rssi + " dBm"],
  HL && [
    "Restarts",
    `${f(HL.bootCount)} starts, ${f(HL.crashCount)} errors, Wi-Fi reconnected ${many(HL.wifiReconnects, "time", "times")}`,
  ],
  HL && HL.sockets && ["Connections", `${HL.sockets.used} of ${HL.sockets.max}`],
  [
    "Lookups",
    `${f(S.dns.queries)} since the last start: ${f(S.dns.blocked)} blocked, ${f(S.dns.cacheHits)} from memory, ${f(S.dns.forwarded)} sent on, ${f(S.dns.local)} answered here, ${f(S.dns.rewritten)} redirected, ${f(S.dns.servfail)} without an answer, ${f(S.dns.tcp)} over TCP${S.dns.stale ? `, ${f(S.dns.stale)} old answers` : ""}`,
  ],
];
function support() {
  const text = [
    "S3 AdBlock",
    ...facts()
      .filter((x) => x && x[1])
      .map(([a, b]) => `${a}: ${b}`),
  ].join("\n");
  if (copy(text)) return toast("Copied. Paste it into your report.");
  sheet("Support info", "Copy this text into your report.", (x) => [
    h("textarea", { class: "ta", readonly: true, rows: 10, "aria-label": "Support info" }, text),
    btn("Close", x, { cls: "main wd" }),
  ]);
}
function detailsCard() {
  const tz = cur("tz"),
    known = TZ.some((z) => z[1] === tz) && !st.ownTz,
    rb = S.reboot || {},
    mode = cur("rb_mode");
  return h(
    "details",
    { class: "card all td", "data-id": "td" },
    h("summary", {}, h("h2", {}, "Technical details"), ic("down")),
    h(
      "div",
      { class: "tdg" },
      h(
        "div",
        {},
        copied(),
        h("h3", {}, "Clock and restarts"),
        lock(
          h(
            "ul",
            { class: "set" },
            row(
              "Time zone",
              S.timeSynced ? "It is " + ti(S.now.slice(11)) + " there" : "The clock isn’t set yet",
              sel(
                "Time zone",
                [...TZ.map((z) => [z[1], z[0]]), ["", "Written by hand"]],
                known ? tz : "",
                (v) => {
                  st.ownTz = !v;
                  if (v) edit("tz", v);
                  else draw();
                },
                "tz",
                "lt",
              ),
            ),
            known
              ? null
              : h(
                  "li",
                  { "data-id": "tz" + REV },
                  fld({
                    id: "ptz",
                    label: "POSIX time zone",
                    val: tz,
                    max: 47,
                    hint: "<+03>-3 is 3 hours ahead of UTC: the sign is turned around.",
                    oninput: (e) => edit("tz", e.target.value.trim()),
                  }),
                ),
            pick(
              "rb_mode",
              "Planned restart",
              mode === "off"
                ? "Only when it needs to"
                : rb.next
                  ? `Next: ${WD[rb.nextDay]}, ${ti(rb.next.slice(11))}`
                  : "Planned once the clock is set",
              [
                ["off", "Never"],
                ["daily", "Every day"],
                ["weekly", "Every week"],
              ],
            ),
            mode === "weekly"
              ? pick(
                  "rb_day",
                  "On",
                  null,
                  [1, 2, 3, 4, 5, 6, 0].map((i) => [i, WD[i]]),
                )
              : null,
            mode === "off"
              ? null
              : h(
                  "li",
                  { "data-id": "rt" + REV },
                  fld({
                    id: "rbt",
                    label: "At",
                    type: "time",
                    val: cur("rb_time"),
                    oninput: (e) => e.target.value && edit("rb_time", e.target.value),
                  }),
                ),
          ),
        ),
        h("h3", {}, "Devices that go around the blocker"),
        lock(
          h(
            "ul",
            { class: "set" },
            sw("ff_canary", "Firefox", "Keep it from using its own DNS"),
            sw("icloud", "iCloud Private Relay", "Turn it off in this network"),
            sw(
              "priv_rev",
              "Names at home",
              "Answer .lan, .internal and home.arpa here instead of asking the provider",
            ),
          ),
        ),
      ),
      h(
        "div",
        {},
        h("h3", {}, "Lookups"),
        lock(
          h(
            "ul",
            { class: "set" },
            pick("blk_ttl", "Devices remember a blocked answer", "Short: allowing a site works sooner", [
              [0, "Not at all"],
              [5, "5 seconds"],
              [10, "10 seconds"],
              [30, "30 seconds"],
              [60, "1 minute"],
              [300, "5 minutes"],
              [900, "15 minutes"],
              [3600, "1 hour"],
            ]),
            sw("up_doh", "DNS over HTTPS", "If port 853 is closed"),
            sw("up_cdoh", "Your own server speaks it too", "DNS over HTTPS at the same name"),
            sw("pad", "Hide the length of lookups", "Padding, RFC 8467"),
            sw("ad", "Pass on the DNSSEC mark", "Tells devices that an answer was checked"),
          ),
        ),
        h(
          "ul",
          { class: "set" },
          pick("log", "Messages on the serial console", null, [
            [0, "Errors"],
            [1, "Warnings"],
            [2, "Normal"],
            [3, "Everything"],
          ]),
          CF.led_pin === undefined
            ? null
            : pick("led_pin", "Pin of the status light", "Try the other one if the light stays dark", [
                [48, "48"],
                [38, "38"],
              ]),
          CF.cpu_mhz == null
            ? null
            : pick("cpu_mhz", "CPU speed", "Changing the speed restarts the blocker.", [
                ["240", "240 MHz"],
                ["160", "160 MHz"],
              ]),
          row(
            "Remembered answers",
            many(S.dns.cacheEntries, "name", "names"),
            sm(
              "Forget them",
              work("Clearing", () => act("/api/cache/flush", {}, "Every answer is asked for again")),
              { k: "fl" },
            ),
          ),
        ),
      ),
    ),
    h("h3", {}, "State"),
    // Which access point it is can tell where somebody lives: only here, never in what is copied.
    dl(...facts(), S.wifi && S.wifi.bssid && ["Access point", `${S.wifi.bssid}, channel ${S.wifi.channel}`]),
    S.wifi
      ? sub(
          "The blocker takes the strongest access point when it starts, and stays with it. A repeater without internet can be the strongest access point. Switch it off, then restart the blocker.",
        )
      : null,
    acts(btn("Copy support info", support, { k: "cs" })),
  );
}
function settings() {
  const top = h(
    "div",
    { class: "pg" },
    h("div", {}, h("h1", {}, "Settings"), h("p", {}, "The blocker itself")),
  );
  if (!CF) return [top, healthCard(), updateCard(), looks(), card("x6", grey(54, 88, 70))];
  return [
    top,
    healthCard(),
    updateCard(),
    looks(),
    privacyCard(),
    protectCard(),
    providerCard(),
    networkCard(),
    careCard(),
    accessCard(),
    boxCard(),
    followCard(),
    detailsCard(),
    h(
      "p",
      { class: "sub all" },
      "Built by ",
      h(
        "a",
        {
          class: "lk",
          href: "https://denzilrodrigues.dev/?ref=gh-esp32-s3-adblock",
          target: "_blank",
          rel: "noopener noreferrer",
        },
        "Denzil Rodrigues",
      ),
      ". Blocklists: ",
      h(
        "a",
        {
          class: "lk",
          href: S.updateUrl + "lists-license.txt",
          target: "_blank",
          rel: "noopener noreferrer",
        },
        "HaGeZi (GPL-3.0) and StevenBlack (MIT)",
      ),
    ),
  ];
}
