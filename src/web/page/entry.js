// Before the dashboard and around a restart: connecting, login, own password, waiting, updating, first steps.
// st.ph says which: conn unre login own rst send refused check, and in = the dashboard itself.
const arcsArt = (n) =>
  s(
    "svg",
    { class: "arcs", viewBox: "0 0 200 200", "aria-hidden": "true" },
    [88, 64, 40].map((r, i) => {
      const d = `M${100 - r} 100A${r} ${r} 0 1 0 100 ${100 - r}`;
      return [
        s("path", { d, opacity: 0.2 }),
        3 - i <= n ? s("path", { d, class: "ar", pathLength: 1 }) : null,
      ];
    }),
  );
// n: how many arcs are full, 0 = stopped, 1 to 3 = how far.
const gate = (n, title, text, ...right) =>
  h(
    "main",
    { class: "gate", "data-id": "gate" },
    h("div", { class: "logo" }, LOGO(), h("span", {}, "S3 AdBlock")),
    h(
      "div",
      { class: "pn", "data-id": "p" + n },
      arcsArt(n),
      h("h1", {}, title),
      text ? h("p", {}, text) : null,
    ),
    h("div", { class: "cc" }, right),
  );
const steps = (...a) =>
    h(
      "ol",
      { class: "st" },
      a.map((x, i) => h("li", {}, h("i", {}, i + 1), h("div", {}, x))),
    ),
  tip = (cls, i, ...x) => h("div", { class: "note " + cls }, ic(i), h("span", { class: "nx" }, x));

const WHY = {
  out: ["You were logged out", "The blocker restarted, or you were away for a while."],
  back: ["The blocker is back", "A restart logs everyone out. Log in to go on."],
  moved: ["You were logged out", "Log in with your new password."],
  left: ["You are logged out", "Log in to see what the blocker is doing."],
};
const BOOT =
  "Hold BOOT on the blocker for 10 seconds, then let go. On its setup network you choose Wi-Fi and password again; at the end, press BOOT once, briefly. A fixed address goes too, your rules and other settings stay.";
