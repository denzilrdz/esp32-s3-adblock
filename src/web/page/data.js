// What the page knows and how it asks for it. No drawing in here.
// S: /api/stats, HI: /api/history, HL: /api/health, CF: /api/config, JB: last blocked lookups.
let S = null,
  HI = null,
  HL = null,
  CF = null,
  JB = null;
const st = { ph: "conn", v: "home", flt: "all", dev: "", q: "", open: "", dopen: "", sort: "q", tbl: {} };

// ---- asking
// For a refusal without a word; plain("") would say that there was no answer at all.
const mum = (status) =>
  status === 413
    ? "that was more than the blocker can take at once"
    : `the blocker refused this without a reason (error ${status})`;
class Refused extends Error {
  constructor(status, text) {
    super(text || mum(status));
    this.status = status;
  }
}
async function get(path, ms = st.first ? 10000 : 15000) {
  const r = await fetch(path, { cache: "no-store", signal: AbortSignal.timeout(ms) });
  if (!r.ok) throw new Refused(r.status, await r.text());
  return r.json();
}
// The only place that changes something: every POST carries the header that other sites can't send.
// XMLHttpRequest, because only it tells how much of an upload is out. Never rejects; status 0 = no answer.
function post(path, data, progress, stop) {
  return new Promise((done) => {
    const x = new XMLHttpRequest(),
      file = data instanceof FormData,
      json = typeof data === "string";
    let idle;
    const end = (status, text) => {
        clearTimeout(idle);
        if (status && status !== 200) text ||= mum(status);
        done({ status, ok: status === 200, text, retry: +x.getResponseHeader("Retry-After") || 0 });
      },
      // A file has no total limit, but it must keep moving. The list is checked after the last byte.
      alive = () => {
        clearTimeout(idle);
        idle = setTimeout(() => x.abort(), file ? 120000 : 30000);
      };
    x.open("POST", path);
    x.setRequestHeader("X-Requested-With", "adblock");
    if (json) x.setRequestHeader("Content-Type", "application/json");
    x.onload = () => end(x.status, x.responseText);
    x.onerror = () => end(0, "");
    x.onabort = () => end(0, stop && stop.now ? "stopped" : "");
    if (progress)
      x.upload.onprogress = (e) => {
        alive();
        progress(e.loaded, e.total);
      };
    if (stop) stop.go = () => ((stop.now = 1), x.abort());
    alive();
    x.send(file || json ? data : new URLSearchParams(data || {}));
  });
}
// Whether a DNS server doesn't answer. One that is only waiting to be tried again (retryDue) isn't needed
// while another one works; if none does, it is part of the outage.
const isDown = (u) => u.state === "down" && !(u.retryDue && S.upstreams.some((x) => x.state === "up"));
// What an "allow" really did. "" = just that; otherwise something else still decides, and it has to be said.
const odd = (r) =>
  /^(ok|\S+ is (not blocked|always allowed|allowed for [^;,]+))$/.test(r.text) ? "" : plain(r.text);
// Something the blocker answered with 200 but could not store or use yet: the user has to notice it.
const isBad = (r) => !r.ok || /not (saved|applied)/.test(r.text);
// Server texts, in the words of this page.
function plain(t) {
  if (!t) return "The blocker didn’t answer. Try again in a moment.";
  if (/^invalid (domain|name)$/.test(t))
    return "That doesn’t look like a web address. Try something like shop.example.";
  t = t
    .replace(/(the )?DNS rewrite|rewrite/g, (x) => (x.startsWith("the") ? "the redirect" : "redirect"))
    .replace('"Try again"', "“Try again”")
    .replace(
      /^several devices share.*/,
      "Several devices share this hardware address. They can’t be told apart until this one has an address again.",
    )
    .replace(/(meanwhile: reload the page|: load the list again)$/, (x) => (x[0] === ":" ? "" : "meanwhile"))
    .replace(/\bbans\b/g, "pauses")
    .replace("ban list full", "too many paused devices")
    .replace("unban a client", "resume a device")
    .replace("is banned: every name stays blocked for it", "is paused, so it gets no answers")
    .replace(/firmware/g, "update");
  return sentence(t);
}
const sentence = (t) => t[0].toUpperCase() + t.slice(1) + (/[.!?]$/.test(t) ? "" : ".");
// A change: sends it, shows what went wrong, and reads everything again.
const act = async (path, data, good) => settle(await post(path, data), good);
async function settle(r, good) {
  if (r.moved) return r;
  if (r.status === 401) {
    signedOut();
    return r;
  }
  r.bad = isBad(r);
  if (r.bad) toast(plain(r.text), null, 1);
  else if (good) toast(good);
  // Also after most refusals: the blocker may have kept a part, or the page showed an old state.
  if (r.status && r.status !== 400) await fresh("full");
  return r;
}

