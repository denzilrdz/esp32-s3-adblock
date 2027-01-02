// Simulated device API for the dashboard demo on GitHub Pages (tools/build_demo.py).
//
// Loaded before the real dashboard script (src/web/page/, unchanged), it answers the page's
// '/api/...' calls (fetch and XMLHttpRequest) in the browser, so the demo always shows the dashboard
// the firmware ships. Nothing leaves the browser. The traffic model follows a household
// of about ten devices: quiet nights, busy evenings, ~20 % blocked, bursts when an app
// opens. State lives in sessionStorage so a reload continues where it left off.
"use strict";
(() => {
  const VERSION = "__VERSION__";
  const KEY = "demo.state";
  const SITE = new URL("../", location.href).href;
  // The lists of the project: file, names. Asked for on the site itself on a real board.
  const LISTS = { light: ["", 181442], balanced: ["-balanced", 261132], strong: ["-strong", 398449] };
  const listFile = (id) => SITE + `blocklist${LISTS[id][0]}.bin`;
  const DEFAULT_LIST = listFile("light");
  const realFetch = window.fetch.bind(window);
  const MIN = 60000;

  // ---- traffic model --------------------------------------------------------------
  // Queries per minute for each local hour (a home: TVs and phones in the evening).
  const HOURLY = [12, 9, 8, 7, 8, 10, 18, 32, 42, 36, 34, 36, 40, 38, 36, 38, 44, 52, 64, 72, 76, 68, 44, 24];
  const f = Math.floor;
  const hash = (n) => {
    const x = Math.sin(n * 12.9898) * 43758.5453;
    return x - Math.floor(x);
  };
  function hourly(t) {
    const d = new Date(t),
      h = d.getHours() + d.getMinutes() / 60,
      i = Math.floor(h),
      f = h - i;
    return HOURLY[i] * (1 - f) + HOURLY[(i + 1) % 24] * f;
  }
  // A burst (an app or a TV starting up) in some 10-minute windows: tracker heavy.
  function burst(t) {
    const w = Math.floor(t / (10 * MIN));
    if (hash(w) > 0.55) return 0;
    const c = (w + 0.15 + 0.7 * hash(w + 0.5)) * 10 * MIN,
      dx = (t - c) / (1.2 * MIN);
    return (1.2 + 2.2 * hash(w + 0.25)) * Math.exp(-dx * dx);
  }
  // No two days are alike, and at the weekend people are at home.
  const dayStart = (t) => new Date(t).setHours(0, 0, 0, 0),
    dayNo = (t) => Math.round((dayStart(t) - new Date(t).getTimezoneOffset() * MIN) / 864e5);
  let mood = [0, 0, 1]; // from, to, factor of the day asked for last
  function busy(t) {
    if (t < mood[0] || t >= mood[1]) {
      const from = dayStart(t),
        d = new Date(from);
      const home = d.getDay() % 6 ? 0.92 : 1.16;
      mood = [from, d.setDate(d.getDate() + 1), home * (0.88 + 0.24 * hash(dayNo(from)))];
    }
    return mood[2];
  }
  function rate(t) {
    const s = t / MIN,
      wobble = 1 + 0.18 * Math.sin(s / 7.3) + 0.12 * Math.sin(s / 2.1 + 1) + 0.08 * Math.sin(s * 1.37 + 2);
    return Math.max(0.5, busy(t) * hourly(t) * (wobble + burst(t)));
  }
  function blockShare(t) {
    const s = t / MIN;
    return Math.min(0.6, 0.2 + 0.05 * Math.sin(s / 13) + 0.03 * Math.sin(s / 3.1) + 0.08 * burst(t));
  }

  const CLIENTS = [
    ["192.168.1.10", "3c:22:fb:91:0a:4e", 14, 0.16, "Dana's laptop", "laptop"],
    ["192.168.1.11", "f0:18:98:6c:21:d3", 17, 0.24, "Dana's phone", "phone"],
    ["192.168.1.12", "a6:83:e7:3b:5f:90", 12, 0.22, "Sam's phone", "phone"],
    ["192.168.1.20", "00:11:32:7a:c4:08", 4, 0.03, "NAS", "other"],
    ["192.168.1.23", "b8:27:eb:19:e2:61", 6, 0.08],
    ["192.168.1.26", "02:00:5e:10:20:26", 5, 0.29, "", "", "Pine-Tab-8", "tablet"], // from here on: what was found
    ["192.168.1.27", "02:00:5e:10:20:27", 6, 0.38, "", "", "Bedroom TV", "tv"],
    ["192.168.1.28", "02:00:5e:10:20:28", 1, 0.12, "", "", "", "smart"],
    ["192.168.1.31", "64:1c:ae:52:9d:17", 21, 0.41, "Living room TV", "tv"],
    ["192.168.1.32", "dc:a6:32:8e:40:bb", 9, 0.33, "Kitchen tablet", "tablet"],
    ["192.168.1.40", "50:ec:50:0d:77:2a", 7, 0.47, "Speaker", "speaker"],
    ["192.168.1.41", "50:ec:50:0d:77:2a", 5, 0.58],
    ["192.168.1.47", "cc:50:e3:a1:3f:72", 3, 0.71, "Doorbell", "camera"],
    ["", "8c:85:90:2f:61:d4", 0, 0, "Old tablet", "tablet"], // has a name, but hasn't been seen
    ["", "8c:85:90:77:0b:1e", 2, 0.12, "Guest phone", "phone"], // another device has its address now
  ];

  // Names for the query log: [name, blocked by the list].
  const NAMES = [
    ["www.google.com", 0],
    ["i.ytimg.com", 0],
    ["googleads.g.doubleclick.net", 1],
    ["api.spotify.com", 0],
    ["app-measurement.com", 1],
    ["gateway.icloud.com", 0],
    ["www.wikipedia.org", 0],
    ["graph.instagram.com", 0],
    ["ssl.google-analytics.com", 1],
    ["occ-0-2794-2219.1.nflxso.net", 0],
    ["nas.home", 0],
    ["1.pool.ntp.org", 0],
    ["ads.samsung.com", 1],
    ["outlook.office365.com", 0],
    ["metrics.roku.com", 0],
    ["github.com", 0],
    ["s.youtube.com", 1],
    ["cdn.jsdelivr.net", 0],
    ["config.teams.microsoft.com", 0],
    ["api.weather.com", 0],
    ["23.1.168.192.in-addr.arpa", 0],
    ["device-metrics-us-2.amazon.com", 1],
    ["data.shop.example", 0],
    ["camera.example", 0],
  ];
  // Where a name leads, if that can decide: a tracker behind a name of the site, and an address at home.
  const LEADS = { "data.shop.example": "eu.collect.adtech.example", "camera.example": "192.168.1.47" };
  const LOG_MAX = 4800;

  // Profiles for some devices: ids and names as in lib/core/family/services.cpp, and the few names
  // that the demo blocks for each.
  const SERVICES = [
    ["youtube", "YouTube"],
    ["tiktok", "TikTok"],
    ["instagram", "Instagram"],
    ["threads", "Threads"],
    ["facebook", "Facebook and Messenger"],
    ["whatsapp", "WhatsApp"],
    ["snapchat", "Snapchat"],
    ["x", "X (Twitter)"],
    ["reddit", "Reddit"],
    ["discord", "Discord"],
    ["twitch", "Twitch"],
    ["netflix", "Netflix"],
    ["disney", "Disney+"],
    ["primevideo", "Prime Video"],
    ["spotify", "Spotify"],
    ["roblox", "Roblox"],
    ["minecraft", "Minecraft"],
    ["epic", "Fortnite and Epic Games"],
    ["steam", "Steam"],
    ["playstation", "PlayStation"],
    ["xbox", "Xbox"],
    ["telegram", "Telegram"],
    ["ai", "ChatGPT and other AI assistants"],
  ];
  const SERVICE_NAMES = {
    youtube: ["youtube.com", "ytimg.com", "googlevideo.com"],
    tiktok: ["tiktok.com", "tiktokv.com"],
    instagram: ["instagram.com"],
    netflix: ["netflix.com", "nflxso.net", "nflxvideo.net"],
    spotify: ["spotify.com"],
  };
  const LIMITS = { profiles: 8, devices: 96, rules: 64, bedtimes: 8 };
  const LISTED = NAMES.filter((n) => n[1])
    .map((n) => n[0])
    .concat("doubleclick.net", "google-analytics.com");

  function upstreamList(cfg) {
    const prov = [cfg.up_pri, cfg.up_sec].filter((p, i, a) => p !== "none" && a.indexOf(p) === i);
    const out = [];
    for (const p of prov) out.push([p + "-dot", true], [p + "-dot-2", true]);
    if (cfg.up_doh)
      for (const p of prov) if (p === "cloudflare") out.push([p + "-doh", true], [p + "-doh-2", true]);
    if (cfg.up_plain) for (const p of prov) out.push([p + "-udp", false]);
    return out.map(([name, encrypted], i) => ({
      name,
      encrypted,
      state: i === 0 || (i === 2 && /-dot$/.test(name)) ? "up" : "unknown",
      ok: 0,
      failed: 0,
      latencyMs: 0,
      w: i === 0 ? 0.985 : 0.015,
    }));
  }

  // Settings that an older visit in this tab doesn't have yet.
  const LATER = {
    cpu_mhz: 240,
    btn_pause: false,
    led: "off",
    led_pin: 48,
    cname: true,
    rebind: false,
    find_names: true,
    stale: true,
  };
  function fresh(now) {
    const cfg = {
      hostname: "s3adblock",
      ip_mode: "dhcp",
      ip_addr: "192.168.1.50",
      ip_mask: "255.255.255.0",
      ip_gw: "192.168.1.1",
      up_pri: "cloudflare",
      up_sec: "quad9",
      up_doh: true,
      up_plain: true,
      up_cip: "",
      up_cip2: "",
      up_cname: "",
      up_cdoh: false,
      pad: true,
      ad: true,
      blk_ttl: 10,
      ff_canary: true,
      icloud: false,
      priv_rev: true,
      tz: "UTC0",
      log: 2,
      rb_mode: "weekly",
      rb_day: 0,
      rb_time: "04:00",
      qlog: "full",
      help: true,
      ...LATER,
    };
    const day = new Date(now);
    day.setHours(2, 4, 0, 0);
    if (day > now) day.setDate(day.getDate() - 1);
    const st = {
      t: now - (3 * 1440 + 7 * 60 + 42) * MIN,
      boot: now - (3 * 1440 + 7 * 60 + 42) * MIN,
      restart: "power on",
      n: { q: 0, b: 0, tcp: 0, local: 0, cache: 0, fwd: 0, fail: 0, rw: 0 },
      clients: CLIENTS.map(([ip, mac, w, br, name, type, found, foundType]) => ({
        ip,
        mac,
        name: name || "",
        type: type || "",
        found,
        foundType,
        w,
        br,
        a: 0,
        b: 0,
        banned: ip === "192.168.1.47",
      })),
      ups: upstreamList(cfg),
      cfg,
      pauseUntil: 0,
      paused: false,
      logReset: 1,
      logFrom: 0,
      listsFrom: now - (3 * 1440 + 7 * 60 + 42) * MIN, // when names and devices were last forgotten
      cacheEntries: 0,
      testUntil: 0,
      rules: {
        block: ["metrics.roku.com", "telemetry.smart-plug.example"],
        allow: ["www.googleadservices.com", "click.redditmail.com"],
      },
      // Requests of the help page: one that can be allowed, one that the limits of Kids block.
      asks: [
        ["app-measurement.com", "192.168.1.41", "50:ec:50:0d:77:2a", 26],
        ["www.tiktok.com", "192.168.1.32", "dc:a6:32:8e:40:bb", 7],
      ].map(([name, ip, mac, m], i) => ({ id: i + 1, name, ip, mac, at: now - m * MIN, state: "waiting" })),
      allowUntil: [], // {d, end}: allow rules that end by themselves
      profiles: [
        {
          id: 1,
          name: "Kids",
          safeSearch: true,
          youtube: "moderate",
          services: ["tiktok", "instagram"],
          bedtimes: [{ days: [0, 1, 2, 3, 4], from: "21:00", to: "07:00" }],
          allow: ["wikipedia.org"],
          block: ["weather.com"],
          devices: ["a6:83:e7:3b:5f:90", "dc:a6:32:8e:40:bb"],
          pausedUntil: 0, // -1: until it is ended
        },
        {
          id: 2,
          name: "Living room",
          safeSearch: false,
          youtube: "strict",
          services: ["tiktok"],
          bedtimes: [{ days: [0, 1, 2, 3, 4, 5, 6], from: "23:30", to: "06:00" }],
          allow: [],
          block: [],
          devices: ["64:1c:ae:52:9d:17"],
          pausedUntil: 0,
        },
      ],
      rewrites: [
        { d: "nas.home", t: "192.168.1.20", k: "ipv4", end: 0 }, // 0: for good
        { d: "*.dev.home", t: "192.168.1.23", k: "ipv4", end: now + 42 * MIN },
        { d: "staging.example.com", t: "test-box.home", k: "alias", end: now + 17 * MIN },
      ],
      bl: {
        entries: LISTS.light[1],
        built: day.getTime() - 34 * MIN,
        lastAttempt: day.getTime(),
        lastOk: true,
        lastResult: "updated",
        url: DEFAULT_LIST,
        time: "02:00",
        source: "url",
        from: DEFAULT_LIST,
      },
      out: false,
    };
    return st;
  }

  // Moves the simulation forward to `to` in steps of up to 4 s, calling `onStep` after each.
  function advance(st, to, onStep) {
    const n = st.n;
    while (st.t < to) {
      const dt = Math.min(4000, to - st.t),
        t = st.t + dt / 2;
      if (st.paused && st.pauseUntil && t >= st.pauseUntil) st.paused = false;
      const q = (rate(t) * dt) / MIN,
        bs = st.paused ? 0 : blockShare(t),
        b = q * bs,
        rest = q - b;
      n.q += q;
      n.b += b;
      n.tcp += q * 0.004;
      n.local += rest * 0.03;
      n.rw += rest * 0.006;
      n.cache += rest * 0.58;
      n.fwd += rest * 0.387;
      n.fail += rest * 0.0025;
      st.cacheEntries = Math.min(4000, st.cacheEntries + rest * 0.6 - st.cacheEntries * (dt / (90 * MIN)));
      const live = st.clients.filter((c) => !c.banned),
        wa = live.reduce((s, c) => s + c.w * (1 - c.br), 0),
        wb = live.reduce((s, c) => s + c.w * c.br, 0);
      for (const c of live) {
        c.a += (rest * c.w * (1 - c.br)) / wa;
        c.b += (b * c.w * c.br) / wb;
      }
      const fwd = rest * 0.387,
        upNow = st.ups.filter((u) => u.state === "up");
      for (const u of upNow) {
        u.ok += fwd * u.w * 0.9993;
        u.failed += fwd * u.w * 0.0007;
        const base = /doh/.test(u.name) ? 38 : /quad9/.test(u.name) ? 27 : 19;
        u.latencyMs = Math.round(
          base + 9 * hash(Math.floor(st.t / 4000) + u.name.length) + (burst(t) > 1 ? 14 : 0),
        );
      }
      st.t += dt;
      if (onStep) onStep(st);
    }
  }

  // A rule with "*" fits like blocklist::Pattern: "*" is anything, from the start of any label.
  // The same as starFits() of the page.
  const fits = (p, name) => {
    const s = p.split("*"),
      a = s.shift(),
      z = s.pop();
    let at = 0;
    if (a) {
      at = ("." + name).indexOf("." + a);
      if (at < 0) return false;
      at += a.length;
    }
    for (const x of s) {
      at = name.indexOf(x, at);
      if (at < 0) return false;
      at += x.length;
    }
    return at + z.length <= name.length && name.endsWith(z);
  };
  const inZone = (name, zones) =>
    zones.find((z) => name === z || (z.includes("*") ? fits(z, name) : name.endsWith("." + z)));
  const timeOk = (t) => /^([01]?\d|2[0-3]):[0-5]\d$/.test(t);
  // demo/?state=noclock: the blocker doesn't know the time. demo/?state=damaged: some profiles can't be read.
  const STATE = new URL(location.href).searchParams.get("state"),
    clock = STATE !== "noclock",
    damaged = () => STATE === "damaged" && !st.mended;
  // ---- profiles
  const profileOf = (c) =>
    st.profiles.find((p) => c && ((!isShared(c) && p.devices.includes(c.mac)) || p.devices.includes(c.ip)));
  const minutes = (t) => 60 * Number(t.slice(0, 2)) + Number(t.slice(3));
  const DAY = 1440 * MIN;
  function untilText(t, now) {
    const d = new Date(t),
      two = (n) => String(n).padStart(2, "0");
    return (
      (t - now >= DAY ? ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"][d.getDay()] + " " : "") +
      two(d.getHours()) +
      ":" +
      two(d.getMinutes())
    );
  }
  // When the bedtime that holds at `at` ends; 0: none, Infinity: never.
  function bedtimeEnd(p, at) {
    if (!clock) return 0;
    let end = at;
    for (let more = true; more; ) {
      more = false;
      for (let back = -1; back <= 8; back++) {
        const day = new Date(at);
        day.setHours(0, 0, 0, 0);
        day.setDate(day.getDate() + back);
        for (const b of p.bedtimes) {
          if (!b.days.includes(day.getDay())) continue;
          const from = new Date(day),
            to = new Date(day);
          from.setMinutes(minutes(b.from));
          if (minutes(b.to) <= minutes(b.from)) to.setDate(to.getDate() + 1);
          to.setMinutes(minutes(b.to));
          if (from <= end && to > end) {
            end = to.getTime();
            more = true;
          }
        }
      }
    }
    return end === at ? 0 : end - at > 7 * DAY ? Infinity : end;
  }
  const endOf = (t, now) =>
    t === Infinity ? {} : { until: Math.floor(t / 1000), untilText: untilText(t, now) };
  // As in GET /api/profiles: state, pause and bedtime.
  function closedNow(p, now) {
    const pause = p.pausedUntil < 0 ? Infinity : p.pausedUntil > now ? p.pausedUntil : 0,
      bed = bedtimeEnd(p, now),
      out = { state: !pause && !bed ? "open" : pause >= bed ? "paused" : "bedtime" };
    if (pause) {
      out.pause = endOf(pause, now);
      const back = pause === Infinity ? 0 : bedtimeEnd(p, pause);
      if (back) out.pause.then = endOf(back, now);
    }
    if (bed) out.bedtime = endOf(bed, now);
    return out;
  }
  const closureText = (c) =>
    (c.state === "paused" ? "paused" : "bedtime") +
    ((e) =>
      (e.untilText ? " until " + e.untilText : "") +
      (e.then ? ", then bedtime" + (e.then.untilText ? " until " + e.then.untilText : "") : ""))(
      c.state === "paused" ? c.pause : c.bedtime,
    );
  const SAFE =
    /^(www\.(google|bing|ecosia)\.[a-z.]+|((www|start)\.)?duckduckgo\.com|search\.brave\.com|pixabay\.com)$/;
  function familyVerdict(name, p, now) {
    if (!p) return null;
    const who = { profileId: p.id, profile: p.name },
      c = closedNow(p, now);
    if (/^mask(-h2)?\.icloud\.com$/.test(name)) return { outcome: "blocked", by: "private_relay", ...who };
    if (c.state !== "open")
      return c.state === "paused"
        ? { outcome: "blocked", by: "profile_pause", ...who, ...c.pause }
        : { outcome: "blocked", by: "bedtime", ...who, ...c.bedtime };
    const rule = (list) => inZone(name, list);
    const allowed = rule(p.allow);
    if (!allowed && rule(p.block))
      return { outcome: "blocked", by: "profile_block", ...who, rule: rule(p.block) };
    const service = SERVICES.find(([id]) => p.services.includes(id) && inZone(name, SERVICE_NAMES[id] || []));
    if (!allowed && service) return { outcome: "blocked", by: "service", ...who, service: service[1] };
    if (
      (p.safeSearch && SAFE.test(name)) ||
      (p.youtube !== "any" && /^((www|m)\.youtube|youtubei?\.googleapis)\.com$/.test(name))
    )
      return { outcome: "rewritten", by: "safe_search", ...who };
    return allowed ? { outcome: "forwarded", by: "profile_allow", ...who, rule: allowed } : null;
  }
  // What the page sent, checked roughly as on the board: a text says what is wrong.
  function readProfile(j) {
    const old = "id" in j ? st.profiles.find((p) => p.id === j.id) : null;
    if ("id" in j && !old) return [404, "this profile no longer exists"];
    if (old && "was" in j && j.was !== old.name)
      return [409, "this profile was changed or replaced meanwhile: reload the page"];
    const p = Object.assign(
      {
        name: "",
        safeSearch: false,
        helpPause: false,
        youtube: "any",
        services: [],
        bedtimes: [],
        allow: [],
        block: [],
      },
      { devices: [], pausedUntil: 0 },
      old,
    );
    if ("allow" in j !== "block" in j) return [400, "allow and block must be sent together"];
    for (const k of [
      "name",
      "safeSearch",
      "helpPause",
      "youtube",
      "services",
      "bedtimes",
      "allow",
      "block",
      "devices",
    ])
      if (k in j) p[k] = j[k];
    p.name = String(p.name).trim();
    if (!p.name || [...p.name].length > 32) return [400, "a profile needs a name of 1 to 32 characters"];
    const same = (n) => n.toLowerCase() === p.name.toLowerCase();
    if (same("Everyone") || st.profiles.some((x) => x !== old && same(x.name)))
      return [409, "there is already a profile with this name"];
    if (!old && st.profiles.length >= LIMITS.profiles) return [409, "there are already 8 profiles"];
    if (!p.services.every((s) => SERVICES.some(([id]) => id === s))) return [400, "this service is unknown"];
    if (p.bedtimes.length > LIMITS.bedtimes) return [400, "a profile can have 8 bedtimes"];
    if (!p.bedtimes.every((b) => b.days && b.days.length && timeOk(b.from) && timeOk(b.to)))
      return [400, "a bedtime needs at least one day, a start and an end"];
    p.allow = p.allow.map((d) => d.toLowerCase());
    p.block = p.block.map((d) => d.toLowerCase());
    if (!p.allow.concat(p.block).every(domainOk)) return [400, "not a valid domain"];
    if (p.allow.some((d) => p.block.includes(d)))
      return [400, "the same domain can't be allowed and blocked"];
    if (p.allow.length + p.block.length > LIMITS.rules)
      return [400, "too many rules in this profile (at most 64, and 3 KB of text)"];
    if (!p.devices.every((d) => lanIp(d) || MAC.test(d))) return [400, "not a valid device address"];
    p.devices = [...new Set(p.devices.map(deviceKey))];
    for (const x of st.profiles) if (x !== old) x.devices = x.devices.filter((d) => !p.devices.includes(d));
    if (old) Object.assign(old, p);
    else {
      p.id = 1;
      while (st.profiles.some((x) => x.id === p.id)) p.id++;
      st.profiles.push(p);
    }
    return [200, JSON.stringify({ id: p.id })];
  }
  const MAC = /^([0-9a-f]{2}:){5}[0-9a-f]{2}$/i;
  function deviceKey(d) {
    const c = st.clients.find((x) => x.ip === d);
    return c ? (isShared(c) ? c.ip : c.mac) : d.toLowerCase();
  }
  const profileFile = ({ id, pausedUntil, ...p }) => p;
  function profilesAnswer(now) {
    return {
      clock,
      incomplete: damaged(),
      limits: LIMITS,
      servicesChecked: "2026-12-31",
      services: SERVICES.map(([id, name]) => ({ id, name })),
      profiles: st.profiles.map((p) => ({ id: p.id, ...profileFile(p), ...closedNow(p, now) })),
    };
  }

  // ---- state ----------------------------------------------------------------------
  let st = null;
  try {
    st = JSON.parse(sessionStorage.getItem(KEY) || "null");
  } catch (e) {}
  if (st && st.cfg && !st.cfg.hostname) st.cfg.hostname = "s3adblock";
  if (st && st.bl && !st.bl.source) st.bl.source = "url";
  if (st && st.bl && st.bl.from === undefined)
    Object.assign(st.bl, { url: DEFAULT_LIST, from: DEFAULT_LIST });
  if (st && st.cfg && !st.cfg.ip_mode)
    Object.assign(st.cfg, {
      ip_mode: "dhcp",
      ip_addr: "192.168.1.50",
      ip_mask: "255.255.255.0",
      ip_gw: "192.168.1.1",
    });
  if (st && st.cfg && !st.cfg.qlog) st.cfg.qlog = "full";
  if (st && !st.allowUntil) st.allowUntil = [];
  if (st && !st.profiles) st.profiles = [];
  if (st && st.cfg) st.cfg = { ...LATER, ...st.cfg };
  if (st && !st.pair) st.pair = {};
  if (st && !st.logReset) Object.assign(st, { logReset: 1, logFrom: 0 });
  if (st && !st.listsFrom) st.listsFrom = st.boot;
  if (!st || !st.n) {
    const now = Date.now();
    st = fresh(now);
    advance(st, now);
  }
  if (!st.pair) st.pair = {};
  const save = () => {
    try {
      sessionStorage.setItem(KEY, JSON.stringify(st));
    } catch (e) {}
  };

  // ---- query log ------------------------------------------------------------------
  // One record per simulated query, made from its number, so a reload shows the same ones.
  // st.logFrom: records up to this number were erased. Kept in memory only, oldest first.
  let log = [],
    logSeq = 0;
  function logRecord(seq, at) {
    const live = st.clients.filter((c) => c.ip),
      total = live.reduce((s, c) => s + c.w, 0);
    let pick = hash(seq * 1.7) * total,
      c = live[0];
    for (const x of live) if ((pick -= x.w) <= 0 && (c = x)) break;
    const [name, listed] = NAMES[f(hash(seq * 2.3 + 0.7) * NAMES.length)],
      x = hash(seq * 3.1 + 0.3),
      has = (list) => !!inZone(name, list),
      ptr = name.endsWith(".arpa");
    let by = "";
    let outcome = x < 0.6 ? "cached" : x < 0.995 ? "forwarded" : "failed";
    // Now and then no provider answers in time. For some of these names there is an old answer.
    const old = st.cfg.stale && x >= 0.9975;
    if (old) outcome = "cached";
    const fam = c.banned || ptr ? null : familyVerdict(name, profileOf(c), at);
    const lead = leading(name);
    let leadsTo = "";
    if (c.banned) outcome = "banned";
    else if (ptr) outcome = "local";
    else if (fam && fam.outcome === "blocked") {
      outcome = "blocked";
      by = fam.by === "bedtime" || fam.by === "profile_pause" ? "closed" : "profile";
    } else if (st.rewrites.some((r) => r.d === name)) outcome = "rewritten";
    else if (
      !st.paused &&
      !has(st.rules.allow.concat(st.allowUntil.map((r) => r.d))) &&
      (listed || has(st.rules.block) || lead)
    ) {
      outcome = "blocked";
      if (lead) {
        by = lead.by === "rebind" ? "rebind" : "cname";
        leadsTo = lead.leadsTo;
      }
    }
    if (old && outcome === "cached") by = "stale";
    const ms =
      by === "stale"
        ? 2500
        : outcome === "forwarded"
          ? 14 + f(40 * hash(seq * 5.9))
          : outcome === "failed"
            ? 2500
            : f(1.2 * x);
    return {
      seq,
      at,
      client: st.cfg.qlog === "anon" ? "" : c.ip,
      name,
      qtype: ptr ? 12 : [1, 1, 1, 28, 28, 65][f(hash(seq * 4.3) * 6)],
      outcome,
      rcode: outcome === "failed" ? 2 : outcome === "local" ? 3 : 0,
      ms,
      ...(by ? { by } : {}),
      ...(leadsTo ? { leadsTo } : {}),
    };
  }
  // What blocks this name because of where it leads, or null.
  function leading(name) {
    const to = LEADS[name],
      own = to && inZone(to, st.rules.block);
    if (!to) return null;
    if (/^[\d.]+$/.test(to)) return st.cfg.rebind ? { outcome: "blocked", by: "rebind", leadsTo: to } : null;
    if (!st.cfg.cname) return null;
    if (own) return { outcome: "blocked", by: "block", rule: own, leadsTo: to };
    return { outcome: "blocked", by: "blocklist", rule: "adtech.example", leadsTo: to };
  }
  function fillLog(now) {
    const newest = f(st.n.q);
    if (st.cfg.qlog === "off") {
      log = [];
      st.logFrom = newest; // nothing asked meanwhile ever shows up
    } else {
      const from = Math.max(logSeq, st.logFrom, newest - LOG_MAX),
        gap = MIN / rate(now);
      let last = log.length ? log[log.length - 1].at : 0;
      for (let s = from + 1; s <= newest; s++) {
        last = Math.max(last, now - (newest - s + hash(s)) * gap);
        log.push(logRecord(s, last));
      }
      log = log.slice(-LOG_MAX);
    }
    logSeq = newest;
  }
  function eraseLog() {
    log = [];
    logSeq = st.logFrom = f(st.n.q);
    st.logReset++;
    st.listsFrom = Date.now();
  }
  fillLog(Date.now());
  const LEVELS = ["full", "anon", "off"];
  const OUTCOMES = ["blocked", "banned", "rewritten", "local", "cached", "forwarded", "failed"];
  function logAnswer(now, params) {
    const p = {};
    for (const [k, v] of params) {
      const num = /^\d{1,10}$/.test(v) && Number(v) <= 0xffffffff;
      if (k === "since" || k === "before") {
        if (!num) return text(k + " must be a sequence number", 400);
      } else if (k === "limit") {
        if (!num || Number(v) < 1 || Number(v) > 100) return text("limit must be 1 to 100", 400);
      } else if (k === "client") {
        if (!ipv4(v)) return text("client must be an IPv4 address", 400);
      } else if (k === "outcome") {
        if (!OUTCOMES.includes(v)) return text("outcome must be " + OUTCOMES.join(", "), 400);
      } else if (k !== "q") {
        return text("unknown parameter", 400);
      }
      p[k] = v;
    }
    advance(st, now);
    fillLog(now);
    save();
    const q = (p.q || "").toLowerCase(),
      hits = log.filter(
        (r) =>
          (!p.since || r.seq > Number(p.since)) &&
          (!p.before || r.seq < Number(p.before)) &&
          (!p.client || r.client === p.client) &&
          (!p.outcome || r.outcome === p.outcome) &&
          r.name.includes(q),
      ),
      limit = Number(p.limit || 50);
    return json({
      level: st.cfg.qlog,
      available: true,
      newest: logSeq,
      reset: st.logReset,
      records: hits
        .slice(-limit)
        .reverse()
        .map(({ at, ...r }) => ({ ...r, ageMs: Math.max(0, f(now - at)) })),
      more: hits.length > limit,
    });
  }

  // ---- counters behind the charts ---------------------------------------------------
  // The totals come from the traffic model itself, so they fit the live numbers. They
  // survive a restart, like on the board; names and devices don't.
  function lookups(from, to) {
    let n = 0,
      b = 0;
    for (let t = from; t < to; t += 2 * MIN) {
      const at = Math.min(t + MIN, (t + to) / 2),
        q = (rate(at) * Math.min(2 * MIN, to - t)) / MIN;
      n += q;
      b += q * blockShare(at);
    }
    return { n, b };
  }
  // The finished days. On one of them the board had no power for a while.
  const DAYS = {};
  function finishedDays(now) {
    const l = [];
    for (let back = 30; back; back--) {
      const at = new Date(dayStart(now)),
        from = at.setDate(at.getDate() - back),
        to = at.setDate(at.getDate() + 1),
        of = f((to - from) / 36e5),
        off = back === 17 ? 9 : 0,
        { n, b } = (DAYS[from + "-" + off] ||= lookups(from + off * 36e5, to));
      l.push([dayNo(from), f(n), f(b), of - off, of]);
    }
    return l;
  }
  function historyAnswer(now) {
    const hours = [],
      sec = (t) => f(t / 1000),
      start = new Date(now).setMinutes(0, 0, 0),
      midnight = new Date(now).setHours(0, 0, 0, 0);
    for (let i = 191; i >= 0; i--) {
      const h = start - i * 60 * MIN,
        { n, b } = lookups(h, Math.min(now, h + 60 * MIN)),
        rest = n - b,
        m = f(rest * 0.58),
        fwd = f(rest * 0.387);
      hours.push([sec(h), f(n), f(b), m, fwd, f(b * 0.2), f(m * 0.3), f(fwd * (23 + 9 * hash(h / MIN)))]);
    }
    const names = st.cfg.qlog !== "off",
      devicesOn = st.cfg.qlog === "full",
      since = Math.max(midnight, st.listsFrom),
      day = lookups(since, now),
      live = st.clients.filter((c) => !c.banned && c.w),
      share = (of) => live.reduce((s, c) => s + of(c), 0),
      allowed = (c) => c.w * (1 - c.br),
      blocked = (c) => c.w * c.br;
    const devices = live
      .map((c) => {
        const b = f((day.b * blocked(c)) / share(blocked));
        return {
          ip: c.ip,
          mac: c.mac,
          n: b + f(((day.n - day.b) * allowed(c)) / share(allowed)),
          b,
          name: c.name || "",
          type: c.type || "",
        };
      })
      .filter((d) => d.n);
    // A few names cause most of it.
    const listed = NAMES.filter((x) => x[1]).map((x) => x[0]),
      weight = (i) => 1 / (i + 1.5),
      sum = listed.reduce((s, _, i) => s + weight(i), 0),
      withIp = live.filter((c) => c.ip),
      asker = (i) => withIp[f(hash(i + 0.4) * withIp.length)];
    const top = listed
      .map((d, i) => ({
        d,
        n: f((0.7 * day.b * weight(i)) / sum),
        ...(devicesOn ? { ip: asker(i).ip, name: asker(i).name || "" } : { ip: "", name: "" }),
      }))
      .filter((x) => x.n);
    return json({
      now: sec(now),
      you: "192.168.1.23",
      hours,
      days: finishedDays(now),
      today: {
        since: sec(since),
        names,
        devicesOn,
        devices: devicesOn ? devices.sort((a, b) => b.n - a.n) : [],
        top: names ? top.slice(0, 10) : [],
      },
    });
  }

  // ---- formatting -----------------------------------------------------------------
  const p2 = (n) => String(n).padStart(2, "0");
  const stamp = (t) => {
    if (!t) return "never";
    const d = new Date(t);
    return `${d.getFullYear()}-${p2(d.getMonth() + 1)}-${p2(d.getDate())} ${p2(d.getHours())}:${p2(d.getMinutes())}`;
  };
  function uptime(ms) {
    const s = Math.floor(ms / 1000);
    return `${Math.floor(s / 86400)}d ${Math.floor((s % 86400) / 3600)}h ${Math.floor((s % 3600) / 60)}m`;
  }
  function nextReboot(cfg, now) {
    if (cfg.rb_mode === "off") return { mode: "off", next: "", nextDay: -1 };
    const [h, m] = cfg.rb_time.split(":").map(Number),
      d = new Date(now);
    d.setHours(h, m, 0, 0);
    while (d <= now || (cfg.rb_mode === "weekly" && d.getDay() !== Number(cfg.rb_day)))
      d.setDate(d.getDate() + 1);
    return { mode: cfg.rb_mode, next: stamp(d.getTime()), nextDay: d.getDay() };
  }
  // Over, or replaced by a permanent rule.
  function endAllowances(now) {
    st.allowUntil = st.allowUntil.filter((r) => r.end > now && !st.rules.allow.includes(r.d));
  }

  // GET /api/why: the order of the firmware's dns::planQuery().
  const ALWAYS_LOCAL = ["localhost", "local", "resolver.arpa", "10.in-addr.arpa", "168.192.in-addr.arpa"];
  function verdict(name, client, now, skip) {
    const v = (outcome, by, rule) => ({ outcome, by, ...(rule ? { rule } : {}) });
    const rule = (
      list, // the most specific one
    ) =>
      list
        .filter((d) => inZone(name, [d]) && !(skip && skip.rule === d))
        .sort((a, b) => a.includes("*") - b.includes("*") || b.length - a.length)[0];
    const off = (by) => skip && skip.by === by;
    // A limit never opens what is blocked for everyone.
    const blockedForAll = () =>
      !st.paused &&
      !rule(st.rules.allow.concat(st.allowUntil.map((r) => r.d))) &&
      (rule(st.rules.block) || inZone(name, LISTED));
    if (inZone(name, ALWAYS_LOCAL) || (st.cfg.ff_canary && name === "use-application-dns.net"))
      return v("local", "local");
    if (/^127\./.test(client)) return v("forwarded", "own");
    if (client && !off("ban") && st.clients.some((c) => c.ip === client && c.banned))
      return v("banned", "ban");
    const fam = client && familyVerdict(name, profileOf(st.clients.find((c) => c.ip === client)), now);
    let allowed = null,
      safe = null;
    if (fam && !off(fam.by)) {
      if (fam.by === "profile_allow") allowed = fam;
      else if (fam.by === "safe_search") safe = fam;
      else return fam;
    }
    const rw = st.rewrites
      .filter(
        (r) => (!r.end || r.end > now) && (r.d.startsWith("*.") ? name.endsWith(r.d.slice(1)) : r.d === name),
      )
      .sort((a, b) => a.d.startsWith("*.") - b.d.startsWith("*.") || b.d.length - a.d.length)[0];
    if (rw && !off("rewrite")) return v("rewritten", "rewrite", rw.d);
    if (safe && !blockedForAll()) return safe;
    if (allowed) return allowed;
    let out = v("forwarded", "none");
    if (st.paused && !off("paused")) out = v("forwarded", "paused");
    else {
      const allow = rule(st.rules.allow.concat(st.allowUntil.map((r) => r.d)));
      const timed = st.allowUntil.find((r) => r.d === allow);
      const block = rule(st.rules.block),
        listed = LISTED.filter((d) => inZone(name, [d])).sort((a, b) => b.length - a.length)[0];
      if (timed)
        out = { ...v("forwarded", "allow_until", allow), secondsLeft: Math.ceil((timed.end - now) / 1000) };
      else if (allow) out = v("forwarded", "allow", allow);
      else if (block) return v("blocked", "block", block);
      else if (listed) return v("blocked", "blocklist", listed);
    }
    if (st.cfg.priv_rev && inZone(name, ["lan", "internal", "home.arpa"])) return v("local", "private");
    return (out.by === "none" && leading(name)) || out;
  }
  function why(typed, client, now) {
    if (st.paused && st.pauseUntil && now >= st.pauseUntil) st.paused = false;
    endAllowances(now);
    const name = typed
      .trim()
      .toLowerCase()
      .replace(/^https?:\/\/([^/:?#]*).*$/, "$1")
      .replace(/^(\*?\.)+|\.+$/g, "");
    if (!name || !/^([a-z0-9_-]{1,63}\.)*[a-z0-9_-]{1,63}$/.test(name) || name.length > 253) return null;
    const first = verdict(name, client, now);
    const next = ["ban", "rewrite", "paused", "allow", "allow_until", "block"]
      .concat("bedtime", "profile_pause", "profile_allow", "profile_block", "service", "safe_search")
      .includes(first.by);
    return { name, client, ...first, next: next ? verdict(name, client, now, first) : null };
  }
  // GET /api/help: the requests of the help page, as they are apart from pauses, bedtimes and bans.
  function lasting(q, now) {
    const { profiles, clients, paused } = st;
    st.profiles = profiles.map((p) => ({ ...p, pausedUntil: 0, bedtimes: [] }));
    st.clients = clients.map((c) => ({ ...c, banned: false }));
    st.paused = false;
    const v = verdict(q.name, q.ip, now);
    if (v.by === "allow_until") v.next = verdict(q.name, q.ip, now, v);
    Object.assign(st, { profiles, clients, paused });
    return v;
  }
  const PROFILE_LAYERS = ["profile_block", "service", "safe_search", "private_relay"];
  function helpAnswer(now) {
    st.asks = st.asks.filter((q) => now - (q.answered || q.at) < (q.answered ? 60 : 1440) * MIN);
    return {
      on: st.cfg.help,
      max: 16,
      asks: st.asks.map((q) => {
        const v = lasting(q, now);
        return {
          id: q.id,
          name: q.name,
          ip: q.ip,
          mac: q.mac,
          ago: Math.floor((now - q.at) / 1000),
          state: q.state,
          ...(q.state === "hour" && { left: Math.ceil((q.answered + 60 * MIN - now) / 1000) }),
          outcome: v.outcome,
          by: v.by,
          ...(v.outcome === "blocked" && PROFILE_LAYERS.includes(v.by) && { limited: true }),
        };
      }),
      paused: [],
    };
  }
  function answerHelp(a, now) {
    const how = a.get("answer"),
      q = st.asks.find((x) => x.id === Number(a.get("id")) && x.name === a.get("name"));
    if (!["hour", "always", "no", "done"].includes(how))
      return [400, "answer must be hour, always, no or done"];
    if (!q) return [404, "this request is over: load the list again"];
    if (q.state !== "waiting") return [409, "this request has been answered already"];
    let msg = "answered";
    if (how === "hour" || how === "always") {
      let v = lasting(q, now);
      const open = v.by === "allow_until" ? Math.ceil(v.secondsLeft / 60) : 0;
      if (open && v.next) v = v.next; // what holds after the hour decides
      if (PROFILE_LAYERS.includes(v.by))
        return [409, "The limits of " + v.profile + " block it. Change them, then answer: try again."];
      if (v.by === "block") return [409, "You blocked this yourself. Change it under Blocking."];
      if (v.by !== "blocklist")
        return [
          409,
          "The blocker doesn't block this site itself, so a rule would change nothing. " +
            "Look in Activity for what the device was refused.",
        ];
      if (open && how === "hour")
        return [
          409,
          "This site is open for " +
            open +
            (open === 1 ? " more minute. " : " more minutes. ") +
            "Always allow it, or answer when they are over.",
        ];
      if (how === "always") st.rules.allow.push(q.name);
      else st.allowUntil.push({ d: q.name, end: now + 60 * MIN });
      msg = afterAllow(why(q.name, q.ip, now));
    }
    q.state = how;
    q.answered = now;
    return [200, msg];
  }
  function afterAllow(r) {
    if (r.by === "paused")
      return (
        "blocking is paused for every name; without the pause: " + afterAllow({ ...r, ...r.next, next: null })
      );
    if (r.by === "allow_until") {
      const m = Math.ceil(r.secondsLeft / 60),
        time = [m >= 60 ? f(m / 60) + " h" : "", m % 60 || !m ? (m % 60) + " min" : ""]
          .filter(Boolean)
          .join(" ");
      const stays =
        r.next && r.next.by === "allow" ? ", and after that still by the rule " + r.next.rule : "";
      return r.name + " is allowed for " + time + stays;
    }
    if (r.by === "allow") return r.name + " is always allowed";
    if (r.by === "bedtime" || r.by === "profile_pause")
      return "rule set, but " + r.profile + " has no internet now";
    if (r.by === "profile_block")
      return "rule set, but " + r.name + " stays blocked for " + r.profile + " by its own rule " + r.rule;
    if (r.by === "service")
      return "rule set, but " + r.name + " stays blocked for " + r.profile + ": it belongs to " + r.service;
    if (r.by === "safe_search") return r.name + " is not blocked; " + r.profile + " gets it with safe search";
    if (r.by === "private_relay" || r.by === "profile_allow")
      return r.by === "profile_allow"
        ? r.name + " is allowed for " + r.profile
        : "rule set, but Private Relay stays off for " + r.profile;
    if (r.by === "ban") return "rule set, but " + r.client + " is banned: every name stays blocked for it";
    if (r.by === "rewrite") return "rule set, but the DNS rewrite " + r.rule + " still answers " + r.name;
    if (r.by === "local") return "rule set, but this device always answers " + r.name + " itself";
    return "rule set, but " + r.name + " is a private name: this device answers that it doesn't exist";
  }

  function stats(now) {
    advance(st, now);
    if (st.paused && st.pauseUntil && now >= st.pauseUntil) st.paused = false;
    st.rewrites = st.rewrites.filter((r) => !r.end || r.end > now);
    endAllowances(now);
    if (st.testUntil && now >= st.testUntil) {
      st.testUntil = 0;
      for (const u of st.ups) {
        const base = /udp/.test(u.name) ? 11 : /doh/.test(u.name) ? 41 : /quad9/.test(u.name) ? 29 : 18;
        u.test = { result: "ok", ms: Math.round(base + 12 * Math.random()), rcode: 0, tlsError: 0 };
      }
    }
    const n = st.n,
      jitter = (a, b) => a + Math.round((b - a) * hash(f(now / 4000)));
    save();
    return {
      version: VERSION,
      hostname: st.cfg.hostname,
      updateUrl: SITE,
      ip: "192.168.1.53",
      rssi: jitter(-61, -55),
      wifi: { bssid: "02:00:5e:10:00:01", channel: 6, weak: false }, // invented
      signedUpdates: true,
      follow: pairing(now).role,
      uptime: uptime(now - st.boot),
      heap: jitter(141000, 146500),
      heapMin: 97312,
      heapBlock: 69620,
      psram: 4392960 - f(st.cacheEntries) * 96,
      cpuMhz: st.cfg.cpu_mhz,
      temp: Math.round(10 * (40.8 + 1.4 * hash(f(now / 60000)))) / 10,
      setupRequired: false,
      restart: {
        cause: st.restart === "power on" ? "power on" : "software",
        summary: st.restart,
        crash: null,
      },
      timeSynced: clock,
      now: stamp(now),
      reboot: nextReboot(st.cfg, now),
      blocking: !st.paused,
      resumeIn: st.paused && st.pauseUntil ? Math.ceil((st.pauseUntil - now) / 1000) : 0,
      dns: {
        queries: f(n.q),
        tcp: f(n.tcp),
        blocked: f(n.b),
        local: f(n.local),
        cacheHits: f(n.cache),
        stale: st.cfg.stale ? f(n.cache * 0.004) : 0,
        forwarded: f(n.fwd),
        servfail: f(n.fail),
        rewritten: f(n.rw),
        sendFailed: 0,
        disguised: st.cfg.cname ? f(n.b * 0.04) : 0,
        rebind: st.cfg.rebind ? f(n.b * 0.002) : 0,
        cacheEntries: f(st.cacheEntries),
      },
      plainFallback: false,
      oldAnswers: st.cfg.stale,
      upstreamTest: !!st.testUntil,
      upstreams: st.ups.map((u) => {
        const o = {
          name: u.name,
          encrypted: u.encrypted,
          state: u.state,
          retryDue: false,
          ok: f(u.ok),
          failed: f(u.failed),
        };
        o.latencyMs = u.latencyMs;
        if (st.testUntil) o.test = { result: "pending", ms: 0, rcode: 0, tlsError: 0 };
        else if (u.test) o.test = u.test;
        return o;
      }),
      blocklist: {
        entries: st.bl.entries,
        inMemory: true,
        built: stamp(st.bl.built),
        lastAttempt: stamp(st.bl.lastAttempt),
        lastOk: st.bl.lastOk,
        lastResult: st.bl.lastResult,
        source: st.bl.source,
        downloading: !!st.bl.until,
        from: st.bl.from,
        url: st.bl.url,
        time: st.bl.time,
      },
      storage: "ok",
      dnsRunning: true,
      rulesState: {
        skipped: false,
        blockIncomplete: false,
        allowIncomplete: false,
        timedIncomplete: false,
        stale: false,
      },
      rules: {
        block: st.rules.block.slice(),
        allow: st.rules.allow.slice(),
        allowUntil: st.allowUntil.map((r) => ({ d: r.d, s: Math.ceil((r.end - now) / 1000), wait: false })),
      },
      rewrites: {
        max: 64,
        items: st.rewrites.map((r) => ({
          d: r.d,
          t: r.t,
          k: r.k,
          s: r.end ? Math.max(1, f((r.end - now) / 1000)) : 0,
          wait: false,
        })),
        incomplete: false,
      },
      clients: st.clients.map((c) => ({
        ip: c.ip,
        mac: c.mac,
        blocked: f(c.b),
        allowed: f(c.a),
        banned: c.banned,
        name: c.name || "",
        type: c.type || "",
        key: isShared(c) ? "ip" : "mac",
        seen: c.w > 0,
        ...(profileOf(c) ? { profile: profileOf(c).id } : {}),
        ...(st.cfg.find_names && c.found ? { found: c.found } : {}),
        ...(st.cfg.find_names && c.foundType ? { foundType: c.foundType } : {}),
      })),
      devicesIncomplete: false,
      bansIncomplete: false,
      family: { profiles: st.profiles.length, incomplete: damaged() },
      help: { on: st.cfg.help, waiting: st.asks.filter((q) => q.state === "waiting").length },
    };
  }

  // GET /api/follow. Nothing is asked for: the other blocker is invented.
  function pairing(now) {
    const { key, to, at } = st.pair,
      s = f((now - at) / 1000);
    if (key)
      return {
        role: "main",
        main: {
          storageReset: false,
          seen:
            s < 20
              ? null
              : {
                  ago: (s - 20) % 300,
                  ip: "192.168.1.54",
                  host: "s3adblock-2",
                  version: VERSION,
                  upToDate: true,
                  refused: false,
                },
        },
      };
    if (!to) return { role: "none" };
    const first = s < 4;
    return {
      role: first ? "none" : "follower",
      follow: {
        address: to,
        connecting: first,
        state: first ? "connecting" : "ok",
        text: first ? "asking the main blocker for the first time" : "up to date",
        okAgo: first ? null : (s - 4) % 300,
        changedAgo: first ? null : s - 4,
        next: first ? 0 : 300 - ((s - 4) % 300),
        stale: false,
        mainVersion: first ? "" : VERSION,
        mainUploaded: false,
      },
    };
  }

  // Two devices behind a repeater have one hardware address: they go by IP address.
  function isShared(c) {
    return !c.mac || st.clients.some((x) => x !== c && x.mac === c.mac);
  }
  const entry = (c) => ({ mac: c.mac, ...(c.ip && { ip: c.ip }), ...(isShared(c) && { shared: true }) });
  const NOTREAD = "the saved profiles can't be read";
  const SHARED = "several devices share this hardware address (a repeater?): use the IP address";
  const TYPES = "phone tablet laptop tv speaker console camera printer watch smart other".split(" ");
  const device = (a) =>
    st.clients.find((c) => (a.has("mac") ? c.mac === a.get("mac").toLowerCase() : c.ip === a.get("ip")));

  // GET /api/health: the parts that the dashboard reads. Always well.
  function healthAnswer(now) {
    const s = stats(now);
    return json({
      ok: true,
      issues: [!clock && "clock_unsynced", damaged() && "profiles_incomplete"].filter(Boolean),
      version: VERSION,
      uptimeS: Math.floor((now - st.boot) / 1000),
      blocking: s.blocking,
      blocklist: {
        entries: st.bl.entries,
        lastOk: true,
        successAgeH: f((now - st.bl.lastAttempt) / (60 * MIN)),
        lastResult: "updated",
      },
      heapFree: s.heap,
      psramFree: s.psram,
      sockets: { used: 7, max: 16 },
      fsUsedPct: 34,
      wifiReconnects: 0,
      bootCount: 12,
      crashCount: 0,
      otaPending: false,
      otaRolledBack: false,
      build: "demo",
    });
  }

  // A restart: counters, client table and cache start over, like on the board.
  function restart(why, now) {
    advance(st, now);
    st.boot = now;
    st.restart = "restarted by the firmware: " + why;
    for (const k in st.n) st.n[k] = 0;
    for (const c of st.clients) c.a = c.b = 0;
    st.cacheEntries = 0;
    st.paused = false;
    st.pauseUntil = 0;
    eraseLog();
    const old = st.ups;
    st.ups = upstreamList(st.cfg);
    for (const u of st.ups) {
      const o = old.find((x) => x.name === u.name);
      if (o && o.test) u.test = o.test;
    }
  }

  // Going back to the list URL ends an uploaded list, like on the board. The download takes a while.
  function downloadList(now) {
    Object.assign(st.bl, { source: "url", until: now + 12000 });
  }
  function listLoaded(now) {
    const b = st.bl;
    if (!b.until || now < b.until) return;
    const known = Object.keys(LISTS).find((id) => listFile(id) === b.url);
    Object.assign(b, { until: 0, lastAttempt: b.until, lastOk: true });
    b.lastResult = b.from === b.url ? "unchanged" : "updated";
    b.from = b.url;
    if (known) b.entries = LISTS[known][1];
  }
  function setListUrl(input, now) {
    const url = input || DEFAULT_LIST;
    if (url === st.bl.url) return;
    st.bl.url = url;
    downloadList(now);
  }

  // "Is it working?": the names are never looked up, asking for one counts as seen.
  const CHECK_ZONE = ".check.denzilrdz.github.io";
  const checks = [];

  // ---- request handling -----------------------------------------------------------
  const text = (body, status = 200, headers = {}) =>
    new Response(body, { status, headers: Object.assign({ "Content-Type": "text/plain" }, headers) });
  const json = (o) =>
    new Response(JSON.stringify(o), { status: 200, headers: { "Content-Type": "application/json" } });
  const domainOk = (d) => /^(\*\.)?([a-z0-9-]{1,63}\.)*[a-z0-9-]{1,63}$/i.test(d) && d.length <= 253;
  const lanIp = (s) => ipv4(s) && /^(10|127|169\.254|192\.168|172\.(1[6-9]|2\d|3[01]))\./.test(s);
  const ipv4 = (s) => /^(25[0-5]|2[0-4]\d|1?\d?\d)(\.(25[0-5]|2[0-4]\d|1?\d?\d)){3}$/.test(s);

  async function handle(path, method, body, params) {
    const now = Date.now(),
      view = params.get("view");
    listLoaded(now);
    if (method === "GET") {
      if (st.out && path !== "/api/health") return text("login required", 401);
      if (path === "/api/stats") {
        const s = stats(now);
        s.uptimeSec = Math.floor((now - st.boot) / 1000);
        if (view === "live") {
          delete s.updateUrl;
          delete s.restart;
          delete s.rules;
          delete s.blocklist.url;
          delete s.blocklist.time;
        }
        return json(s);
      }
      if (path === "/api/stats/settings") {
        const s = stats(now);
        return json({
          updateUrl: s.updateUrl,
          restart: s.restart,
          blocklist: { url: s.blocklist.url, time: s.blocklist.time, source: s.blocklist.source },
          rulesState: s.rulesState,
          rules: s.rules,
        });
      }
      if (path === "/api/health") return healthAnswer(now);
      if (path === "/api/log") return logAnswer(now, params);
      if (path === "/api/history") return historyAnswer(now);
      if (path === "/api/why") {
        const client = params.get("client");
        if (client !== null && !lanIp(client))
          return text("client must be an IPv4 address of your network", 400);
        const w = why(params.get("name") || "", client || "", now);
        return w ? json(w) : text("invalid name", 400);
      }
      if (path === "/api/check") {
        const c = checks.find((x) => x.id === params.get("id") && now - x.at < MIN);
        if (!c) return text("no such check, or it is over", 404);
        const seen = c.names.filter((n) => c.asked.has(n)).length;
        return json({
          id: c.id,
          asked: c.names.length,
          seen,
          same: seen,
          other: 0,
          tcp: 0,
          names: c.names.map((n) => (c.asked.has(n) ? "same" : "none")),
          via: [],
          leftMs: MIN - (now - c.at),
          blocking: !st.paused,
          banned: false,
        });
      }
      if (path === "/api/profiles") return json(profilesAnswer(now));
      if (path === "/api/help") return json(helpAnswer(now));
      if (path === "/api/config")
        return json({ ...st.cfg, key: !!st.key, key_used: -1, pause_key: !!st.pauseKey, pause_key_used: -1 });
      if (path === "/api/follow") return json(pairing(now));
      if (path === "/api/settings/export") {
        const { hostname, ...settings } = st.cfg;
        const out = {
          hostname,
          format: "esp32-s3-adblock-settings",
          version: 1,
          settings,
          blocklist: { url: st.bl.url, time: st.bl.time },
          rules: {
            block: st.rules.block.filter((d) => !d.includes("*")),
            allow: st.rules.allow.filter((d) => !d.includes("*")),
            blockPatterns: st.rules.block.filter((d) => d.includes("*")),
            allowPatterns: st.rules.allow.filter((d) => d.includes("*")),
          },
          bans: st.clients.filter((c) => c.banned && c.ip).map((c) => c.ip),
          bansByMac: st.clients.filter((c) => c.banned).map(entry),
          devices: st.clients
            .filter((c) => c.name || c.type)
            .map((c) => ({ ...entry(c), name: c.name || "", type: c.type || "" })),
          rewrites: st.rewrites.filter((r) => !r.end).map((r) => ({ name: r.d, answer: r.t })),
          profiles: st.profiles.map(profileFile),
        };
        return new Response(JSON.stringify(out, null, 2), {
          headers: {
            "Content-Type": "application/json",
            "Content-Disposition": 'attachment; filename="adblock-settings-demo.json"',
          },
        });
      }
      return text("not found", 404);
    }
    const a = body instanceof URLSearchParams ? body : new URLSearchParams();
    if (path === "/api/login") {
      if (!a.get("user") || !a.get("pass")) return text("wrong user name or password", 401);
      st.out = false;
      save();
      return text("ok");
    }
    if (path === "/api/logout") {
      st.out = true;
      save();
      return text("logged out");
    }
    if (st.out) return text("login required", 401);
    advance(st, now);
    fillLog(now); // what was asked until now, under the old rules and level
    if (path === "/api/check/start") {
      const id = Array.from({ length: 12 }, () => f(Math.random() * 36).toString(36)).join("");
      const names = [1, 2, 3, 4, 5, 6].map((n) => id + "-" + n + CHECK_ZONE);
      checks.push({ id, names, at: now, asked: new Set() });
      if (checks.length > 4) checks.shift();
      return json({ id, names, waitMs: 6000 });
    }
    let msg = "ok",
      code = 200;
    switch (path) {
      case "/api/blocking/pause": {
        const s = Number(a.get("s")) || 0;
        st.paused = true;
        st.pauseUntil = s ? now + s * 1000 : 0;
        msg = s ? "blocking paused" : "blocking paused until resumed";
        if (st.profiles.length) msg += "; the limits of profiles stay on";
        break;
      }
      case "/api/blocking/resume":
        st.paused = false;
        st.pauseUntil = 0;
        msg = "blocking resumed";
        break;
      case "/api/rules/add":
      case "/api/rules/remove": {
        const list = st.rules[a.get("list")],
          d = (a.get("d") || "").trim().toLowerCase().replace(/\.$/, ""),
          star = /^[a-z0-9_.*-]{2,100}$/.test(d) && d.includes("*") && /[a-z0-9].*[a-z0-9]/.test(d),
          allow = a.get("list") === "allow",
          s = path.endsWith("add") && a.has("s") ? a.get("s") : null;
        endAllowances(now);
        if (s !== null && !allow) {
          code = 400;
          msg = "only allow rules can have a duration";
        } else if (s !== null && !(/^\d{2,5}$/.test(s) && Number(s) >= 60 && Number(s) <= 86400)) {
          code = 400;
          msg = "duration must be 60 to 86400 seconds (24 h)";
        } else if (a.has("client") && !lanIp(a.get("client"))) {
          code = 400;
          msg = "client must be an IPv4 address of your network";
        } else if (!list || !(star ? s === null : domainOk(d))) {
          code = 400;
          msg = "invalid domain";
        } else if (
          star &&
          path.endsWith("add") &&
          !list.includes(d) &&
          list.filter((x) => x.includes("*")).length >= 32
        ) {
          code = 409;
          msg = "pattern list full (32): remove one first";
        } else if (path.endsWith("add")) {
          if (s !== null && !list.includes(d)) {
            const rest = st.allowUntil.filter((r) => r.d !== d);
            if (rest.length >= 32) {
              code = 409;
              msg = "list full (32 rules): remove one first";
              break;
            }
            st.allowUntil = rest.concat({ d, end: now + Number(s) * 1000 });
          } else if (!list.includes(d)) list.push(d);
          msg = allow && !star ? afterAllow(why(d, a.get("client") || "", now)) : "ok";
        } else {
          const i = list.indexOf(d),
            had = st.allowUntil.length;
          if (i >= 0) list.splice(i, 1);
          if (allow) st.allowUntil = st.allowUntil.filter((r) => r.d !== d);
          const gone = i >= 0 || st.allowUntil.length < had;
          code = gone ? 200 : 400;
          msg = gone ? "ok" : "not found";
        }
        break;
      }
      case "/api/rules/load":
        msg = "custom rules loaded";
        break;
      case "/api/rewrites/add": {
        const d = (a.get("d") || "").trim().toLowerCase(),
          t = (a.get("t") || "").trim(),
          m = Number(a.get("m") || 60);
        const k = ipv4(t)
          ? "ipv4"
          : t.includes(":")
            ? "ipv6"
            : domainOk(t) && !t.startsWith("*.")
              ? "alias"
              : "";
        if (!domainOk(d) || !k) {
          code = 400;
          msg = !domainOk(d)
            ? "invalid domain (use a name like nas.home or *.example.com for its subdomains)"
            : "answer must be an IPv4 address, an IPv6 address or a domain name";
          break;
        }
        if (!(Number.isInteger(m) && m >= 0 && m <= 1440)) {
          code = 400;
          msg = "duration must be 1 to 1440 minutes (24 h), or 0 for good";
          break;
        }
        // Same name again replaces it; a name holds one IPv4 and one IPv6, or one alias.
        if (st.rewrites.some((r) => r.d === d && r.k !== k && (r.k === "alias" || k === "alias"))) {
          code = 409;
          msg =
            "this name already has a rewrite of the other kind (a name gets addresses or an alias, not both): remove it first";
          break;
        }
        const old = st.rewrites.findIndex((r) => r.d === d && r.k === k),
          was = st.rewrites[old];
        if (!was && st.rewrites.length >= 64) {
          code = 409;
          msg = "rewrite list full (64): remove one first";
          break;
        }
        st.rewrites.splice(was ? old : st.rewrites.length, 1, { d, t, k, end: m ? now + m * MIN : 0 });
        msg = !was
          ? "rewrite added"
          : m && !was.end
            ? "rewrite updated; it replaces the permanent one, so the name has no rewrite when this ends"
            : "rewrite updated";
        break;
      }
      case "/api/rewrites/reset":
        code = 409;
        msg = "not needed: the saved rewrites were read completely";
        break;
      case "/api/rewrites/remove":
        {
          const n = st.rewrites.length;
          st.rewrites = st.rewrites.filter((r) => !(r.d === a.get("d") && r.t === a.get("t")));
          code = st.rewrites.length < n ? 200 : 404;
          msg = code === 200 ? "rewrite removed" : "no such rewrite";
        }
        break;
      case "/api/clients/ban": {
        let c = device(a);
        // As on the board, one that never asked can be paused too. It is gone again afterwards.
        const mac = (a.get("mac") || "").toLowerCase(),
          ip = a.has("mac") ? "" : a.get("ip") || "";
        if (!c && (/^[\da-f][02468ace](:[\da-f]{2}){5}$/.test(mac) || (ipv4(ip) && !/^(0|127)\./.test(ip)))) {
          c = { ip, mac, a: 0, b: 0, w: 0, br: 0, unseen: true };
          st.clients.push(c);
        }
        if (!c) {
          code = 400;
          msg = a.has("mac") ? "invalid MAC address" : "invalid IP";
        } else if (a.has("mac") && isShared(c)) {
          code = 400;
          msg = SHARED;
        } else {
          c.banned = !c.banned;
          msg = c.banned ? "banned" : "unbanned";
          if (c.unseen && !c.banned && !c.name) st.clients = st.clients.filter((x) => x !== c);
        }
        break;
      }
      case "/api/devices/set": {
        const c = device(a),
          name = (a.get("name") || "").trim(),
          type = a.get("type") || "";
        code = 400;
        if (!a.has("name")) msg = "name is missing";
        else if ([...name].length > 32 || /[\p{Cc}\u2028\u2029]/u.test(name))
          msg = "a name has up to 32 characters, and no line breaks or invisible characters";
        else if (type && !TYPES.includes(type)) msg = "unknown device type";
        else if (!c) {
          code = 404;
          msg = "unknown device: it has not asked for a name yet";
        } else if (a.has("mac") && isShared(c)) msg = SHARED;
        else {
          code = 200;
          c.name = name;
          if (a.has("type") || !name) c.type = type;
        }
        break;
      }
      case "/api/profiles":
        if (damaged()) {
          code = 507;
          msg = NOTREAD;
          break;
        }
        try {
          [code, msg] = readProfile(JSON.parse(body));
        } catch (e) {
          code = 400;
          msg = "not a valid profile";
        }
        break;
      case "/api/profiles/remove":
      case "/api/profiles/pause":
      case "/api/profiles/device": {
        const id = Number(a.get("id")),
          p = st.profiles.find((x) => x.id === id),
          toEveryone = path.endsWith("device") && id === 0 && a.has("id");
        if (damaged()) {
          code = 507;
          msg = NOTREAD;
        } else if (!p && !toEveryone) {
          code = 404;
          msg = "this profile no longer exists";
        } else if (p && a.has("was") && a.get("was") !== p.name) {
          code = 409;
          msg = "this profile was changed or replaced meanwhile: reload the page";
        } else if (path.endsWith("remove")) {
          const n = p.devices.length;
          st.profiles = st.profiles.filter((x) => x !== p);
          msg =
            p.name +
            " removed" +
            (n
              ? "; " + n + (n === 1 ? " device is" : " devices are") + " back at Everyone, without limits"
              : "");
        } else if (path.endsWith("pause")) {
          const m = a.get("minutes") || "";
          if (!clock && m !== "until_resumed" && Number(m)) {
            code = 409;
            msg = "the blocker doesn't know the time yet: pause until you end it, or wait";
          } else if (m !== "until_resumed" && !(/^\d{1,5}$/.test(m) && Number(m) <= 10080)) {
            code = 400;
            msg = "a pause lasts 1 minute to 7 days, or until you end it";
          } else {
            p.pausedUntil = m === "until_resumed" ? -1 : Number(m) ? now + Number(m) * MIN : 0;
            const c = closedNow(p, now);
            msg =
              c.state === "open" ? p.name + " has internet" : p.name + " has no internet: " + closureText(c);
          }
        } else if (!lanIp(a.get("device") || "") && !MAC.test(a.get("device") || "")) {
          code = 400;
          msg = "not a valid device address";
        } else if (st.clients.some((c) => c.mac === a.get("device") && isShared(c))) {
          code = 400;
          msg = SHARED;
        } else {
          const d = deviceKey(a.get("device"));
          for (const x of st.profiles) x.devices = x.devices.filter((y) => y !== d);
          if (p) p.devices.push(d);
          msg = p ? "the device now belongs to " + p.name : "the device is at Everyone, without limits";
        }
        break;
      }
      case "/api/help/answer":
        [code, msg] = answerHelp(a, now);
        break;
      case "/api/help/clear": {
        const known = (q) => st.clients.some((c) => c.ip === q.ip && (c.name || profileOf(c)));
        const unknown = a.get("unknown") === "1";
        st.asks = unknown ? st.asks.filter(known) : [];
        msg = unknown
          ? "the requests of devices without a name from you or a profile are gone"
          : "all requests are gone";
        break;
      }
      case "/api/profiles/reset":
        if (damaged()) {
          st.mended = true;
          msg = "started again with the profiles that could be read; the rest is lost";
        } else {
          code = 409;
          msg = "not needed: the saved profiles were read completely";
        }
        break;
      case "/api/devices/reset":
        code = 409;
        msg = "not needed: the saved device names were read completely";
        break;
      case "/api/bans/reset":
        code = 409;
        msg = "not needed: the saved bans were read completely";
        break;
      case "/api/log/clear":
        eraseLog();
        msg = "query log cleared";
        break;
      case "/api/upstreams/test":
        st.testUntil = now + 2600;
        msg = "testing every upstream; the results appear in Settings, under DNS provider";
        break;
      case "/api/cache/flush":
        st.cacheEntries = 0;
        msg = "cache flushed";
        break;
      case "/api/blocklist/settings":
        if (a.has("t") && !timeOk(a.get("t"))) {
          code = 400;
          msg = "time must be HH:MM";
          break;
        }
        if (a.has("u")) setListUrl(a.get("u"), now);
        if (a.has("t")) st.bl.time = a.get("t").padStart(5, "0");
        msg = "saved";
        break;
      case "/api/blocklist/update":
        downloadList(now);
        msg = "update queued; the result appears on the Blocking page";
        break;
      case "/api/blocklist/upload":
        Object.assign(st.bl, { source: "uploaded", from: "", until: 0 });
        st.bl.lastAttempt = now;
        st.bl.lastOk = true;
        st.bl.lastResult = "updated";
        msg = "demo: the list stayed in your browser (a board would load it now)";
        break;
      case "/api/firmware":
        code = 400;
        msg = "demo: firmware installs are off here. Get the real thing from the installer page.";
        break;
      // The keys are invented: the first two are those of docs/HOME_ASSISTANT.md.
      case "/api/key/new":
      case "/api/key/pause/new": {
        const pause = path === "/api/key/pause/new",
          own = pause ? "pauseKey" : "key";
        if (st[own] && a.get("replace") !== "1") {
          code = 409;
          msg = "there is a key already; a new one replaces it";
          break;
        }
        st[own] = true;
        msg = JSON.stringify({ key: (pause ? "ap_" : "ab_") + "0123456789abcdef0123456789abcdef01234567" });
        break;
      }
      case "/api/key/remove":
        st.key = false;
        msg = "key removed";
        break;
      case "/api/key/pause/remove":
        st.pauseKey = false;
        msg = "key removed";
        break;
      case "/api/follow/key":
        if (st.pair.to) {
          code = 409;
          msg = "this blocker follows another one, so none can follow it; stop following first";
          break;
        }
        st.pair = { key: 1, at: now };
        msg = JSON.stringify({ key: "DEM0-2K7X-9QRT-4HNV-6WPB-3CJM-8YZA" });
        break;
      case "/api/follow/key/remove":
        msg = st.pair.key ? "key withdrawn; no blocker can follow this one any more" : "there is no key";
        if (st.pair.key) st.pair = {};
        break;
      case "/api/follow/start": {
        const to = (a.get("address") || "").trim().toLowerCase();
        code = 400;
        if (!lanIp(to) && !/^[a-z0-9-]+\.local$/.test(to))
          msg =
            "enter the IP address of the main blocker (like 192.168.1.5) or its name (like s3adblock.local)";
        else if (to === "192.168.1.53" || to === st.cfg.hostname + ".local")
          msg = "that is the address of this blocker; enter the one of the main blocker";
        else if ((a.get("key") || "").replace(/[^a-z0-9]/gi, "").length !== 28)
          msg = "that is not a key of a main blocker; check it for a typing mistake (28 letters and digits)";
        else if (st.pair.key || st.pair.to) {
          code = 409;
          msg = "this blocker follows another one already; stop following first";
        } else {
          code = 200;
          st.pair = { to, at: now };
          msg = "asking the main blocker";
        }
        break;
      }
      case "/api/follow/stop":
        msg = st.pair.to
          ? "stopped; everything that was copied stays and can be changed here"
          : "this blocker follows no other";
        if (st.pair.to) st.pair = {};
        break;
      case "/api/follow/now":
        code = st.pair.to ? 200 : 409;
        msg = st.pair.to ? "asking the main blocker" : "this blocker follows no other";
        break;
      case "/api/config": {
        const next = Object.assign({}, st.cfg);
        for (const [k, v] of a) {
          if (!(k in next)) continue;
          next[k] = typeof next[k] === "boolean" ? v === "1" : typeof next[k] === "number" ? Number(v) : v;
        }
        next.hostname = next.hostname.trim().toLowerCase();
        if (!/^[a-z0-9](?:[a-z0-9-]{0,29}[a-z0-9])?$/.test(next.hostname)) {
          code = 400;
          msg = "Device name: use 1 to 31 letters, digits or hyphens, with no hyphen at either end.";
          break;
        }
        if (!["off", "problems", "always"].includes(next.led)) {
          code = 400;
          msg = "Status light: choose off, problems or always.";
          break;
        }
        if (![48, 38].includes(next.led_pin)) {
          code = 400;
          msg = "Status light: its pin can only be 48 or 38.";
          break;
        }
        if (![160, 240].includes(next.cpu_mhz)) {
          code = 400;
          msg = "CPU speed: choose 160 or 240 MHz.";
          break;
        }
        if (!LEVELS.includes(next.qlog)) {
          code = 400;
          msg = "Query log: choose full, anon or off.";
          break;
        }
        if (["ip_mode", "ip_addr", "ip_mask", "ip_gw"].some((k) => next[k] !== st.cfg[k])) {
          msg = "demo: a real board would now restart and try the new address for 10 minutes";
          break;
        }
        const renamed = next.hostname !== st.cfg.hostname;
        const cpuChanged = next.cpu_mhz !== st.cfg.cpu_mhz;
        const upChanged = ["up_pri", "up_sec", "up_doh", "up_plain"].some((k) => next[k] !== st.cfg[k]);
        const stricter = LEVELS.indexOf(next.qlog) > LEVELS.indexOf(st.cfg.qlog),
          looser = LEVELS.indexOf(next.qlog) < LEVELS.indexOf(st.cfg.qlog);
        st.cfg = next;
        if (!next.help) st.asks = []; // as on the board
        if (stricter) eraseLog();
        else if (looser) st.listsFrom = now;
        if (renamed) {
          restart("hostname changed (dashboard)", now);
          msg = "saved; restarting to apply hostname";
        } else if (cpuChanged) {
          restart("CPU speed changed (dashboard)", now);
          msg = "saved; restarting to apply CPU speed";
        } else if (upChanged) {
          restart("DNS settings changed", now);
          msg = "saved; restarting to apply DNS settings";
        } else msg = "saved";
        break;
      }
      case "/api/settings/import": {
        const oldCpu = st.cfg.cpu_mhz;
        let ok = false;
        try {
          const file = body instanceof FormData ? body.get("f") : null,
            j = file ? JSON.parse(await file.text()) : null;
          if (j && j.format === "esp32-s3-adblock-settings" && j.version === 1) {
            if (j.settings && "cpu_mhz" in j.settings && ![160, 240].includes(j.settings.cpu_mhz))
              throw new Error("invalid CPU speed");
            const old = LEVELS.indexOf(st.cfg.qlog);
            if (j.settings)
              for (const k in j.settings)
                if (k in st.cfg && k !== "hostname" && !k.startsWith("ip_")) st.cfg[k] = j.settings[k];
            if (!LEVELS.includes(st.cfg.qlog)) st.cfg.qlog = LEVELS[old];
            if (LEVELS.indexOf(st.cfg.qlog) > old) eraseLog();
            else if (LEVELS.indexOf(st.cfg.qlog) < old) st.listsFrom = now;
            if (j.rules && Array.isArray(j.rules.block) && Array.isArray(j.rules.allow))
              st.rules = {
                block: j.rules.block.concat(j.rules.blockPatterns || []),
                allow: j.rules.allow.concat(j.rules.allowPatterns || []),
              };
            if (Array.isArray(j.rewrites))
              st.rewrites = st.rewrites
                .filter((r) => r.end && !j.rewrites.some((n) => n.name === r.d))
                .concat(
                  j.rewrites.map((n) => ({
                    d: n.name,
                    t: n.answer,
                    k: ipv4(n.answer) ? "ipv4" : n.answer.includes(":") ? "ipv6" : "alias",
                    end: 0,
                  })),
                );
            // Each part replaces what is there, but only if the file has it. By MAC, or by
            // address where several devices share it.
            const inFile = (l, c) =>
              l.find((x) => (x.mac && !x.shared ? x.mac === c.mac : c.ip && x.ip === c.ip));
            if (Array.isArray(j.devices))
              for (const c of st.clients) {
                const x = inFile(j.devices, c) || {};
                Object.assign(c, { name: x.name || "", type: x.type || "" });
              }
            if (Array.isArray(j.bansByMac) || Array.isArray(j.bans))
              for (const c of st.clients) c.banned = !!inFile(j.bansByMac || j.bans.map((ip) => ({ ip })), c);
            if (Array.isArray(j.profiles)) {
              const old = st.profiles;
              st.profiles = [];
              for (const p of j.profiles) readProfile(p);
              for (const p of st.profiles)
                p.pausedUntil = (old.find((o) => o.name === p.name) || p).pausedUntil;
            }
            if (j.blocklist && typeof j.blocklist.url === "string") setListUrl(j.blocklist.url, now);
            if (j.blocklist && timeOk(j.blocklist.time)) st.bl.time = j.blocklist.time.padStart(5, "0");
            ok = true;
          }
        } catch (e) {}
        code = ok ? 200 : 400;
        msg = ok ? "settings imported" : "not a settings file from this ad blocker";
        if (ok && oldCpu !== st.cfg.cpu_mhz) {
          restart("settings imported (dashboard)", now);
          msg += "; restarting to apply CPU speed";
        }
        break;
      }
      case "/api/password":
        if ((a.get("next") || "").length < 10) {
          code = 400;
          msg = "new password: 10+ characters";
        } else msg = "demo: password changed (not stored anywhere)";
        break;
      case "/api/storage/reset":
        return text("the storage works; nothing was erased", 409);
      case "/api/reboot":
        restart("rebooted from the dashboard", now);
        msg = "rebooting";
        break;
      case "/api/wifi/forget":
        msg = "demo: a real board would now reboot into its S3-AdBlock-XXXX setup network";
        break;
      default:
        code = 404;
        msg = "not found";
    }
    save();
    return text(msg, code);
  }

  // A short delay, like a request to the board over Wi-Fi.
  const answer = (url, method, body) =>
    new Promise((r) => setTimeout(r, 40 + 60 * Math.random())).then(() =>
      handle(url.pathname, method, body, url.searchParams),
    );
  const mine = (url) => url.origin === location.origin && url.pathname.startsWith("/api/");
  window.fetch = function (input, init) {
    const url = new URL(typeof input === "string" ? input : input.url || input, location.href);
    if (url.hostname.endsWith(CHECK_ZONE)) {
      for (const c of checks) if (c.names.includes(url.hostname)) c.asked.add(url.hostname);
      return Promise.reject(new TypeError("Failed to fetch"));
    }
    if (url.href === SITE + "lists.json") {
      const lists = Object.keys(LISTS).map((id) => ({
        id,
        file: listFile(id).slice(SITE.length),
        count: LISTS[id][1],
      }));
      return Promise.resolve(json({ schema: 1, lists }));
    }
    if (!mine(url)) return realFetch(input, init);
    return answer(url, ((init && init.method) || "GET").toUpperCase(), init && init.body);
  };
  // The page sends its changes with XMLHttpRequest, to show how far an upload is.
  window.XMLHttpRequest = class {
    upload = {};
    status = 0;
    responseText = "";
    open(method, path) {
      this.method = method;
      this.url = new URL(path, location.href);
    }
    setRequestHeader() {}
    getResponseHeader(name) {
      return this.headers ? this.headers.get(name) : null;
    }
    abort() {
      this.gone = true;
      if (this.onabort) this.onabort();
    }
    async send(body) {
      const file = body instanceof FormData ? body.get("f") : null;
      for (let i = 1; file && this.upload.onprogress && i <= 10; i++) {
        await new Promise((r) => setTimeout(r, 120));
        if (this.gone) return;
        this.upload.onprogress({ loaded: (file.size * i) / 10, total: file.size });
      }
      const r = mine(this.url) ? await answer(this.url, this.method, body) : null;
      if (this.gone) return;
      if (!r) return this.onerror && this.onerror();
      this.headers = r.headers;
      this.responseText = await r.text();
      this.status = r.status;
      if (this.onload) this.onload();
    }
  };

  // demo/?see=family#devices, as in the banner and the README: brings the card with that title into view. On a
  // phone it is further down. Not before the page stands still, and not once the visitor has moved it.
  const CARDS = {
    family: ["#devices", "Kids"],
    colours: ["#settings", "Appearance"],
    privacy: ["#settings", "Privacy"],
  };
  const see = new URLSearchParams(location.search).get("see");
  const [page, title] = Object.hasOwn(CARDS, see) ? CARDS[see] : [];
  if (page && page === location.hash) {
    let last = NaN,
      looks = 0;
    const timer = setInterval(() => {
      const h2 = [...document.querySelectorAll("main .card h2")].find((e) => e.textContent === title),
        y = h2 && h2.getBoundingClientRect().top + scrollY;
      if (y === last || ++looks > 40 || scrollY > 0) clearInterval(timer);
      if (y === last && scrollY === 0) h2.closest(".card").scrollIntoView();
      last = y || NaN;
    }, 200);
  }
})();