const G = {
  conn: () => gate(1, "Connecting to your blocker", "", card("", h("p", {}, "This takes a moment."))),
  unre: () =>
    st.busy
      ? gate(
          0,
          "The blocker is busy",
          "It answers, but has no room for this page right now.",
          card(
            "",
            h("p", {}, "Trying again by itself, a little later each time. Close other tabs that show it."),
            btn("Try now", work("Trying", tryNow), { cls: "main wd" }),
          ),
        )
      : gate(
          0,
          "Can’t reach the blocker",
          "Trying again by itself.",
          card(
            "",
            head("Check these two"),
            steps("Is this device on your home Wi-Fi?", "Is the blocker plugged in? Its light should be on."),
            btn("Try now", work("Trying", tryNow), { cls: "main wd" }),
          ),
          tip(
            "inf",
            "info",
            B("No internet at home either?"),
            " Unplug the blocker, wait 10 seconds and plug it in again. Still nothing after 2 minutes: set your router’s DNS back to automatic.",
          ),
        ),
  login() {
    const left = Math.ceil(((st.lock || 0) - Date.now()) / 1000),
      up = lastUpdate(),
      [t, x] =
        left > 0
          ? ["Too many tries", "Someone entered a wrong password five times on this device."]
          : st.why === "back" && up
            ? [
                "Update installed",
                `The blocker has restarted${up.to ? " with version " + up.to : ""}. Log in to check it.`,
              ]
            : WHY[st.why] || ["Welcome back", "Log in to see what the blocker is doing."];
    return gate(
      left > 0 ? 0 : st.err ? 2 : 3,
      t,
      x,
      dirty()
        ? tip("inf", "info", "What you changed before is kept. You find it again after logging in.")
        : null,
      h(
        "section",
        { class: "card", "data-id": "lg" + (left > 0) },
        form(
          login,
          fld({
            id: "pass",
            label: "Password",
            type: "password",
            ac: "current-password",
            dis: left > 0,
            hint: "The one you chose during Wi-Fi setup.",
          }),
          h("button", { class: "btn main wd", disabled: left > 0 }, "Log in"),
          h(
            "details",
            { "data-id": "fg" },
            h("summary", {}, "Forgot it?"),
            h(
              "ul",
              {},
              h(
                "li",
                {},
                "Hold the BOOT button on the blocker for 10 seconds, then let go. It opens its setup network, where you choose your Wi-Fi and a new password. At the end, press BOOT once, briefly. A fixed address goes too, your rules and other settings stay. Until you finish, devices that use the blocker have no internet.",
              ),
              h(
                "li",
                {},
                "Never chose one? Then log in once with the setup code. The blocker prints it on its serial console when it starts.",
              ),
            ),
            fld({
              id: "user",
              label: "User name",
              val: "admin",
              ac: "username",
              hint: "Always admin, unless you built the firmware with another one.",
            }),
          ),
        ),
      ),
      h(
        "p",
        { class: "sub fine" },
        "Your browser says “Not secure” because the blocker has no web certificate. That is normal on a home network. Don’t use a password you use elsewhere.",
      ),
    );
  },
  own: () =>
    gate(
      3,
      "Choose your own password",
      "It replaces the setup code.",
      card(
        "",
        form(
          (el, b) => newPassword(el.p0, el.p1, el.p1, b),
          userName(),
          fld({
            id: "p0",
            label: "Setup code you just logged in with",
            val: st.code,
            hint: "It was printed on the serial console.",
          }),
          fld({
            id: "p1",
            label: "New password",
            type: "password",
            ac: "new-password",
            max: 64,
            hint: "10 or more characters. The eye shows what you typed.",
          }),
          h("button", { class: "btn main wd" }, "Save password"),
          h("p", { class: "sub gap" }, "You will be logged out everywhere else."),
        ),
      ),
    ),
  rst() {
    const u = RB.ver != null,
      up = lastUpdate() || {};
    if (!RB.wifi && Date.now() - RB.at > 180000)
      return gate(
        0,
        "Still not back",
        "It has been more than 3 minutes.",
        card(
          "",
          steps(
            "Unplug the blocker, wait 10 seconds and plug it in again.",
            "Still nothing after 2 minutes? Set your router’s DNS back to automatic, so that the internet works again.",
            [
              "Did its address change? Look for ",
              B((S && S.hostname) || "s3adblock"),
              " in your router’s device list.",
            ],
            ["Locked out? ", BOOT],
          ),
          btn("Try now", work("Trying", tryNow), { cls: "main wd" }),
        ),
      );
    if (RB.wifi)
      return gate(
        1,
        "Now join the blocker’s Wi-Fi",
        "Websites won’t load at home until it is set up again.",
        card(
          "",
          steps(
            ["Open the Wi-Fi settings of your phone and join ", B("S3-AdBlock-…"), "."],
            "A page opens by itself. Choose your new Wi-Fi there.",
            "The blocker may get another address. Then change the DNS setting of your router as well.",
          ),
        ),
      );
    return gate(
      u ? 2 : 1,
      u ? "Restarting with the update" : "Restarting",
      "Websites won’t load at home until it is back.",
      card(
        "",
        RB.to
          ? [
              h("p", {}, "This page then opens ", h("a", { class: "lk", href: RB.to }, RB.to), "."),
              RB.trial
                ? h(
                    "p",
                    { class: "gap" },
                    B("Log in there within 10 minutes"),
                    " to keep the new address. Otherwise the blocker goes back to an address from the router by itself.",
                  )
                : null,
            ]
          : u
            ? [
                h("p", {}, "You have to log in again afterwards."),
                h(
                  "p",
                  { class: "gap" },
                  `If ${up.to ? "version " + up.to : "the new version"} doesn’t start properly, the blocker goes back to ${up.from} by itself.`,
                ),
              ]
            : h("p", {}, "Stay on this page. It tells you when the blocker answers again."),
      ),
    );
  },
  send: () =>
    gate(
      1,
      U.load ? "Fetching the update" : "Sending the update",
      "Keep this page open. Blocking keeps working.",
      card(
        "",
        head(U.name),
        big(U.pc, h("small", {}, "%")),
        h(
          "div",
          {
            class: "pb",
            role: "progressbar",
            "aria-label": U.load ? "Update fetched" : "Update sent",
            "aria-valuemin": 0,
            "aria-valuemax": 100,
            "aria-valuenow": U.pc,
          },
          h("i", { style: `transform:translateX(${U.pc - 100}%)` }),
        ),
        h(
          "p",
          { class: "gap" },
          U.pc >= 100 ? "Checking the file…" : U.left ? `About ${U.left} seconds left` : "Starting…",
        ),
        h(
          "button",
          { type: "button", class: "btn wd", disabled: U.pc >= 100, onclick: () => U.stop.go && U.stop.go() },
          "Stop",
        ),
      ),
    ),
  refused: () =>
    gate(
      0,
      "Nothing changed",
      "Your current version keeps running.",
      tip("bad", "warn", U.err),
      card(
        "",
        U.dl
          ? null
          : [
              h("p", {}, "If the file didn’t arrive completely, just send it again."),
              fileBtn("Choose another file", "main wd"),
              U.redo
                ? btn("Install anyway", () => askUnsigned(U.redo, "ia", 1), { cls: "wd", k: "ia" })
                : null,
            ],
        btn(
          "Back to the dashboard",
          () => {
            st.ph = "in";
            page("settings");
            refresh();
          },
          { cls: "wd" },
        ),
      ),
    ),
  check: () => checklist(),
};