// ---- reading, one request at a time. While the page is visible one goes out every 10 s, and which one
// depends on what is oldest for the page that is open, so a page with more to show doesn't ask more often.
let fails = 0, // refusals or silences in a row
  rest = 0, // until then the long answers are not asked for again
  VER, // the version this page came with
  BASE, // the counter that this is measured from
  DL = 0, // since when this page has seen a list being loaded, 0 = none is
  RATE; // lookups a minute, lately
const LAT = {}; // provider: its last answer times in ms
// Every wait is twice as long as the one before.
const pause = (max) => Math.min(max, 5 * 2 ** fails++) * 1000;
const LAST = {}; // when each was answered last, 0 or nothing = needed now
const REFUSED = new Set(); // whose last answer was an error: what the page has of it is older
const BEAT = 10000;
// Seconds between two answers of a kind.
const wants = (v) => ({
  full: 60,
  hist: 60,
  conf: 1e6,
  health: v === "home" || v === "settings" ? 60 : 180,
  // Nothing moves under the finger: no new lines while one is open or the page is scrolled down.
  log: v === "home" ? 60 : v !== "activity" || (LG.key === logKey() && (st.open || scrollY > 600)) ? 0 : 20,
  prof: v === "devices" ? 30 : 0,
  help: v === "devices" ? helpBeat() : 0,
  // On every page of one that follows, for the address of the main blocker.
  follow:
    !S || !S.follow
      ? 0
      : v === "settings"
        ? joining()
          ? 1
          : pairing()
            ? 5
            : 30
        : S.follow === "none"
          ? 0
          : 300,
  // A list that is being loaded is worth a look at every beat, but not for ever.
  live: DL && Date.now() - DL < 36e4 ? 10 : v === "activity" ? 60 : 30,
});
// The most overdue kind, or "" if nothing is due. `force`: only what is needed now.
function due(v, now, force) {
  let best = "",
    most = 0.95;
  const w = wants(v);
  for (const k in w) {
    if (now < rest && (k === "full" || k === "conf")) continue;
    const late = !w[k] ? 0 : LAST[k] ? (now - LAST[k]) / w[k] / 1000 : 1e9;
    if (late > most && (!force || late === 1e9)) {
      most = late;
      best = k;
    }
  }
  return best;
}
const ASK = {
  full: () => stats("/api/stats"),
  live: () => stats("/api/stats?view=live"),
  hist: async () => {
    try {
      HI = await get("/api/history");
    } catch (e) {
      // 503: no memory for the counters. 404: a version without them. The cards that need them stay out.
      if (e.status !== 404 && e.status !== 503)
        throw ((HI ||= { now: 0, hours: [], none: e.status, _at: 1 }), e);
      HI = { now: 0, hours: [], none: e.status };
    }
    HI._at = Date.now();
  },
  conf: async () => {
    CF = await get("/api/config");
  },
  health: async () => {
    HL = await get("/api/health");
  },
  log: () => readLog(),
  help: async () => {
    try {
      await readHelp();
    } catch (e) {
      if (e.status) HP ||= { err: e.status };
      throw e;
    }
  },
  follow: () => readFollow(),
  prof: async () => {
    try {
      PR = await get("/api/profiles");
    } catch (e) {
      if (e.status) PR ||= { err: e.status };
      throw e;
    }
  },
};
async function stats(path) {
  const was = S,
    asked = Date.now(),
    now = await get(path);
  fits(now.version);
  S = merge(was, now);
  S._at = Date.now();
  LAST.live = S._at;
  REFUSED.delete("live");
  const q = S.dns && S.dns.queries;
  if (!BASE || q < BASE.q) BASE = { q, at: S._at };
  else if (S._at - BASE.at > 9000) {
    RATE = ((q - BASE.q) * 6e4) / (S._at - BASE.at);
    BASE = { q, at: S._at };
  }
  for (const u of S.upstreams || [])
    if (u.ok || u.failed)
      (LAT[u.name] = [...(LAT[u.name] || []), u.latencyMs]).splice(0, LAT[u.name].length - 40);
  watchList(asked, path === "/api/stats");
  // Someone changed the rules, or it restarted: the parts that the short answer leaves out are old.
  if (path !== "/api/stats" && changed(was, now)) LAST.full = LAST.conf = LAST.hist = 0;
}
// After an update the open page is the one of the old version: it has to be fetched again. Not while
// something typed would be lost; then it says so and looks again with the next answer.
function fits(v) {
  VER ||= v;
  st.old = v === VER ? 0 : 1;
  if (st.old && !hold && !dirty() && !document.querySelector("dialog[open]")) location.reload();
}
// The short answer has no rules, list settings, update address and restart details: keep the last ones.
function merge(was, now) {
  if (now.rules || !was) return now;
  const { rules, restart, updateUrl, blocklist: b } = was;
  return { rules, restart, updateUrl, ...now, blocklist: { url: b.url, time: b.time, ...now.blocklist } };
}
const changed = (a, b) =>
  !a ||
  !a.rules ||
  a.version !== b.version ||
  a.hostname !== b.hostname ||
  b.uptimeSec < a.uptimeSec ||
  JSON.stringify(a.rulesState) !== JSON.stringify(b.rulesState);

