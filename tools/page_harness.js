// The whole script of the dashboard in Node: a small document, a clock and answers that a test sets.
// Used by test_dashboard_logic.py. It has no layout: how the page looks is not checked here.
const assert = require("node:assert/strict");
const RealDate = Date;
let NOW = RealDate.UTC(2026, 11, 30, 15, 30);
globalThis.Date = class extends RealDate {
  constructor(...a) {
    super(...(a.length ? a : [NOW]));
  }
  static now() {
    return NOW;
  }
};
let AGE = 0; // how long somebody has waited before their taps
Object.defineProperty(globalThis, "performance", { value: { now: () => NOW + AGE }, configurable: true });
const DONE = new Set(); // timers: [fn, at]
globalThis.setTimeout = (fn, ms = 0, ...a) => {
  const t = { fn: () => fn(...a), ms };
  DONE.add(t);
  return t;
};
globalThis.clearTimeout = (t) => DONE.delete(t);
const camel = (k) => k.replace(/-(\w)/g, (_, c) => c.toUpperCase());
class El {
  constructor(tag) {
    Object.assign(this, { nodeName: tag.toUpperCase(), nodeType: 1, childNodes: [], at: {}, style: {} });
    Object.assign(this, { dataset: {}, parentElement: null, value: "", files: [], offsetWidth: 100 });
    this.style.cssText = "";
    const me = this;
    this.classList = {
      add: (c) => me.classList.has(c) || me.setAttribute("class", ((me.at.class || "") + " " + c).trim()),
      remove: (c) =>
        me.setAttribute(
          "class",
          (me.at.class || "")
            .split(" ")
            .filter((x) => x !== c)
            .join(" "),
        ),
      has: (c) => (me.at.class || "").split(" ").includes(c),
      toggle: (c, on) => me.classList[on ? "add" : "remove"](c),
    };
  }
  get attributes() {
    return Object.entries(this.at).map(([name, value]) => ({ name, value }));
  }
  setAttribute(k, v) {
    this.at[k] = String(v);
    if (k.startsWith("data-")) this.dataset[camel(k.slice(5))] = String(v);
    if (["id", "name", "value", "type", "href"].includes(k)) this[k] = String(v);
    if (k === "selected") this.selected = true;
    if (k === "disabled") this.disabled = true;
  }
  getAttribute(k) {
    return k in this.at ? this.at[k] : null;
  }
  hasAttribute(k) {
    return k in this.at;
  }
  removeAttribute(k) {
    delete this.at[k];
    if (k === "disabled") this.disabled = false;
    if (k.startsWith("data-")) delete this.dataset[camel(k.slice(5))];
  }
  addEventListener() {}
  scrollIntoView() {
    El.shown = this;
  }
  dispatchEvent() {}
  insertBefore(n, ref) {
    n.remove?.();
    n.parentElement = this;
    const i = ref ? this.childNodes.indexOf(ref) : -1;
    this.childNodes.splice(i < 0 ? this.childNodes.length : i, 0, n);
  }
  append(...k) {
    for (const x of k) this.insertBefore(typeof x === "object" ? x : new Txt(x), null);
  }
  replaceChildren(...k) {
    for (const x of [...this.childNodes]) x.remove();
    this.append(...k);
  }
  remove() {
    const p = this.parentElement;
    if (p) p.childNodes.splice(p.childNodes.indexOf(this), 1);
    this.parentElement = null;
  }
  get firstChild() {
    return this.childNodes[0];
  }
  get children() {
    return this.childNodes.filter((x) => x.nodeType === 1);
  }
  get nextElementSibling() {
    const c = this.parentElement.children;
    return c[c.indexOf(this) + 1];
  }
  get previousElementSibling() {
    const c = this.parentElement.children;
    return c[c.indexOf(this) - 1];
  }
  get isConnected() {
    return this === document.body || !!(this.parentElement && this.parentElement.isConnected);
  }
  get textContent() {
    return this.childNodes.map((x) => x.textContent).join("");
  }
  set textContent(t) {
    this.replaceChildren(t);
  }
  get elements() {
    return Object.fromEntries(this.querySelectorAll("input,select").map((i) => [i.name, i]));
  }
  // Simple selectors: tag, #id, .class, [attribute], [attribute=value], :not(...), and paths of them.
  matches(q) {
    return q.split(/,(?![^(]*\))/).some((one) => {
      const path = one.trim().split(/[ >]+(?![^[(]*[\])])/),
        last = path.pop();
      let up = this.parentElement;
      while (path.length) {
        while (up && !up.matches(path.at(-1))) up = up.parentElement;
        if (!up) return false;
        path.pop();
        up = up.parentElement;
      }
      const not = /:not\((.*)\)/.exec(last);
      if (not && this.matches(not[1])) return false;
      return (last.replace(/:not\(.*\)/, "").match(/\[[^\]]+\]|[.#]?[\w-]+|::?[\w-]+/g) || []).every((p) => {
        if (p[0] === ".") return this.classList.has(p.slice(1));
        if (p[0] === "#") return this.id === p.slice(1);
        if (p[0] === ":") return false;
        if (p[0] !== "[") return this.nodeName === p.toUpperCase();
        const [, k, from, v] = /^\[([\w-]+)(?:(\^?)="?([^"\]]*)"?)?\]$/.exec(p);
        return (
          k in this.at && (v === undefined || (from ? String(this.at[k]).startsWith(v) : this.at[k] === v))
        );
      });
    });
  }
  querySelectorAll(q) {
    return this.children.flatMap((c) => [...(c.matches(q) ? [c] : []), ...c.querySelectorAll(q)]);
  }
  querySelector(q) {
    return this.querySelectorAll(q)[0] || null;
  }
  closest(q) {
    return this.matches(q) ? this : this.parentElement ? this.parentElement.closest(q) : null;
  }
  contains(e) {
    return e === this || (!!e && this.contains(e.parentElement));
  }
  focus() {
    document.activeElement = this;
  }
  select() {}
  getBoundingClientRect() {
    const top = (this.offsetTop || 0) - scrollY;
    return { left: 0, top, width: 100, height: 20, bottom: top + 20, right: 100 };
  }
  showModal() {
    this.at.open = "";
    this.open = true;
  }
  close() {
    delete this.at.open;
    this.open = false;
    if (this.onclose) this.onclose();
  }
}
class Txt {
  constructor(t) {
    this.nodeType = 3;
    this.data = String(t);
  }
  get textContent() {
    return this.data;
  }
  remove() {
    El.prototype.remove.call(this);
  }
}
const document = {
  hidden: false,
  on: {},
  createElement: (t) => new El(t),
  createElementNS: (_, t) => new El(t),
  addEventListener: (k, fn) => (document.on[k] = fn),
  body: new El("body"),
  head: new El("head"),
  documentElement: new El("html"),
  querySelector: (q) => document.body.querySelector(q),
  querySelectorAll: (q) => document.body.querySelectorAll(q),
};
document.activeElement = document.body;
document.documentElement.dataset.theme = "dark";
document.body.append(new El("div"), new El("div"));
document.body.children[0].setAttribute("id", "app");
document.body.children[1].setAttribute("id", "toast");
document.body.children[1].setAttribute("class", "toast");
const window = globalThis;
const store = () => ({});
Object.defineProperty(globalThis, "localStorage", { value: store(), configurable: true });
Object.defineProperty(globalThis, "sessionStorage", { value: store(), configurable: true });
const matchMedia = () => ({ matches: true, addEventListener() {} });
const HTMLElement = El;
const getComputedStyle = () => ({ color: "#000" });
const location = {
  hash: "",
  hostname: "s3adblock.local",
  reload: () => (location.loads = (location.loads || 0) + 1),
};
const history = { pushState() {} };
const cancelAnimationFrame = () => {};
const requestAnimationFrame = () => {};
const scrollTo = () => {};
let innerWidth = 390,
  scrollY = 0;
