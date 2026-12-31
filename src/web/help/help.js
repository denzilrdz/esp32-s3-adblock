// The help page for people without the dashboard password (ARCHITECTURE.md §5.12). It has the same
// origin as the dashboard, so the same rules hold: no markup from text, and nothing is read from
// the address of the page.
(() => {
  "use strict";
  const $ = (id) => document.getElementById(id);
  const KEY = "adblock.help"; // shows the requests to the browser that made them, and to no other
  const good = (k) => /^[0-9a-f]{16}$/.test(k);
  let key = "",
    state = null,
    at = 0, // when the state came, by the clock that no setting changes
    until = 0, // stop asking for answers
    busy = 0, // actions running or waiting
    last = Promise.resolve(),
    asked = 0,
    stale = false, // the last look failed
    again = 0, // no look by itself before that
    shown = "",
    hours = []; // [text, answer] of what is open for an hour
  try {
    key = localStorage.getItem(KEY) || "";
  } catch {}
  if (!good(key)) key = "";

  const makeKey = () => {
    if (key) return;
    const b = crypto.getRandomValues(new Uint8Array(8));
    key = Array.from(b, (x) => x.toString(16).padStart(2, "0")).join("");
    try {
      localStorage.setItem(KEY, key);
    } catch {} // then for this visit only
  };

  const AWAY = "The blocker doesn’t answer. Are you in the Wi-Fi at home?";
  // Text of the answer; throws what to show.
  const call = async (path, form) => {
    const stop = new AbortController();
    const timer = setTimeout(() => stop.abort(), 10000);
    let ok, text;
    try {
      const r = await fetch(path, {
        cache: "no-store",
        signal: stop.signal,
        ...(form && {
          method: "POST",
          headers: { "X-Requested-With": "adblock" },
          body: new URLSearchParams(form),
        }),
      });
      ok = r.ok;
      text = await r.text();
    } catch {
      throw AWAY;
    } finally {
      clearTimeout(timer);
    }
    if (!ok) throw text || "The blocker refused this. Check what you typed and try again.";
    return text;
  };

  // After AWAY: whether it got through all the same. Not for a refusal, which has to stay for long
  // enough to be read out.
  const late = {};
  const say = (id, text, bad) => {
    late[id] = null;
    $(id).textContent = text;
    $(id).classList.toggle("er", !!bad);
  };
  const minutes = (s) => {
    const m = Math.ceil(s / 60);
    return m + (m === 1 ? " minute" : " minutes");
  };
  const left = (s) => Math.max(0, s - Math.floor((performance.now() - at) / 1000));

  const NOTES = {
    ready: () => "For this device, for 5 minutes. What the owner has blocked stays blocked.",
    on: () => "Now load the site again. It can take a minute until it works.",
    everyone: () =>
      "The owner has paused ad blocking for everyone. If the site still doesn’t work, something else is wrong.",
    nolist: () =>
      "No block list is loaded, so there is nothing to pause. If the site doesn’t work, something else is wrong.",
    used: (s) => "You have paused 4 times in an hour. You can pause again in " + minutes(left(s.left)) + ".",
    denied: () => "This device can’t pause ad blocking. You can still ask below.",
    unseen: () =>
      "Open any site, then try again. If this stays, this device doesn’t use the blocker directly, so a pause would do nothing. You can still ask below.",
    new: () => "The blocker doesn’t know this device yet. Open any site, then try again.",
    closed: (s) => "No internet for this device " + (s.until ? "until " + s.until : "now") + ".",
    banned: () => "The owner has blocked this device.",
    router: () => "This page can’t tell which device you use. Please tell the owner yourself.",
    busy: () => "Too many devices use this page now. Try again later.",
  };
  const BUTTONS = {
    ready: "Pause for 5 minutes",
    on: "End the pause now",
    new: "Try again",
    unseen: "Try again",
    busy: "Try again",
  };
  const ANSWERS = {
    waiting: ["…", () => "Waiting for the owner"],
    hour: [
      "✓",
      (a) =>
        left(a.left || 0)
          ? "Open for " + minutes(left(a.left)) + " more. Load it again; it can take a minute"
          : "The hour is over",
    ],
    always: ["✓", () => "Open now. Load it again; it can take a minute"],
    no: ["×", () => "The owner said no"],
    done: ["↻", () => "The owner has changed something. Try it again; it can take a minute"],
  };

  const el = (tag, text) => {
    const e = document.createElement(tag);
    if (text) e.textContent = text;
    return e;
  };

  const tick = () => {
    if (!state) return;
    const p = state.pause;
    if (p === "on") {
      const s = left(state.left);
      $("pb").textContent = Math.floor(s / 60) + ":" + String(s % 60).padStart(2, "0");
    }
    $("pd").textContent = (NOTES[p] || NOTES.busy)(state);
    for (const [e, a] of hours) e.textContent = ANSWERS.hour[1](a);
  };

  const show = () => {
    const p = state.pause,
      can = !["closed", "banned", "router"].includes(p);
    // What was said about the pause before.
    if (p !== shown && !busy) say("pm", "");
    // Answered, or forgotten by a restart: nothing will appear.
    if (!busy && !$("am").classList.contains("er") && !state.asks.some((a) => a.state === "waiting"))
      say("am", "");
    shown = p;
    for (const id in late) if (late[id] && late[id]()) say(id, "");
    hours = [];
    $("pt").textContent = p === "on" ? "Ad blocking is paused" : "Pause ad blocking";
    $("pb").hidden = p !== "on";
    $("pp").hidden = !BUTTONS[p];
    $("pp").textContent = BUTTONS[p] || "";
    $("f").hidden = !can;
    $("ac").hidden = !can && !state.asks.length;
    $("ip").textContent = "This device: " + state.ip + ".";
    $("al").replaceChildren(
      ...state.asks.map((a) => {
        const [icon, words] = ANSWERS[a.state] || ANSWERS.waiting;
        const li = el("li"),
          i = el("i", icon),
          div = el("div", a.name),
          e = el("small", words(a));
        i.setAttribute("aria-hidden", "true");
        div.append(e);
        if (a.state === "hour") hours.push([e, a]);
        li.append(i, div);
        return li;
      }),
    );
    tick();
  };

  const load = async () => {
    const me = ++asked;
    try {
      const s = JSON.parse(await call("/help/state" + (key ? "?k=" + key : "")));
      if (me !== asked) return true; // a newer one is on its way
      at = performance.now();
      state = s;
      stale = false;
      show();
      return true;
    } catch (e) {
      again = performance.now() + 20000;
      if (me === asked) stale = true;
      // Once is no reason to take away what is known: the next look can work again.
      if (me === asked && !state) {
        $("pb").hidden = true;
        $("pp").hidden = false;
        $("pp").textContent = "Try again";
        $("pd").textContent = typeof e === "string" ? e : "The blocker gave no useful answer.";
      }
      return false;
    }
  };

  // Not after a press: one at a time. A newer one would make the answer to the last one worthless, and
  // with slow answers none would ever be shown.
  let looking = false;
  const look = async () => {
    if (looking || busy) return;
    looking = true;
    await load();
    looking = false;
  };

  // Only the host goes to the blocker, in the form that DNS has. "" if there is none.
  const host = (s) => {
    try {
      return new URL(/^[a-z][a-z\d+.-]*:\/\//i.test(s) ? s : "http://" + s).hostname.replace(/\.$/, "");
    } catch {
      return "";
    }
  };

  // One request at a time: the blocker has a single task for all pages. A second press of the same
  // button does nothing; the other button waits for its turn.
  const act = async (id, button, work, through) => {
    const b = $(button),
      before = last;
    if (b.getAttribute("aria-disabled")) return;
    b.setAttribute("aria-disabled", "true");
    busy++;
    let done;
    last = new Promise((r) => (done = r));
    await before;
    try {
      say(id, await work());
    } catch (e) {
      say(id, typeof e === "string" ? e : "That didn’t work. Try again.", true);
      if (e === AWAY) late[id] = through;
    }
    until = performance.now() + 600000;
    await load();
    b.removeAttribute("aria-disabled");
    busy--;
    done();
  };

  $("pp").onclick = () => {
    let p;
    act(
      "pm",
      "pp",
      async () => {
        p = state && state.pause;
        if (p !== "ready" && p !== "on") return "";
        return call("/help/pause", { on: p === "on" ? "0" : "1" });
      },
      () => shown !== p,
    );
  };
  $("f").onsubmit = (e) => {
    e.preventDefault();
    const d = host($("d").value.trim());
    if (!d) return say("am", "Type the address of the site, like example.com.", true);
    act(
      "am",
      "ab",
      async () => {
        makeKey();
        const text = await call("/help/ask", { d, k: key });
        $("d").value = "";
        return text;
      },
      () => state.asks.some((a) => a.name === d && a.state === "waiting"),
    );
  };

  const seen = () => document.visibilityState === "visible";
  document.addEventListener("visibilitychange", () => {
    if (!seen()) return;
    until = performance.now() + 600000;
    look();
  });
  setInterval(() => {
    if (!state || !seen()) return;
    tick();
    const over =
      ((state.pause === "on" || state.pause === "used") && !left(state.left)) ||
      hours.some(([, a]) => !left(a.left || 0));
    // Also after the 10 minutes, and then for one more, as a single look can fail.
    if (over && !stale) until = Math.max(until, performance.now() + 60000);
    if (over && performance.now() >= again && performance.now() < until) look();
  }, 1000);
  setInterval(() => {
    if (
      seen() &&
      performance.now() < until &&
      (!state || stale || state.asks.some((a) => a.state === "waiting"))
    )
      look();
  }, 20000);
  until = performance.now() + 600000;
  look();
})();