let timer,
  running = null,
  hold = 0; // 1: an upload, 2: a check, 3: both. The blocker serves one request at a time, so nothing else may wait in line
// check.js: the last or running check: null, or {on: running, end: stops it, v: there is a verdict, ok, bad, t: title, x: text}
let TR = null;
// Ends a running check at once, without a result: nobody waits for it any more, or something else has to be
// asked. Others get their turn right away.
function endCheck() {
  if (!TR || !TR.on) return;
  TR.end.abort();
  TR = null;
  hold &= ~2;
}
function refresh() {
  clearTimeout(timer);
  if (hold || st.ph !== "in") return Promise.resolve();
  return (running ||= round().finally(() => {
    running = null;
    schedule();
  }));
}
async function round() {
  let k = document.hidden
    ? "live"
    : due(st.v, Date.now()) || (st.lost || (S && S.upstreamTest) ? "live" : "");
  for (; k && !hold && st.ph === "in"; k = document.hidden ? "" : due(st.v, Date.now(), 1)) {
    const v = st.v;
    try {
      LAST[k] = 1; // asked; a change that needs it again sets 0
      await ASK[k]();
      REFUSED.delete(k);
      if (LAST[k] === 1) LAST[k] = Date.now();
      if (st.lost) {
        st.lost = fails = rest = 0;
        toast("Connected again");
      }
      if (st.busy) {
        st.busy = 1;
        if (LAST.full && LAST.conf) st.busy = fails = rest = 0;
      }
    } catch (e) {
      if (LAST[k] === 1) LAST[k] = 0;
      if (e.status) REFUSED.add(k);
      if (e.status === 401) return signedOut();
      const long = k === "full" || k === "conf";
      if (e.status && k !== "live" && !long)
        LAST[k] = Date.now(); // it answers, just not this one
      else {
        LAST[k] = 0;
        // Nothing to show yet: the screen that says what is wrong, not grey shapes for ever.
        if (st.first && !(e.status && S)) return away(e);
        rest = Date.now() + pause(e.status ? 60 : 20);
        // It answers with an error, mostly for lack of memory. The short answer needs much less.
        if (e.status) st.busy = long ? 1 : 2;
        else st.lost ||= (S && S._at) || Date.now();
        if (!e.status || !long) return draw();
        LAST.live = 0;
        continue;
      }
    }
    // With the page of that moment complete: no half filled screens on the first view.
    if (v === st.v && !(st.first && !(LAST.full && LAST.hist && (LAST.conf || st.busy)))) {
      st.first = 0;
      draw();
    }
  }
}
function schedule() {
  clearTimeout(timer);
  if (hold || st.ph !== "in") return;
  timer = setTimeout(
    refresh,
    document.hidden
      ? 60000
      : st.lost || st.busy === 2
        ? Math.max(1000, rest - Date.now())
        : S && (S.upstreamTest || joining())
          ? 1000
          : due(st.v, Date.now(), 1)
            ? 0
            : BEAT,
  );
}
// Reads these kinds as soon as the line is free.
// True: all of it was, without an error. A running check gives way, as somebody is doing something else now.
async function fresh(...what) {
  endCheck();
  for (const k of what) LAST[k] = 0;
  rest = 0;
  if (running) await running;
  await refresh();
  return st.ph === "in" && what.every((k) => LAST[k] && !REFUSED.has(k));
}
// The same before something is sent that depends on it: which device has an address, which list is there.
// False: that isn't known, and it was said.
async function sure(...what) {
  if (await fresh(...what)) return true;
  if (st.ph === "in")
    toast(
      hold
        ? "Wait until the file is sent, then try again."
        : what.some((k) => REFUSED.has(k))
          ? "The blocker can’t say right now how things are, so nothing was changed. Try again in a moment."
          : plain(""),
      null,
      1,
    );
  return false;
}
document.addEventListener("visibilitychange", () => {
  if (st.ph !== "in") return;
  if (document.hidden) return schedule();
  // Back after a while: everything that is overdue at once, not one part every ten seconds.
  const w = wants(st.v);
  for (const k in w) if (w[k] && Date.now() - LAST[k] > w[k] * 1000) LAST[k] = 0;
  refresh();
});

