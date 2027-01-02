// A second blocker that copies the first. "main": this one is copied, "follower": this one copies, and what is
// copied can only be changed on the main blocker. FO: /api/follow, {err: status} without it.
let FO = null,
  JOIN = 0; // closes the form for following, which is over once this blocker follows
const follows = () => !!S && S.follow === "follower",
  pair = () => (FO && FO.follow) || null,
  // Not stored yet: a restart ends it. It goes on asking after a refusal, until it is stopped.
  pairing = () => !!(pair() && pair().connecting),
  joining = () => pairing() && pair().state === "connecting",
  agoW = (s) => (s < 60 ? "less than a minute" : span(s)) + " ago",
  // Only an address becomes a link.
  mainLink = (t) =>
    pair() && /^[\w.-]+$/.test(pair().address || "")
      ? h(
          "a",
          {
            class: "lk",
            href: "http://" + pair().address + "/",
            target: "_blank",
            rel: "noopener noreferrer",
          },
          t || pair().address,
        )
      : t || "the main blocker";
// The settings that are copied, by their names in /api/config.
const COPIED =
  /^(up_|pad$|ad$|blk_ttl|icloud|ff_canary|priv_rev|tz$|rb_|qlog|find_names|help$|cname|rebind|stale$)/;
// A note with some room around it.
const far = (...k) => h("p", { class: "sub far" }, k);
// Said in each part that can't be changed here, and where it can be.
const copied = () =>
  follows() ? far("Copied from the ", mainLink("main blocker"), ". Change it there.") : null;
// Greys out what is in it.
const lock = (...k) =>
  follows() ? h("fieldset", { class: "lock", disabled: true }, k) : k.length > 1 ? k : k[0];
const saidF = (t) =>
  t
    ? sentence(
        t
          .replace(/firmware/g, "version")
          .replace(/\brewrite/g, "redirect")
          .replace("export the settings", "save a backup"),
      )
    : plain("");

// Before what couldn't be read is given up on a blocker that is copied: the copy may be the only full one.
const givesUp = () =>
  S.follow === "main"
    ? " A second blocker may still have the full list. Save a backup there before you go on. It gets nothing more from here until you make a new key."
    : "";
// Followers ask every 5 minutes. A key alone doesn't mean that there is one.
const RECENT = 1800;
// What the other one of two blockers is called on this one, "" without one, or as long as nobody knows.
const twin = () => {
  if (follows()) return "the main blocker";
  const q = S.follow === "main" && FO && FO.main && FO.main.seen;
  return q && q.ago + (Date.now() - FO.at) / 1000 <= RECENT ? "your second blocker" : "";
};
// Devices may use either of two blockers, and a pause isn't copied.
const onBoth = (t) => (S.follow === "main" || follows() ? " " + t : "");

async function readFollow() {
  const was = FO;
  try {
    FO = { ...(await get("/api/follow")), at: Date.now() };
  } catch (e) {
    if (e.status) FO ||= { err: e.status };
    throw e;
  }
  const a = was && was.follow,
    b = FO.follow;
  // Something was copied, or the role changed: what this page knows is old.
  const anew = a && b && b.changedAgo != null && (a.changedAgo == null || b.changedAgo < a.changedAgo);
  if (S && (S.follow !== FO.role || anew)) {
    S.follow = FO.role;
    LAST.full = LAST.conf = LAST.prof = 0;
  }
  if (!follows()) return;
  for (const k of Object.keys(ED)) if (COPIED.test(k)) delete ED[k];
  joined();
}
function joined() {
  if (!JOIN || !follows()) return;
  JOIN();
  toast(pair() ? `This blocker follows ${pair().address} now` : "This blocker follows another one now");
}
// Where the focus goes after a question: to its button, or to the card if that is gone.
const orCard = (k) => () => ($$("[data-k]").some((e) => e.dataset.k === k) ? k : "fw");
async function tellFollow(path, data, good) {
  const r = await act("/api/follow/" + path, data, good);
  if (S) await fresh("follow");
  return r.ok && !r.bad;
}

// ---- on the main blocker
const KEEP =
  "Keep the key to yourself: whoever has it can read your sites, device names and profiles, and can change the settings of every blocker that follows, also its DNS provider.";
const askKey = (k, anew) =>
  ask(
    anew ? "Make a new key?" : "Let another blocker copy this one?",
    [
      anew ? "The old key ends for every blocker that follows this one. Each needs the new one. " : null,
      KEEP,
    ],
    anew ? "Make a new key" : "Make the key",
    () => newSecret("/api/follow/key", {}, "follow", (v) => pairKey(v, orCard(k))),
    orCard(k),
    anew,
  );
const pairKey = (v, k) =>
  showKey(v, k, "Key for the second blocker", [
    " Enter it on the second blocker, under Settings, together with the address of this one: ",
    B(S.ip),
    ". ",
    KEEP,
  ]);