// ---- the first question, and again every 5 s until there is an answer
let retry;
async function start() {
  clearTimeout(retry);
  try {
    S = await get("/api/stats", 10000);
    S._at = Date.now();
    LAST.full = LAST.live = S._at;
    st.busy = fails = 0;
    fits(S.version);
  } catch (e) {
    if (e.status === 401) {
      st.ph = "login";
      known();
    } else if (st.ph !== "rst") return away(e);
    return draw();
  }
  // Outside the try: a fault of this page must not look like a blocker that can't be reached.
  await begin();
}
// The login page has no version yet to compare with later. This answer needs no login.
const known = () =>
  get("/api/health").then(
    (x) => st.ph === "login" && fits(x.version),
    () => {},
  );
// No answer, or none that the page can work with, before it had anything to show.
function away(e) {
  Object.assign(st, { ph: "unre", busy: e.status ? 1 : 0 });
  clearTimeout(retry);
  retry = setTimeout(start, pause(e.status ? 60 : 20));
  draw();
}
const tryNow = () => ((fails = 0), start());
// Logged in: everything is read once before the first page is shown.
async function begin() {
  st.err = st.why = st.code = "";
  if (S && S.setupRequired) {
    st.ph = "own";
    return draw();
  }
  Object.assign(st, { ph: "in", first: 1, lost: 0, busy: 0 });
  rest = fails = 0; // a wait from before the login is over
  for (const k in LAST) if (k !== "full" || !S) LAST[k] = 0;
  HI = HL = CF = JB = PR = HP = FO = null;
  draw();
  await refresh();
  if (st.ph !== "in" || st.first) return;
  // The dialog that was open when the session ended, with what was typed.
  const d = st.dlg;
  st.dlg = 0;
  if (d) {
    document.body.append(d);
    d.showModal();
  }
  if (!UP) checkUpdate();
  if (!keep("setup") && isNew()) {
    st.ph = "check";
    draw();
  }
}
// Whoever sits here next must not find names and devices in this page.
function forget() {
  endCheck();
  S = HI = HL = CF = JB = WY = TR = PR = HP = FO = null;
  RQ.clear();
  Object.assign(st, { open: "", dopen: "", q: "", dq: "", rq: "", dev: "", busy: 0, lost: 0 });
  Object.assign(LG, { rows: [], reset: null });
}
function signedOut(why) {
  if (st.ph === "login") return;
  for (const d of $$("dialog[open]")) {
    if (why !== "left" && $("form", d) && !$("[type=password],#fk", d)) st.dlg = d;
    d.close();
  }
  Object.assign(st, { ph: "login", why: why || "out", err: 0 });
  forget();
  // An answer that is still on its way.
  if (running) running.finally(() => st.ph === "login" && forget());
  clearTimeout(timer);
  for (const e of $$(".toast")) e.replaceChildren();
  draw();
  known();
}
async function login(el, b) {
  const F = el.pass;
  if (!F.value) return bad(F, "Enter the password.");
  const user = el.user.value.trim() || "admin",
    r = await busy(b, "Checking", () => post("/api/login", { user, pass: F.value }));
  st.user = user;
  if (r.status === 429) {
    st.lock = Date.now() + (r.retry || 30) * 1000;
    return tick();
  }
  if (!r.ok) {
    st.err = r.status === 401;
    draw();
    return bad(F, st.err ? "That isn’t the password. Check capital letters and try again." : plain(r.text));
  }
  S = null;
  st.lock = 0;
  st.pair = 1;
  if (r.text === "setup") {
    st.code = F.value;
    st.ph = "own";
    return draw();
  }
  return begin();
}
function tick() {
  if (st.ph !== "login") return;
  draw();
  const p = $("#pass"),
    F = p.closest(".fld"),
    left = Math.ceil((st.lock - Date.now()) / 1000);
  // Said once, not every second.
  $(".msg", F).setAttribute("aria-live", F.dataset.s && left > 0 ? "off" : "polite");
  if (left > 0) {
    msg(F, "err", "You can try again in ", B(left), left === 1 ? " second." : " seconds.");
    return setTimeout(tick, 1000);
  }
  msg(F, "", "You can try again now.");
  p.focus();
}
// Also for the dialog under Settings. All sessions end with the old password, so this one logs in again.
async function newPassword(old, a, b, main, done) {
  if (!old.value) return bad(old, "Enter this one first.");
  if (a.value.length < 10) return bad(a, `Use at least 10 characters. This has ${a.value.length}.`);
  msg(a.closest(".fld"), "ok", "Long enough.");
  if (a.value !== b.value) return bad(b, "The two aren’t the same.");
  const pass = a.value,
    r = await busy(main, "Saving", () => post("/api/password", { current: old.value, next: pass }));
  if (r.status === 401) return signedOut();
  if (!r.ok) {
    const cur = /^current password/.test(r.text);
    return bad(
      cur ? old : a,
      r.status === 429
        ? "Too many tries. Wait a few minutes."
        : cur
          ? "That isn’t it. Check capital letters."
          : plain(r.text),
    );
  }
  if (done) done();
  const again = await post("/api/login", { user: st.user || "admin", pass });
  if (!again.ok) return signedOut("moved");
  toast("Password changed");
  if (st.ph === "own") {
    S = null;
    await begin();
  }
}