// ---- time. The blocker counts days in its own time zone.
const stampMs = (t) => {
  const m = /^(\d{4})-(\d\d)-(\d\d) (\d\d):(\d\d)/.exec(t || "");
  return m && Date.UTC(m[1], m[2] - 1, m[3], m[4], m[5]);
};
// The real time now, in ms: the blocker's if it knows it, as a browser's clock can be wrong too.
const nowMs = () => (HI && HI.now ? HI.now * 1000 + Date.now() - HI._at : Date.now());
const mine = (ms) => -new Date(ms).getTimezoneOffset() * 60000;
// How far the blocker's clock is ahead of UTC, in ms, to the quarter of an hour.
function zoneMs() {
  const t = S && S.timeSynced && stampMs(S.now);
  if (!t) return mine(Date.now());
  return Math.round((t + 30000 - (nowMs() - Date.now() + S._at)) / 9e5) * 9e5;
}
// How far a named zone is ahead of UTC at that time. Kept for each quarter of an hour: a drawing asks
// for a week of hours, and the browser takes long to answer.
const OFF = {};
const off1 = (z, ms) => {
  const o = (OFF[z] ||= {
    f: new Intl.DateTimeFormat("sv", { timeZone: z, dateStyle: "short", timeStyle: "short" }),
  });
  ms -= ms % 9e5;
  return (o[ms] ??= Date.parse(o.f.format(ms).replace(" ", "T") + "Z") - ms);
};
// The blocker's zone at another time than now, with its own rules for summer time. A zone that isn't in
// the table follows the browser's if they agree now, or stays as it is.
function zoneAt(ms, zone) {
  try {
    const z = CF && TZ.find((x) => x[1] === CF.tz)[2].split(" ")[0];
    if (z && off1(z, nowMs()) === zone) return off1(z, ms);
  } catch {}
  return zone === mine(nowMs()) ? mine(ms) : zone;
}
// Day number, hour and minute there.
function there(ms, zone) {
  const x = ms + zoneAt(ms, zone);
  return { n: Math.floor(x / 864e5), h: Math.floor(x / 36e5) % 24, m: Math.floor(x / 6e4) % 60 };
}
const span = (s) =>
  s >= 172800
    ? many(Math.floor(s / 86400), "day", "days")
    : s >= 7200
      ? many(Math.floor(s / 3600), "hour", "hours")
      : many(Math.max(1, Math.round(s / 60)), "minute", "minutes");
// A time of the blocker's clock ("2026-12-30 02:04") in words, seen from its own now.
function when(t) {
  const a = stampMs(t),
    b = stampMs(S.now);
  if (!a || !b) return "";
  const d = Math.floor(b / 864e5) - Math.floor(a / 864e5),
    at = " at " + ti(t.slice(11));
  if (d === 0) return (+t.slice(11, 13) < 5 ? "last night" : "today") + at;
  if (d === 1) return "yesterday" + at;
  if (d === -1) return "tomorrow" + at;
  if (d > 1 && d < 7) return d + " days ago";
  const [y, m, q] = t.slice(0, 10).split("-");
  return "on " + df.format(new Date(y, m - 1, q)) + (d < 0 ? at : "");
}
// The next "02:00".
function daily(q) {
  const now = S.now.slice(11),
    later = q > now;
  return (
    (+q.slice(0, 2) < 5 && (!later || now < "05") ? "tonight" : later ? "today" : "tomorrow") + " at " + ti(q)
  );
}

// ---- the last seven days, as days of 24 hours, oldest first, today last. null = no data.
// Two hours with the same name (the end of summer time) are added up, a skipped one stays empty.
const ZERO = { q: 0, b: 0, m: 0, s: 0, tb: 0, tm: 0, ts: 0 };
const sum = (a) =>
  a.reduce(
    (r, x) => {
      if (x) for (const k in r) r[k] += x[k];
      return r;
    },
    { ...ZERO },
  );
