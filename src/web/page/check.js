// "Is it working?": do this browser's lookups reach the blocker? It asks for six names that are used
// once, and the blocker says which of these lookups arrived. That is a hint, never a proof
// (ARCHITECTURE.md §5.10), so the words say what arrived, not how the network is set up.
const TRY = "Try again.",
  // Many run one next to this blocker. Ads are blocked there too, limits for a child's device aren't.
  PIHOLE =
    "If that is another ad blocker of yours, such as a Pi-hole, ads are blocked there too, but your rules, profiles and pauses here don’t count there.";
async function checkMe() {
  endCheck();
  const me = (TR = { on: 1, t: "Checking…", x: "This takes a few seconds.", end: new AbortController() });
  let r = null;
  // Nothing else is asked meanwhile: the blocker serves one request at a time.
  hold |= 2;
  try {
    if (running) await running;
    if (TR === me) r = await askCheck(me);
  } finally {
    if (TR === me) {
      endCheck();
      TR = r;
    }
  }
  draw();
  refresh();
}
const wait = (ms) => new Promise((r) => setTimeout(r, ms));
async function askCheck(me) {
  draw();
  const fail = (x) => ({ t: "Couldn’t check", x }),
    silent = fail("The blocker didn’t answer. " + TRY),
    p = await post("/api/check/start");
  if (p.status === 401) return (signedOut(), null);
  // Firmware without it: the buttons go.
  if (p.status === 404) return ((st.nochk = 1), null);
  if (p.status === 403) return fail("Set a dashboard password first.");
  if (p.status === 503) return fail("This check isn’t available on this device.");
  let c;
  try {
    c = JSON.parse(p.text);
  } catch {}
  if (!p.ok || !c) return silent;
  if (TR !== me) return null;
  const at0 = Date.now(),
    all = c.names.length;
  let elsewhere = 0, // answers: the blocker never gives a real address, so another DNS server did
    open = all,
    six = 0,
    was, // both as they were when the check was over: stopping it ends the open ones
    r;
  for (const n of c.names)
    fetch("http://" + n + "/", {
      mode: "no-cors",
      credentials: "omit",
      referrerPolicy: "no-referrer",
      cache: "no-store",
      signal: me.end.signal,
    })
      .then(
        () => elsewhere++,
        () => {},
      )
      .finally(() => open--);
  try {
    for (;;) {
      await wait(1000);
      if (TR !== me) return null;
      const at = Date.now() - at0;
      r = null;
      try {
        r = await get("/api/check?id=" + c.id, 5000);
      } catch (e) {
        if (e.status === 401) return (signedOut(), null);
        if (e.status === 404 || e.status === 409) return { t: "The check ended early", x: TRY };
      }
      if (r && r.seen === all) {
        six ||= Date.now() - at0;
        if (!open) break;
      }
      // A device with a dead DNS server asks the next one after about 5 s, and a slow answer to one of
      // the names needs its time too. Only the answer that decides counts.
      if (at >= c.waitMs && (!six || at - six >= 2000)) break;
    }
    was = [elsewhere, open];
  } finally {
    me.end.abort();
  }
  if (TR !== me) return null;
  if (!r) return silent;
  // Does DNS run, is there a list, who is paused or in a bedtime: from now, not from half a minute ago.
  try {
    await stats("/api/stats?view=live");
    PR = null;
    LAST.prof = 0;
    if (S.family && S.family.profiles) {
      await ASK.prof();
      if (!(HI && HI.you)) await ASK.hist();
    }
  } catch {}
  // Is there really a second blocker? From now as well: an old answer doesn't count.
  let two = "";
  if (S && S.follow === "main")
    try {
      await ASK.follow();
      two = twin();
    } catch {}
  else if (S) two = twin();
  return TR === me && S ? { ...verdict(r, all, ...was, two), via: r.via, same: r.same, v: 1 } : null;
}
// two: the other blocker, "" without one.
function verdict(r, all, elsewhere, open, two) {
  const n = r.seen,
    some = `${n} of ${all} test lookups arrived.`,
    // There is a key for a second one, but it hasn't asked lately: nobody can tell whether it exists.
    maybe = !two && S.follow === "main",
    also = n === all && elsewhere,
    // Why the device at this address has no internet now, "" if it has.
    off = (ip) => {
      const c = client(ip) || {},
        p = profOf(c.profile);
      return c.banned
        ? "It is paused until you resume it under Devices."
        : p && p.state !== "open"
          ? `Its profile is ${Pn(p)}. ${shutWords(p)}.`
          : "";
    },
    // Only an address that asks is refused: through a router, a pause of this device changes nothing.
    own = r.same && (r.banned ? "It is paused until you resume it under Devices." : off(me())),
    by = r.other && r.via.find(off),
    but = (t, x) => ({
      bad: 1,
      t: "Lookups arrive, but " + t,
      x: `${x} ${some}${also && !two ? " This browser probably uses another DNS server too." : ""}`,
    });
  // The blocker's own trouble, before anything is said about this browser or its network.
  if (mute() || noStore()) {
    const [t, x] = issWords(mute() ? "dns_down" : "storage_unreadable");
    return { bad: 1, t: t.slice(0, -1), x: mute() ? x : x + " " + some };
  }
  if (!n && two)
    return {
      t: "No lookups arrived here",
      x: `They may all have gone to ${two}. Check there too. If none arrive there either, this browser uses another DNS server. Common causes: secure DNS in the browser, a VPN, or iCloud Private Relay.`,
    };
  if (!n && maybe)
    return {
      t: "No lookups arrived here",
      x: "If you have a second blocker, they may all have gone there: check there too. If not, this browser uses another DNS server. Common causes: secure DNS in the browser, a VPN, iCloud Private Relay, or a DNS server set in the router.",
    };
  if (!n)
    return {
      bad: 1,
      t: "No lookups arrived",
      x: "This browser probably uses another DNS server. Common causes: secure DNS in the browser, a VPN, iCloud Private Relay, or a DNS server set in the router. If your first DNS server is another ad blocker of yours, such as a Pi-hole, they may all have gone there.",
    };
  // Whether a device that asks has no internet can't be told without its profile.
  const f1 = S.family || {},
    asks = [...(r.same ? [me()] : []), ...(r.other ? r.via : [])],
    limits =
      f1.incomplete || asks.some((ip) => (client(ip) || {}).profile && !profOf(client(ip).profile))
        ? " Limits of a profile may still apply."
        : "";
  // Arriving isn't blocking.
  if (own) return but("this device has no internet right now", own);
  if (by) return but(label(by) + " has no internet right now", "They come through it. " + off(by));
  if (!r.blocking) return but("blocking is off", "Ads are not blocked until you turn it on again.");
  if (!S.blocklist.entries)
    return but("there is no blocklist", "Nothing is blocked except by your own rules. Update the blocklist.");
  // With two blockers a device may ask either: that is how the owner set it up.
  const part = two && (n < all || also || open);
  if (maybe && (n < all || also))
    return {
      t: "Another DNS server may answer too",
      x: `${some} Some went to another DNS server${n < all ? "" : " as well"}. If that is your second blocker, all is well. If you have no other ad blocker, remove the other server from the router or this device.${limits}`,
    };
  if (n < all && !two)
    return {
      bad: 1,
      t: "Only some lookups reach the blocker",
      x: `${n} of ${all} arrived. Often a second DNS server is set in the router or on this device. ${PIHOLE} If not, remove it, then check again.`,
    };
  if (also && !two)
    return {
      bad: 1,
      t: "Another DNS server probably answers too",
      x: `The lookups arrive, but this browser probably also uses another DNS server, so ads can get through. Look for a second DNS server in the router or on this device. ${PIHOLE} If this computer runs its own web server, that can cause this message too.`,
    };
  if (open && !two)
    return {
      t: "Couldn’t tell for sure",
      x: `All ${all} lookups arrived, but it isn’t clear whether another DNS server answers too. ${TRY}${limits}`,
    };
  return {
    ok: 1,
    t: "Lookups reach the blocker",
    x:
      (r.same
        ? `${n < all ? `${n} of` : "All"} ${all} test lookups from this browser arrived.`
        : `They came through ${r.via.map(label).join(" and ")}, probably your router. The blocker can’t tell your devices apart then.`) +
      (part ? ` Some lookups may have gone to ${two}. That is fine.` : "") +
      limits,
  };
}
const ABOUT =
  "Checks whether this browser’s lookups reach the blocker. If they don’t, the browser asks the project’s website for a few random names.";
// What came out, and the button. ABOUT has to stand above it: where names go to is said before.
const checkBox = (job = checkMe) =>
  st.nochk
    ? null
    : [
        h(
          "div",
          { role: "status", class: "gap", "data-id": "tr" },
          TR
            ? tip(
                TR.ok ? "inf good" : TR.bad ? "bad" : "inf",
                TR.ok ? "ok" : TR.bad ? "warn" : "info",
                B(TR.t + (TR.on ? "" : ".")),
                " " + TR.x,
              )
            : null,
        ),
        btn(TR && !TR.on ? "Check again" : "Check this device", work("Checking", job), {
          cls: "main wd",
          k: "ckm",
        }),
      ];
const checkSheet = (k) => {
  endCheck();
  TR = null;
  sheet("Is it working?", ABOUT, () => [checkBox()], k, 1, endCheck);
};