// ---- waiting for a restart that this page asked for
let RB = null;
function restarted(o) {
  RB = { at: Date.now(), ...o };
  // Opened by its address, which a new name doesn't change: that keeps working.
  if (RB.to && !RB.ip && !location.hostname.endsWith(".local")) RB.to = null;
  Object.assign(st, { ph: "rst", lost: 0 });
  clearTimeout(timer);
  for (const d of $$("dialog[open]")) d.close();
  draw();
  if (RB.to) setTimeout(() => (location.href = RB.to), 20000);
  else if (!RB.wifi) setTimeout(waitBack, 3000);
}
async function waitBack() {
  if (st.ph !== "rst") return;
  try {
    const x = await get("/api/health", 4000);
    // A small running time: this is the blocker after the restart, not one that is about to go.
    if (x.uptimeS * 1000 < Date.now() - RB.at + 3000) {
      // With unsaved settings it goes on in the old page, which then says so.
      if (RB.ver != null && !dirty()) {
        tabKeep("why", "back");
        return location.reload(); // with the page of the new version
      }
      S = null;
      st.why = "back";
      await start();
      if (st.ph === "in") toast("The blocker is back");
    }
  } catch {}
  if (st.ph !== "rst") return;
  draw();
  setTimeout(waitBack, 3000);
}
const restart = (k) =>
  ask(
    "Restart the blocker?",
    DOWN,
    "Restart",
    async () => {
      const r = await post("/api/reboot");
      if (r.status === 401) return signedOut();
      if (!r.ok) {
        toast(plain(r.text), null, 1);
        return false;
      }
      restarted({});
    },
    k,
  );