function days(hi, zone) {
  if (!hi || !hi.now || !hi.hours.length) return null;
  const now = there(hi.now * 1000, zone),
    H = Array.from({ length: 7 }, () => Array(24).fill(null));
  for (const [t, q, b, m, s, tb, tm, ts] of hi.hours) {
    const at = there(t * 1000, zone),
      d = 6 - (now.n - at.n);
    if (d >= 0 && d < 7) H[d][at.h] = sum([H[d][at.h], { q, b, m, s, tb, tm, ts }]);
  }
  H[6][now.h] ||= { ...ZERO };
  // The same hour yesterday and today, up to now: what the busy hours and the shares are made from.
  const L = [
    ...H[5].map((x, i) => [i, x]).slice(now.h + 1),
    ...H[6].map((x, i) => [i, x]).slice(0, now.h + 1),
  ];
  return { H, now, L, T: sum(H[6]), D: sum(L.map((a) => a[1])) };
}
// The last 30 days, oldest first, today last: [day number, totals]. The blocker adds up the finished ones.
// null = no data. `part`: the hours of the day that are known, if some are missing.
function month({ days }, { now, T, H }) {
  const by = new Map(days.map((d) => [d[0], d]));
  return Array.from({ length: 30 }, (_, i) => {
    const n = now.n - 29 + i,
      [, q, b, had, of] = by.get(n) || [];
    return [
      n,
      i === 29
        ? T
        : of
          ? { ...ZERO, q, b, part: had < of ? `${had} of ${of} hours` : "" }
          : i === 28 && H[5].some(Boolean)
            ? sum(H[5]) // just after midnight the blocker hasn't added it up yet
            : null,
    ];
  });
}
// Yesterday's blocked lookups up to this minute, or null if too many of those hours are missing.
function yesterday({ H, now }) {
  const y = H[5].slice(0, now.h + 1);
  if (y.filter(Boolean).length < Math.max(1, 0.8 * (now.h + 1))) return null;
  return sum(y.slice(0, now.h)).b + ((y[now.h] ? y[now.h].b : 0) * now.m) / 60;
}

// ---- devices: everything that asked since the last start or has a name or a pause, with today's numbers
// where they are known. `ip` is the hardware address for a device that has no address now.
const client = (ip) => S.clients.find((c) => idOf(c) === ip),
  // Not known yet: "" or zeros.
  macOf = (c) => (c && c.mac !== "00:00:00:00:00:00" && c.mac) || "",
  idOf = (c) => c.ip || macOf(c);
function devices() {
  const by = new Map(),
    T = HI && HI.today,
    t = T && T.devicesOn && (HI.now || T.devices.length) ? T.devices : null;
  for (const c of S.clients)
    if (idOf(c))
      by.set(idOf(c), {
        ...c,
        ip: idOf(c),
        mac: macOf(c),
        off: c.banned,
        q: t ? 0 : c.blocked + c.allowed,
        b: t ? 0 : c.blocked,
      });
  for (const d of t || []) {
    const ip = idOf(d),
      was = by.get(ip) || { off: false, q: 0, b: 0 };
    if (ip) by.set(ip, { ...was, ip, mac: macOf(d) || macOf(was), q: was.q + d.n, b: was.b + d.b });
  }
  return { list: [...by.values()], today: !!t };
}
// Since when today's names and devices are counted: a restart, clearing the log and changing what is
// stored start over.
function sinceWords() {
  const t = HI && HI.today && HI.today.since;
  if (!t) return "since the last start";
  const a = there(t * 1000, zoneMs());
  return a.h + a.m ? "since " + clk(t * 1000) : "today";
}
const me = () => (HI && HI.you) || "",
  // A name as people see it: without what can't be seen, and look-alike forms of a letter as one.
  seen1 = (n) =>
    n
      .normalize("NFKC")
      .replace(/\p{Default_Ignorable_Code_Point}/gu, "")
      .toLowerCase(),
  alike = (n) => seen1(n).replace(/\s/g, ""),
  // A found name that is written like an address, whatever stands between its groups: IPv4, hardware address,
  // IPv6. Whole words only, or "Tab A 10 1" is one too. (Older Safari knows no "not after".)
  ADDR = [
    /(^|[^\p{L}\p{N}])\p{Nd}{1,3}([\p{P}\p{S}\s]+\p{Nd}{1,3}){3}(?![\p{L}\p{N}])/u,
    /(^|[^\p{L}\p{N}])[\da-f]{2}([\p{P}\p{S}\s]+[\da-f]{2}){5}(?![\p{L}\p{N}])/u,
    /::|(^|[^\p{L}\p{N}])(fe80|[\da-f]{1,4}(([\p{P}\p{S}\s]+[\da-f]{1,4}){7}|(--|__)[\da-f]{1,4}))(?![\p{L}\p{N}])/u,
  ],
  // What this page calls a group or a device itself.
  OURS = /^(everyone(else)?|alldevices|unknowndevice)$|this(device|one)$/,
  // A device's name: the owner's, or else the one that the blocker found. That one is only a claim, as any
  // device can call itself anything.
  nameOf = (c) => (c && (c.name || c.found)) || "",
  // The one place that turns an address into what a device is called. With the address if the name alone
  // could mean another one. No device can change how the owner's names look, so a found name is the one that
  // gives way, also to one that differs only by a dash or the like.
  label = (ip) => {
    const c = client(ip),
      n = nameOf(c);
    if (!n) return ip || "unknown device";
    const as = (x) => (c.name ? alike(x) : alike(x).replace(/[\p{P}\p{S}]/gu, "")),
      me1 = as(n);
    return /\d(\.\d+){3}|([\da-f]{2}:){5}/.test(alike(n)) ||
      (!c.name && (OURS.test(me1) || ADDR.some((r) => r.test(seen1(n))))) ||
      S.clients.some((x) => idOf(x) !== ip && [x.name, !c.name && x.found].some((y) => y && as(y) === me1))
      ? `${n} (${ip})`
      : n;
  },
  // Those with a name first; numbers in addresses count as numbers.
  byName = (a, b) =>
    !nameOf(a) - !nameOf(b) || label(a.ip).localeCompare(label(b.ip), undefined, { numeric: true }),
  isMe = (ip) => !!ip && ip === me();