function mainPart(m) {
  const q = m.seen;
  return [
    say(
      B("Another blocker can copy this one."),
      " ",
      q ? `${q.host} (${q.ip}) asked ${agoW(q.ago)}.` : "No other blocker has asked since the last start.",
    ),
    m.storageReset
      ? tip(
          "bad",
          "warn",
          "This blocker has started again without some of its entries, so the second one gets nothing from here. It still has its full list: save a backup there first, then check the entries here, make a new key and pair again.",
        )
      : q && q.refused
        ? tip(
            "bad",
            "warn",
            "This blocker couldn’t give it a copy, because its storage or lists can’t be read.",
          )
        : null,
    far("Pauses, and what is allowed for a while, count on one blocker only."),
    far(
      "Withdraw the key before you give this blocker away: resetting it with its button doesn’t do that. If one that follows is lost or stolen, withdraw the key, press “Stop following” on every other one, then pair again with a new key.",
    ),
    fill(),
    acts(
      btn("New key", () => askKey("fk1", 1), { k: "fk1" }),
      btn(
        "Withdraw the key",
        () =>
          ask(
            "Withdraw the key?",
            "No blocker can follow this one any more. The others keep what they have copied. They go on trusting this key until you press “Stop following” there.",
            "Withdraw the key",
            () => tellFollow("key/remove", {}, "The key is withdrawn"),
            orCard("fk2"),
            1,
          ),
        { k: "fk2" },
      ),
    ),
  ];
}

// ---- on the second one
// It stays open until the main blocker has answered. Closing it before that ends the attempt.
function followForm(k) {
  let on = 0,
    wrong,
    q,
    d;
  const start = async (address, key) => {
    on = wrong = 0;
    if (pairing()) await post("/api/follow/stop", {});
    const r = await post("/api/follow/start", { address, key });
    if (r.status === 401) return signedOut();
    if (!r.ok) {
      wrong = /^that is not a key/.test(r.text) ? "fk" : "fa";
      return void bad($("form", d).elements[wrong], saidF(r.text));
    }
    on = 1;
    await fresh("follow");
  };
  d = sheet(
    "Follow another blocker",
    "Both have to be in the same home network and have version 1.0.0 or newer. An address that stays the same is best.",
    (x) => {
      const wait = on && joining();
      // The statistics can say so first.
      if (JOIN && follows()) queueMicrotask(joined);
      return form(
        (el) => {
          const a = el.fa.value.trim(),
            key = el.fk.value.trim();
          if (!a) return bad(el.fa, "Enter its address, like 192.168.1.5.");
          if (!key) return bad(el.fk, "Enter the key that the main blocker has shown.");
          q = ask(
            "Replace what is on this blocker?",
            [
              "Your sites, paused devices, names, lasting redirects, profiles and most settings are ",
              B("replaced by those of the main blocker"),
              ". This can’t be undone. The blocker may restart once, and websites won’t load for about 10 seconds. ",
              h("button", { type: "button", class: "lk", onclick: backup }, "Save a backup first"),
            ],
            "Replace and follow",
            () => start(a, key),
            () => wrong || "fg",
            1,
          );
        },
        h(
          "div",
          { role: "alert" },
          on && pairing() && !wait
            ? tip("bad", "warn", saidF(pair().text), mixedUp(pair(), "cancel this"))
            : null,
        ),
        fld({
          id: "fa",
          label: "Address of the main blocker",
          ph: "192.168.1.5",
          max: 64,
          clear: 1,
          hint: "Or its name, like s3adblock.local, if the two have different names.",
        }),
        fld({ id: "fk", label: "Its key", ph: "XXXX-XXXX-…", max: 80, clear: 1 }),
        h(
          "p",
          { class: "sub", role: "status" },
          wait ? "Asking the main blocker. This can take half a minute." : "",
        ),
        two(
          "Cancel",
          h("button", { class: "btn main", disabled: !!wait, "data-k": "fg" }, wait ? "Asking…" : "Follow"),
          x,
        ),
      );
    },
    orCard(k),
    1,
    () => {
      JOIN = 0;
      if (on && st.ph === "in" && !follows()) void giveUp();
    },
    () =>
      on && pairing()
        ? {
            title: "Stop asking?",
            text: "The main blocker hasn’t given a copy yet.",
            verb: "Stop",
            no: "Go on asking",
          }
        : ["fa", "fk"].some((i) => $("#" + i, d).value.trim()),
  );
  JOIN = () => {
    if (q && q.open) q.close();
    d.close();
  };
}
// The main blocker can answer just before the attempt is ended.
async function giveUp() {
  await fresh("follow");
  if (!S) return;
  const late = follows();
  if ((await tellFollow("stop", {})) && late)
    toast(
      "The main blocker had answered already. This blocker may have its lists and settings now, but doesn’t follow it.",
      null,
      1,
    );
}
// Only until the first copy: most likely the new, empty blocker was made the main one. after: what ends the pairing.
const mixedUp = (p, after, stop) =>
  p.state !== "main_empty"
    ? null
    : [
        ` If so, ${after}, then set it up the other way round.`,
        stop
          ? h(
              "p",
              { class: "gap" },
              sm("Stop following", () => stopIt("fs2"), { k: "fs2", cls: "main" }),
            )
          : null,
        h(
          "p",
          { class: "gap" },
          sm(
            "Copy the empty lists too",
            () =>
              ask(
                "Copy the empty lists?",
                "This removes all sites, paused devices, names, lasting redirects and profiles on this blocker.",
                "Copy the empty lists too",
                () => tellFollow("now", { empty: 1 }, "Asking the main blocker"),
                orCard("fe"),
                1,
              ),
            { k: "fe" },
          ),
        ),
      ];