const listeners = {};
const addEventListener = (k, fn) => (listeners[k] = fn);
const text = (e) =>
  [e]
    .flat(9)
    .filter((x) => x != null && x !== false)
    .map((x) => (typeof x === "object" ? x.textContent : String(x)))
    .join("");
const inside = (e, q) =>
  [e]
    .flat(9)
    .filter((x) => x instanceof El)
    .flatMap((x) => [...(x.matches(q) ? [x] : []), ...x.querySelectorAll(q)]);
const button = (e, words) =>
  inside(e, "button").find((b) => text(b).startsWith(words) || b.at["aria-label"] === words);
// Somebody who takes their time: what stands on the page has stood there for a while.
const waited = () => {
  AGE += 1000;
  SPOT.forEach((s) => (s.t = -1e9));
};
const press = (e, words) => {
  const b = words === undefined ? e : button(e, words);
  assert.ok(b, "no button: " + words);
  // A piece that a test has drawn by itself is on the page for the press.
  let top = b;
  while (top.parentElement) top = top.parentElement;
  const loose = top !== document.body && !b.isConnected;
  if (loose) document.body.append(top);
  stands();
  waited();
  const done = b.onclick({ currentTarget: b, target: b, preventDefault() {} });
  if (loose) top.remove();
  return done;
};
const flush = async (n = 30) => {
  for (let i = 0; i < n; i++) await new Promise((r) => setImmediate(r));
};
// What the blocker would say, as an example that a test changes.
const aStats = (o = {}) => ({
  version: "1.2.0",
  hostname: "s3adblock",
  ip: "192.168.1.53",
  blocking: true,
  resumeIn: 0,
  timeSynced: true,
  now: new RealDate(NOW).toISOString().slice(0, 16).replace("T", " "),
  uptimeSec: 90000,
  uptime: "1d 1h",
  rssi: -50,
  psram: 4e6,
  heap: 1e5,
  heapMin: 9e4,
  heapBlock: 6e4,
  temp: 40,
  cpuMhz: 240,
  setupRequired: false,
  updateUrl: "https://u.example/",
  dns: {
    queries: 1000,
    blocked: 100,
    cacheHits: 300,
    forwarded: 600,
    local: 0,
    rewritten: 0,
    servfail: 0,
    tcp: 0,
    cacheEntries: 5,
  },
  clients: [
    { ip: "192.168.1.20", mac: "", blocked: 9, allowed: 91, banned: false, seen: true },
    { ip: "192.168.1.31", mac: "", blocked: 1, allowed: 9, banned: false, seen: true },
  ],
  rules: { block: [], allow: [], allowUntil: [] },
  rulesState: {},
  rewrites: { max: 64, items: [] },
  reboot: { mode: "off" },
  upstreams: [{ name: "cloudflare-dot", encrypted: true, state: "up", ok: 5, failed: 0, latencyMs: 20 }],
  blocklist: {
    entries: 5,
    url: "https://l.example/",
    time: "02:00",
    lastOk: true,
    lastAttempt: "2026-12-30 02:04",
    lastResult: "updated",
    built: "2026-12-30 01:30",
    inMemory: true,
  },
  ...o,
});
const aConfig = (o = {}) => ({
  hostname: "s3adblock",
  tz: "UTC0",
  log: 2,
  cpu_mhz: 240,
  qlog: "full",
  ip_mode: "dhcp",
  ip_addr: "",
  ip_gw: "",
  ip_mask: "",
  up_pri: "cloudflare",
  up_sec: "quad9",
  up_plain: true,
  up_doh: true,
  up_cip: "",
  up_cname: "",
  blk_ttl: 10,
  pad: false,
  ad: false,
  ff_canary: true,
  icloud: true,
  priv_rev: true,
  rb_mode: "off",
  ...o,
});
// hours: [hours ago, asked, blocked]
const aHist = (hours, o = {}) => ({
  now: NOW / 1000,
  you: "192.168.1.31",
  _at: NOW,
  hours: hours.map(([ago, q, b]) => [Math.floor(NOW / 36e5) * 3600 - ago * 3600, q, b, 0, q - b, 0, 0, 0]),
  days: [],
  today: { since: Math.floor(NOW / 864e5) * 86400, names: true, devicesOn: true, top: [], devices: [] },
  ...o,
});
// Two profiles: Kids with two devices, one of them only known by its address, and an empty one.
const aProfile = (o = {}) => ({
  id: 1,
  name: "Kids",
  safeSearch: true,
  youtube: "moderate",
  services: ["tiktok"],
  bedtimes: [{ days: [0, 1, 2, 3, 4], from: "21:00", to: "07:00" }],
  allow: ["school.example"],
  block: [],
  devices: ["aa:bb:cc:dd:ee:12", "192.168.1.20"],
  state: "open",
  ...o,
});
const someProfiles = (o = {}, ...p) => ({
  clock: true,
  incomplete: false,
  limits: { profiles: 8, devices: 96, rules: 64, bedtimes: 8 },
  services: [
    { id: "youtube", name: "YouTube" },
    { id: "tiktok", name: "TikTok" },
    { id: "xbox", name: "Xbox" },
  ],
  profiles: p.length
    ? p
    : [aProfile(), aProfile({ id: 2, name: "Guests", services: [], bedtimes: [], devices: [] })],
  ...o,
});