// ---- a site from anything pasted: a full address, a port, a trailing dot. "" if there is none in it.
// `one`: a single word like "nas" will do.
function site(v, one) {
  v = v
    .trim()
    .toLowerCase()
    .replace(/^[a-z][a-z0-9+.-]*:\/\//, "")
    .split(/[/?#\s]/)[0]
    .replace(/^.*@/, "")
    .replace(/:\d+$/, "")
    .replace(/^\*?\./, "")
    .replace(/\.$/, "");
  try {
    v = new URL("http://" + v).hostname;
  } catch {
    return "";
  }
  return v.length < 254 &&
    (/^([a-z0-9_-]{1,63}\.)+[a-z][a-z0-9-]+$/.test(v) || (one && /^[a-z0-9_-]{1,63}$/.test(v)))
    ? v
    : "";
}

// A rule with "*" in the form that the blocker keeps (rules::normaliseRule()), or "". "**.a.example" is a name.
function starred(v) {
  v = v
    .trim()
    .toLowerCase()
    .replace(/^[a-z][a-z0-9+.-]*:\/\//, "")
    .split(/[/?#\s]/)[0]
    .replace(/:\d+$/, "")
    .replace(/\*+/g, "*")
    .replace(/^\.+|\.+$/g, "");
  if (v.includes("..")) return "";
  // What is under a rule is covered anyway.
  while (/^\*\..*\*/.test(v)) v = v.slice(2);
  return (
    site(v) ||
    (/^[a-z0-9_.*-]{1,100}$/.test(v) &&
    v.includes("*") &&
    !/^\*\.[^*]*\./.test(v) &&
    /[a-z0-9].*[a-z0-9]/.test(v)
      ? v
      : "")
  );
}
// Whether a name fits such a rule, as blocklist::Pattern does it.
function starFits(p, n) {
  const s = p.split("*"),
    a = s.shift(),
    z = s.pop();
  let at = 0;
  if (a) {
    at = ("." + n).indexOf("." + a);
    if (at < 0) return false;
    at += a.length;
  }
  for (const x of s) {
    at = n.indexOf(x, at);
    if (at < 0) return false;
    at += x.length;
  }
  return at + z.length <= n.length && n.endsWith(z);
}

// ---- the lookups page: newest first, kept while the page is open
const LG = { rows: [], newest: 0, reset: null, level: "", more: false, key: "", wait: 0 };
const LOGMAX = 600;
const logKey = () => [st.flt === "b", st.dev, st.q].join("|");
function logPath(p) {
  const q = new URLSearchParams(p);
  if (st.dev) q.set("client", st.dev);
  if (st.q) q.set("q", st.q);
  if (st.flt === "b") q.set("outcome", "blocked");
  return "/api/log?" + q;
}
const stamped = (j) => j.records.map((r) => ({ ...r, at: Date.now() - r.ageMs }));
// The next part: what is new, or, after a change of the filter or the log, everything again.
async function readLog(older) {
  if (st.v !== "activity") {
    JB = stamped(await get("/api/log?outcome=blocked&limit=40"));
    return;
  }
  const key = logKey(),
    again = LG.key !== key || LG.reset == null;
  let j;
  // Erased, too much new, or another filter: from the start.
  const all = async () => {
    j = await get(logPath({ limit: 100 }));
    if (key === logKey()) Object.assign(LG, { rows: stamped(j), more: j.more });
  };
  if (older && !again) {
    j = await get(
      logPath({ limit: 100, before: LG.rows.length ? LG.rows[LG.rows.length - 1].seq : LG.newest }),
    );
    if (key !== logKey()) return;
    if (j.reset === LG.reset) {
      LG.rows.push(...stamped(j));
      LG.more = j.more;
      return;
    }
    await all();
  } else if (again) await all();
  else {
    j = await get(logPath({ limit: 100, since: LG.newest }));
    if (j.reset === LG.reset && !j.more) {
      if (key === logKey()) LG.rows = [...stamped(j), ...LG.rows].slice(0, LOGMAX);
    } else await all();
  }
  if (key !== logKey()) return; // typed on: the next answer is on its way
  Object.assign(LG, { key, reset: j.reset, newest: j.newest, level: j.level, available: j.available });
}
// Outcomes as the page shows them: colour, icon, word.
const OUT = {
  b: ["s-or", "blocking", "Blocked"],
  s: ["s-ye", "go", "Sent on"],
  m: ["s-st", "mem", "From memory"],
  o: ["s-st", "mem", "Old answer"], // no DNS provider answered
  l: ["s-in", "home", "Answered here"],
  r: ["s-in", "next", "Redirected"],
  p: ["s-in", "pause", "Device paused"],
  c: ["s-in", "pause", "Bedtime or pause"],
  q: ["s-or", "devices", "Blocked by profile"],
  e: ["s-in", "search", "Safe search"],
  f: ["s-in", "warn", "No answer"],
};
const KIND = {
  blocked: "b",
  forwarded: "s",
  cached: "m",
  local: "l",
  rewritten: "r",
  banned: "p",
  failed: "f",
};
// A phone asks for the same name two or three times at once. Same device, same name and same result within
// five minutes is one line. `id` stays the same while newer ones join.
function group(rows) {
  const by = new Map();
  for (const r of rows) {
    const o =
        r.by === "closed"
          ? "c"
          : r.by === "stale"
            ? "o"
            : (r.by === "profile" && { blocked: "q", rewritten: "e" }[r.outcome]) || KIND[r.outcome] || "f",
      id = [r.client, r.name, o === "m" ? "s" : o, Math.floor(r.at / 3e5)].join("|"),
      g = by.get(id);
    if (g) g.x++;
    // by and leads: what the name led to, if that decided.
    else
      by.set(id, {
        id,
        n: r.name,
        ip: r.client,
        o,
        t: r.at,
        ms: r.ms,
        x: 1,
        by: r.by,
        leads: r.leadsTo,
      });
  }
  return [...by.values()];
}

// ---- what needs attention: words by code, the most important first. The codes come from the blocker,
// clock_zone from this page.
const ISS = {
  dns_down: [
    "The blocker isn’t answering lookups.",
    "Devices that use it have no internet right now. It tries again every 10 seconds. If this stays, restart it or set your router’s DNS back to automatic.",
    "Restart",
  ],
  storage_unreadable: [
    "The blocker can’t read its storage.",
    () =>
      "Nothing is blocked. Your own sites, pauses and redirects are off, and any limits and bedtimes of profiles. " +
      (S.storage === "broken"
        ? "Erasing it failed too, so its memory is probably defective."
        : "Nothing was erased. Unplug the blocker for a few seconds first."),
    "Start empty",
  ],
  upstream_down: [
    "The blocker can’t reach its DNS providers.",
    () =>
      "Check that your internet works." +
      (S.oldAnswers ? " Meanwhile, names it looked up before get their last known answer." : ""),
  ],
  rules_off: ["Your own sites are switched off after a failed start.", "They are still stored.", "Try again"],
  blocklist_empty: ["No blocklist loaded.", "Almost nothing is blocked.", "Update now"],
  plain_fallback: [
    "Lookups are not encrypted right now.",
    "Your internet provider can see them. This ends by itself.",
  ],
  ota_rolled_back: ["The last update didn’t work and was undone.", () => `You are on ${S.version}.`],
  task_stalled: ["Part of the blocker stopped.", "It restarts by itself."],
  crashed: [
    "The blocker restarted after an error.",
    "If it happens again, please report it.",
    "Copy support info",
  ],
  fs_low: ["Not enough storage for the next blocklist.", "Choose a smaller list.", "Choose a list"],
  temp_high: ["The blocker is too hot.", "Give it some air."],
  rules_incomplete: ["Some of your own sites couldn’t be read.", "The Blocking page says which.", "Show"],
  profiles_incomplete: [
    "Limits of some devices may be missing.",
    "The saved profiles couldn’t be read completely. Restart the blocker first.",
    "Restart",
  ],
  bans_incomplete: [
    "Paused devices may be online again.",
    "The saved pauses couldn’t be read completely. Restart the blocker first.",
    "Restart",
  ],
  rewrites_incomplete: ["Some redirects couldn’t be read.", "The Blocking page says what to do.", "Show"],
  blocklist_on_flash: [
    "The blocklist is read from flash, so answers take longer.",
    "Restart the blocker to load it into memory.",
    "Restart",
  ],
  blocklist_stale: ["The blocklist is more than 2 days old.", "Blocking still works.", "Update now"],
  blocklist_update_failed: [
    "The last blocklist update failed.",
    "The old list stays active and the blocker tries again every hour.",
  ],
  follow_stale: [
    "No copy from the main blocker for a day.",
    "Blocking goes on with what was copied before.",
    "Show why",
  ],
  devices_incomplete: ["Some device names couldn’t be read.", "The Devices page says what to do.", "Show"],
  clock_unsynced: ["The clock isn’t set.", "Schedules and updates are waiting."],
  clock_zone: ["The blocker’s clock isn’t on your time zone.", () => ahead(), "Use my time zone"],
  wifi_weak: ["Weak Wi-Fi.", "Move the blocker closer to the router or an access point, then restart it."],
  dns_slow: ["Lookups were slow in the last few minutes.", ""],
  queries_dropped: ["Some lookups were refused.", "One device may be asking far too often.", "Show devices"],
  heap_low: ["The blocker is very busy.", "If this stays for an hour, restart it."],
};
ISS.socket_pressure = ISS.heap_low;
// These two decide what every page shows.
const FAIL = /^(dns_down|storage_unreadable)$/;
const zoneGap = () => (S && S.timeSynced && HI && HI.now ? mine(nowMs()) - zoneMs() : 0);
function ahead() {
  const g = zoneGap() / 36e5;
  return `Yours is ${n1.format(Math.abs(g))} ${Math.abs(g) === 1 ? "hour" : "hours"} ${g > 0 ? "ahead" : "behind"}.`;
}
// Lists, rules, pauses and redirects are all missing then. Older firmware doesn't say.
const noStore = () => (S.storage || "ok") !== "ok",
  mute = () => S.dnsRunning === false;
// Known problems in the order above. Pausing is not one: it has its own notice.
function issues() {
  const c = new Set((HL && HL.issues) || []);
  if (S.plainFallback) c.add("plain_fallback");
  const r = S.rulesState;
  if (r.skipped) c.add("rules_off");
  if (r.blockIncomplete || r.allowIncomplete || r.timedIncomplete) c.add("rules_incomplete");
  if (S.devicesIncomplete) c.add("devices_incomplete");
  if (zoneGap()) c.add("clock_zone");
  if (c.has("heap_low")) c.delete("socket_pressure");
  // The statistics are newer than the list of problems.
  c[mute() ? "add" : "delete"]("dns_down");
  c[noStore() ? "add" : "delete"]("storage_unreadable");
  // One cause, one message.
  if (noStore())
    for (const k of c) if (/^(blocklist|rules|devices|profiles|bans|rewrites|fs)_/.test(k)) c.delete(k);
  return Object.keys(ISS).filter((k) => c.has(k));
}
const issWords = (c) => [ISS[c][0], typeof ISS[c][1] === "function" ? ISS[c][1]() : ISS[c][1], ISS[c][2]];

// ---- blocklist results, by how they start
function listWords(r) {
  for (const [k, t] of [
    ["updated", ""],
    ["unchanged", ""],
    ["no url", "The list has no address."],
    ["network error", "The list’s website couldn’t be reached."],
    ["http error: HTTP 404", "The list isn’t at its address any more."],
    ["http error", "The list’s website answered with an error."],
    ["invalid list", "That file isn’t a blocklist for this blocker."],
    ["not enough flash", "The list is too big. Up to 900,000 names fit."],
    ["filesystem error", "The blocker’s storage failed."],
    ["install failed", "The new list couldn’t be loaded."],
  ])
    if ((r || "").startsWith(k)) return t;
  return "The update failed.";
}

// ---- versions
function newer(a, b) {
  const x = String(a).split("."),
    y = String(b).split(".");
  for (let i = 0; i < 3; i++) if ((+x[i] || 0) !== (+y[i] || 0)) return (+x[i] || 0) > (+y[i] || 0);
  return false;
}