// ---- updates. What was tried is kept for this tab, so that the page can say how it went after the login.
let U = {};
const lastUpdate = () => {
  try {
    return JSON.parse(tabKeep("upd"));
  } catch {}
};
// An app image says so at byte 32. A "factory" image or anything else starts differently.
async function notAnUpdate(file) {
  const b = new Uint8Array(await file.slice(0, 36).arrayBuffer());
  return b[0] === 0xe9 && b[32] === 0x32 && b[33] === 0x54 && b[34] === 0xcd && b[35] === 0xab
    ? ""
    : [B("This file isn’t an update."), " Choose the one whose name starts with “firmware”, not “factory”."];
}
function sending(o) {
  U = { pc: 0, stop: {}, ...o };
  st.ph = "send";
  scrollTo(0, 0);
  draw();
}
// The last 128 bytes of a file that the project signed: target, version, and what it is. The blocker decides,
// this is only for the question. null: not signed. v is empty if the file doesn't say it in a way we know.
async function signature(file) {
  const b = new Uint8Array(await file.slice(-128).arrayBuffer()),
    t = String.fromCharCode(...b);
  return b.length === 128 && /^S3ADBLOCK-SIG-\d/.test(t.slice(112))
    ? { v: (/^S3ADBLOCK-SIG-1\n\0*(\d+\.\d+\.\d+)\0*$/.exec(t.slice(112) + t.slice(16, 32)) || [])[1] || "" }
    : null;
}
// allow: what the owner has agreed to, "older" or "unsigned". dl: it was downloaded, so there is nothing to agree to.
async function sendUpdate(file, { ver, allow, dl } = {}) {
  const wrong = await notAnUpdate(file);
  if (wrong) return refused(wrong);
  const t0 = Date.now(),
    from = S.version,
    to = ver || inName(file);
  sending({ name: file.name });
  const r = await upload(
    "/api/firmware" + (allow ? "?allow=" + allow : ""),
    file,
    (a, b) => {
      const t = (Date.now() - t0) / 1000;
      U.pc = Math.floor((100 * a) / b);
      U.left = t > 2 ? Math.max(5, Math.ceil(((b - a) * t) / a / 5) * 5) : 0;
      draw();
    },
    U.stop,
  );
  if (r.status === 401) return signedOut();
  // Everything is out and there is no answer: it may be restarting. What runs afterwards tells.
  if (r.ok || (!r.status && U.pc >= 100 && r.text !== "stopped")) {
    tabKeep("upd", JSON.stringify({ from, to }));
    return restarted({ ver: to });
  }
  // The title says already that nothing changed.
  const no =
    (/^(This file is(n't signed| for another| made for)|This version is older|The signature).*(?= Nothing changed\.$)/.exec(
      r.text,
    ) || [])[0];
  // Also for one that couldn't be checked now: a download isn't replaced by a file from somewhere.
  U.dl = dl && /^The signature|^This /.test(r.text);
  if (no) {
    U.redo = !dl && allow !== "unsigned" && /^The signature doesn.t match/.test(no) && file;
    return refused([
      no,
      dl ? " Try again later." : /another kind of board/.test(no) ? " Choose the file for your board." : null,
    ]);
  }
  refused(
    r.text === "stopped"
      ? "Sending was stopped."
      : r.status === 500
        ? "The blocker couldn’t use this file. It may be damaged or incomplete."
        : r.status
          ? r.text
            ? sentence(r.text) // names files: not in the words of this page
            : plain("")
          : "The connection broke off before the file was complete.",
  );
}
function refused(t) {
  U.err = t;
  st.ph = "refused";
  scrollTo(0, 0);
  draw();
}
const inName = (file) => (/(\d+\.\d+\.\d+)/.exec(file.name) || [])[1] || "";
async function askFile(file, k) {
  const wrong = await notAnUpdate(file);
  if (wrong) return refused(wrong);
  const sig = S.signedUpdates ? await signature(file) : null;
  if (S.signedUpdates && !sig) return askUnsigned(file, k);
  const v = sig ? sig.v : inName(file),
    old = v && newer(S.version, v);
  ask(
    v ? `Install version ${v}?` : "Install this file?",
    [
      B(file.name),
      old
        ? [". ", B(`This is older than ${S.version}, which you have now.`)]
        : v
          ? "."
          : `. ${sig ? "It" : "Its name"} doesn’t say which version it is.`,
      ` The blocker restarts at the end, and websites won’t load at home for a short time.`,
    ],
    "Install",
    () => void sendUpdate(file, { ver: v, allow: sig && old && "older" }),
    k,
  );
}
// Each time anew: what is agreed to here holds for this file only. changed: the blocker has said so.
const askUnsigned = (file, k, changed) =>
  ask(
    "Install a file that isn’t from the project?",
    [
      B(file.name),
      changed
        ? " was changed or signed by somebody else."
        : " has no signature of the project. That is normal for a version you built yourself, and for 0.10.0 or older. A file of the project from 1.0.0 on always has a signature: if this is supposed to be one, it was changed, so don’t install it.",
      changed
        ? " A release from before the project changed its key looks like this too: take it from the release page only."
        : "",
      ` ${changed ? "Don’t install it unless you know who made it" : "The same goes for a file you got from somebody else"}: it could read your network’s lookups and passwords.`,
    ],
    "Install anyway",
    () => void sendUpdate(file, { allow: "unsigned" }),
    k,
    1,
  );
function fileBtn(t, cls, k) {
  const i = h("input", {
    type: "file",
    accept: ".bin",
    hidden: true,
    onchange: (e) => {
      const file = e.target.files[0];
      e.target.value = ""; // the same file again is a new choice
      if (file) askFile(file, k);
    },
  });
  return [i, btn(t, (e) => e.currentTarget.previousSibling.click(), { cls, k })];
}
// update.json on the project's site: null = not asked yet
let UP = null;
async function checkUpdate() {
  UP = { state: "asking" };
  draw();
  try {
    const r = await fetch(S.updateUrl + "update.json", {
      cache: "no-store",
      signal: AbortSignal.timeout(15000),
    });
    if (!r.ok) throw Error();
    const j = await r.json();
    if (!S) return (UP = null); // the session has ended meanwhile
    if (
      !/^\d+\.\d+\.\d+$/.test(j.version) ||
      !j.firmware ||
      !(j.size > 0 && j.size <= 0x400000) || // the room for a firmware
      !/^[0-9a-f]{64}$/.test(j.sha256)
    )
      throw Error();
    UP = {
      ...j,
      at: Date.now(),
      state: !newer(j.version, S.version)
        ? "latest"
        : // What this page can't install safely: a newer format of that file, or a release that needs a cable.
          (j.schema || 1) > 1 || (j.minUpdateFrom && newer(j.minUpdateFrom, S.version))
          ? "cable"
          : "new",
      release: /^https:\/\//.test(j.release) ? j.release : "",
    };
  } catch {
    UP = { state: "failed" };
  }
  draw();
}
const getUpdate = (k) =>
  ask(
    `Install version ${UP.version}?`,
    `The blocker restarts at the end, and websites won’t load at home for a short time. If the new version doesn’t start properly, it goes back to ${S.version} by itself.`,
    "Install",
    () => void fetchUpdate(),
    k,
  );
// crypto.subtle only exists on https pages. m: Uint8Array.
const sha256 = (m) => {
  const K = [],
    H = [],
    frac = (x) => ((x % 1) * 2 ** 32) | 0,
    len = m.length,
    b = new Uint8Array(((len + 72) >> 6) << 6),
    v = new DataView(b.buffer),
    w = new Int32Array(64);
  // The constants: roots of the first 64 primes.
  for (let p = 2; K.length < 64; p++) {
    let d = 2;
    while (p % d) d++;
    if (d < p) continue;
    if (H.length < 8) H.push(frac(p ** 0.5));
    K.push(frac(Math.cbrt(p)));
  }
  b.set(m);
  b[len] = 128;
  v.setUint32(b.length - 4, len * 8);
  const r = (x, n) => (x >>> n) | (x << (32 - n));
  for (let o = 0; o < b.length; o += 64) {
    let [A, B, C, D, E, F, G, I] = H;
    for (let i = 0; i < 64; i++) {
      const x = w[i - 15],
        y = w[i - 2];
      w[i] =
        i < 16
          ? v.getInt32(o + i * 4)
          : w[i - 16] + w[i - 7] + (r(x, 7) ^ r(x, 18) ^ (x >>> 3)) + (r(y, 17) ^ r(y, 19) ^ (y >>> 10));
      const t = (I + (r(E, 6) ^ r(E, 11) ^ r(E, 25)) + ((E & F) ^ (~E & G)) + K[i] + w[i]) | 0,
        u = (r(A, 2) ^ r(A, 13) ^ r(A, 22)) + ((A & B) ^ (A & C) ^ (B & C));
      [I, G, F, E, D, C, B, A] = [G, F, E, (D + t) | 0, C, B, A, (t + u) | 0];
    }
    [A, B, C, D, E, F, G, I].forEach((x, i) => (H[i] = (H[i] + x) | 0));
  }
  return H.map((x) => (x >>> 0).toString(16).padStart(8, "0")).join("");
};
async function fetchUpdate() {
  const want = UP,
    ctl = new AbortController(),
    WRONG = "What arrived isn’t the published one. Nothing was sent to the blocker. Try again later.";
  sending({ name: "Version " + want.version, load: 1, stop: { go: () => ctl.abort() } });
  let file;
  try {
    const r = await fetch(new URL(want.firmware, S.updateUrl), { cache: "no-store", signal: ctl.signal });
    if (!r.ok) throw Error();
    const parts = [],
      rd = r.body.getReader();
    let n = 0;
    for (let q; !(q = await rd.read()).done; ) {
      n += q.value.length;
      if (n > want.size) {
        rd.cancel().catch(() => {});
        return refused(WRONG);
      }
      parts.push(q.value);
      U.pc = Math.min(99, Math.floor((100 * n) / want.size));
      draw();
    }
    if (n !== want.size) throw Error();
    const all = new Uint8Array(n);
    n = 0;
    for (const x of parts) {
      all.set(x, n);
      n += x.length;
    }
    if (sha256(all) !== want.sha256) return refused(WRONG);
    file = new File([all], `firmware-esp32s3-v${want.version}.bin`);
  } catch {
    return refused(
      ctl.signal.aborted
        ? "The download was stopped."
        : "The update couldn’t be fetched completely. Check that this device has internet.",
    );
  }
  return sendUpdate(file, { ver: want.version, dl: 1 });
}
// The one line about an update, on Home.
function updateNote() {
  const u = lastUpdate();
  if (!u || !HL)
    return UP && UP.state === "new" && keep("undone") !== UP.version
      ? note(
          "u",
          0,
          "up",
          [B(`Version ${UP.version} is ready.`), " Installing it keeps your settings."],
          sm("Install", () => getUpdate("un"), { k: "un" }),
        )
      : null;
  if (HL.otaRolledBack || (u.to && S.version !== u.to)) {
    if (u.to) keep("undone", u.to);
    return note(
      "u",
      1,
      "warn",
      [
        B("The update was undone."),
        ` ${u.to || "The new version"} didn’t pass its check, or the blocker restarted or lost power before the check was over. So ${S.version} is running again. Blocking works as before.`,
      ],
      sm("Copy support info", support, { k: "us" }),
    );
  }
  return HL.otaPending
    ? note("u", 0, "info", [
        B(`Updated to ${S.version}.`),
        ` It is being checked for a few minutes and goes back to ${u.from} by itself if something is wrong. Don’t unplug it now. Changes that need a restart have to wait until then.`,
      ])
    : note(
        "u",
        0,
        "ok",
        [B("Update finished."), ` Version ${S.version} passed its check.`],
        sm(
          "OK",
          () => {
            tabKeep("upd", null);
            draw();
          },
          { k: "uo" },
        ),
      );
}

// ---- first steps. Which are done is kept in this browser.
// open: the step that is shown, a: the router is told, b: this browser uses the blocker, n: others that do.
let CK = { open: 0 };
const others = () => devices().list.filter((d) => !isMe(d.ip) && d.q > 0);
// Nothing has ever asked it: the router doesn't know it yet.
const isNew = () => !S.clients.some((c) => c.seen) && !((HI && HI.hours) || []).some((x) => x[1] > 20);
const setupNote = () =>
  keep("setup") === "later" && isNew()
    ? note(
        "s",
        0,
        "info",
        [B("Setup isn’t finished."), " Your router doesn’t send devices to the blocker yet."],
        sm("Finish setup", openSetup, { k: "fs" }),
      )
    : null;
function openSetup() {
  CK = { open: 0 };
  endCheck();
  TR = null;
  st.ph = "check";
  scrollTo(0, 0);
  draw();
}
function checklist() {
  const all = CK.a && CK.b,
    go = (o) => () => {
      Object.assign(CK, o);
      draw();
    },
    leave = () => {
      endCheck();
      keep("setup", all ? "done" : "later");
      st.ph = "in";
      see("home")(); // the address too: this may have been opened from Settings
      refresh();
    },
    // This browser first; the others show whether the router tells everyone.
    test = async () => {
      await checkMe();
      if (st.ph !== "check") return;
      try {
        await ASK.full();
        await ASK.hist();
        // What this browser's lookups come through asks for it, not for itself.
        if (TR && TR.v) Object.assign(CK, { via: TR.via, same: TR.same });
        CK.via ||= [];
        CK.n = others().filter((d) => !CK.via.includes(d.ip)).length;
        // Nobody else asks unless the router tells them to.
        if (CK.n) CK.a = 1;
      } catch {}
      if (st.nochk) CK.b = CK.n;
      // A check that ended without a result changes nothing.
      else if (TR && TR.v) CK.b = TR.ok;
    },
    part = (i, t, ...x) => {
      const on = i ? CK.b : CK.a,
        open = CK.open === i;
      return h(
        "section",
        { class: "card", "data-id": "c" + i },
        h(
          "button",
          {
            type: "button",
            class: "stp",
            "aria-expanded": String(open),
            "data-k": "c" + i,
            onclick: go({ open: open ? -1 : i }),
          },
          h("span", { class: "dot " + (on ? "s-g" : "s-in") }, on ? ic("ok") : i + 1),
          h("span", {}, t),
          ic("next"),
        ),
        open ? h("div", { class: "bd" }, x) : null,
      );
    };
  return gate(
    all ? 3 : CK.a || CK.b ? 2 : 1,
    all ? "All set" : CK.b ? "This device uses the blocker" : CK.a ? "1 of 2 done" : "Two steps left",
    all
      ? "Ads are being turned away for every device that uses the blocker."
      : CK.b
        ? (CK.via && CK.via.length && !CK.same
            ? `Its lookups came through ${CK.via.map(label).join(" and ")}. If that is your router, the first step is done. If not, tell your router, so that the other devices use the blocker too.`
            : "One step is left: tell your router, so that the other devices use it too.") +
          " You can do that later. Find it again under Settings, “Finish setup”."
        : "You can do them later. Find them again under Settings, “Finish setup”.",
    part(
      0,
      "Tell your router to use the blocker",
      h(
        "p",
        {},
        "First write down your router’s current DNS setting, or take a photo. You need it if you ever remove the blocker.",
      ),
      h(
        "p",
        { class: "gap" },
        "Then open your router’s page, find ",
        B("DNS server"),
        " under LAN or DHCP, and enter:",
      ),
      h(
        "div",
        { class: "cp" },
        h("code", {}, S.ip),
        sm("Copy", (e) => (e.currentTarget.textContent = copy(S.ip) ? "Copied" : "Copy it by hand")),
      ),
      sub(
        twin()
          ? `As the second DNS, enter only the address of ${twin()}. With any other, devices go around both.`
          : "Leave the second DNS empty, or devices go around the blocker.",
        S.follow === "main" && !twin() ? " Only if you have a second blocker, enter its address there." : "",
        " Reserve this address for the blocker too, so that it stays the same.",
      ),
      btn("Done, next step", go({ a: 1, open: 1 }), { cls: "main wd" }),
    ),
    part(
      1,
      "Test that it works",
      h(
        "p",
        {},
        "Turn Wi-Fi off and on, on every phone and computer. They keep their old setting until they reconnect, sometimes for a day.",
      ),
      h("p", { class: "gap" }, ABOUT),
      checkBox(test),
      CK.n == null
        ? null
        : h(
            "p",
            { class: "sub gap" },
            CK.n
              ? CK.n === 1
                ? "Another device already asks the blocker. If that is only your router, do the first step as well."
                : CK.n + " other devices already ask the blocker."
              : "No other device has asked the blocker yet.",
          ),
    ),
    zoneGap() && !follows()
      ? h(
          "div",
          { class: "note inf", "data-id": "cz" },
          ic("info"),
          h(
            "span",
            { class: "nx" },
            B("The blocker’s clock isn’t on your time zone."),
            ` ${ahead()} Updates and restarts follow the blocker’s clock.`,
          ),
          sm("Use my time zone", (e) => useMyZone(e.currentTarget), { k: "cz" }),
        )
      : null,
    btn(all ? "Open the dashboard" : "Skip for now", leave, {
      cls: "wd" + (all ? " main" : ""),
      k: "sk",
    }),
  );
}