const stopIt = (k) =>
  ask(
    "Stop following?",
    "Everything that was copied stays, and you can change it here again. Later changes on the main blocker don’t arrive any more.",
    "Stop following",
    () => tellFollow("stop", {}, "This blocker is on its own now"),
    orCard(k),
  );
function followPart(p) {
  const ok = p.state === "ok",
    first = p.state === "connecting";
  return [
    say(
      B(ok ? "Up to date." : first ? "Asking the main blocker." : "Not up to date."),
      ` This blocker copies `,
      mainLink(),
      ". ",
      p.okAgo == null ? "No copy yet since the last start." : `Last copy ${agoW(p.okAgo)}.`,
    ),
    ok || first
      ? null
      : tip(
          // These pass by themselves.
          ...(/^wait_|busy|memory/.test(p.state) ? ["inf", "info"] : ["bad", "warn"]),
          saidF(p.text),
          /^(wrong_key|main_reset)$/.test(p.state)
            ? " To enter it, stop following, then set it up again with the new key."
            : "",
          mixedUp(p, "stop following", 1),
        ),
    p.mainUploaded
      ? far(
          "The main blocker uses a list file that somebody uploaded. That isn’t copied: upload the same file here, under Blocking.",
        )
      : null,
    far(
      "Changes there arrive within 5 minutes. The daily list update and a planned restart happen about 90 minutes later than there, so that the two never stop together. Pauses, and what is allowed for a while, count on one blocker only. Before you give this blocker away, stop following: resetting it with its button doesn’t do that.",
    ),
    fill(),
    acts(
      btn(
        "Copy now",
        work("Asking", () => tellFollow("now", {}, "Asking the main blocker")),
        { k: "fn1" },
      ),
      p.state === "main_empty" ? null : btn("Stop following", () => stopIt("fs1"), { k: "fs1" }),
    ),
  ];
}
function followCard() {
  if (!S.follow) return null;
  const p = pair();
  return h(
    "section",
    { class: "card all", "data-id": "fw", "data-k": "fw", tabindex: -1 },
    head("Second blocker"),
    !FO
      ? grey(54, 88, 70)
      : FO.err
        ? say("This can’t be shown right now. Trying again by itself.")
        : FO.role === "main" && FO.main
          ? mainPart(FO.main)
          : FO.role === "follower" && p
            ? followPart(p)
            : pairing()
              ? [
                  joining()
                    ? say(B("Asking the main blocker"), " at ", p.address, ".")
                    : tip("bad", "warn", saidF(p.text), mixedUp(p, "cancel this")),
                  acts(
                    btn(
                      "Cancel",
                      work("Stopping", async () => {
                        await giveUp();
                        fo("fw");
                      }),
                      { k: "fc" },
                    ),
                  ),
                ]
              : [
                  say(
                    "With two blockers, websites still load when one is off. The second one copies the first, so you change things in one place only.",
                  ),
                  h(
                    "ul",
                    { class: "set" },
                    row(
                      "1. On the main blocker",
                      "Make a key there. It is shown once",
                      sm("Make a key", () => askKey("fw1"), {
                        k: "fw1",
                        l: "Make a key for a second blocker",
                      }),
                    ),
                    row(
                      "2. On the second one",
                      "Enter the address of the main one, and the key",
                      sm("Follow", () => followForm("fw2"), { k: "fw2", l: "Follow another blocker" }),
                    ),
                  ),
                  far("Your router has to give out both addresses as DNS servers."),
                ],
  );
}
// After a login: a reset with the button doesn't end it, so whoever has the blocker now has to know.
function pairNote() {
  if (!st.pair || !/^(main|follower)$/.test(S.follow || "")) return null;
  const p = pair();
  return note(
    "f",
    0,
    "info",
    S.follow === "main"
      ? [
          B("Another blocker can copy this one."),
          " It gets your sites, device names and profiles. ",
          link("Look in Settings", "settings", { to: "fw" }),
        ]
      : [
          B("This blocker follows another one"),
          p ? [", ", mainLink()] : "",
          ". Sites, names and profiles come from there. Change them there. ",
          p && !/^(ok|connecting)$/.test(p.state) ? saidF(p.text) + " " : "",
          link("Look in Settings", "settings", { to: "fw" }),
        ],
    sm("OK", () => go("pair", 0), { k: "fo" }),
  );
}
