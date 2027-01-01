// Devices: who asks, how much, naming one and pausing one.
const KINDS = [
  ["", "Not set"],
  ["phone", "Phone"],
  ["tablet", "Tablet"],
  ["laptop", "Computer"],
  ["tv", "TV"],
  ["speaker", "Speaker"],
  ["console", "Game console"],
  ["camera", "Camera"],
  ["printer", "Printer"],
  ["watch", "Watch"],
  ["smart", "Smart device"],
  ["other", "Something else"],
];
// The word for a kind, or nothing for one that this page doesn't know.
const kindOf = (t) => t && (KINDS.find((k) => k[0] === t) || [])[1];
// The same inside a sentence.
const kindWord = (t) => (t === "tv" ? "TV" : kindOf(t).toLowerCase());
// The kind that the blocker found, as the guess that it is. "" if the owner chose one, or for "Something else".
const guess = ({ type, foundType: t }) =>
  !type && kindOf(t) && t !== "other" ? `Probably a ${kindWord(t)}.` : "";
// Whether what it is called is only what it calls itself.
const foundName = (c) => !!c && !c.name && !!c.found;
// Said in the list, as anything a device says about itself may be wrong.
const foundWords = (d) =>
  foundName(d) ? ["Name found by itself.", h("br")] : !d.name && guess(d) ? [guess(d), h("br")] : null;
// A row acts on the device it shows, by hardware address if the blocker goes by it.
const target = ({ ip, mac }) => {
  const c = client(ip);
  return mac && (!c || c.key === "mac" || !c.ip) ? { mac } : { ip };
};
// Its numbers and the list of devices are two answers. If an address went to another device between
// them, nothing is sent: both are read again, and the row shows who has it now.
async function moved({ ip, mac }) {
  const c = client(ip);
  if (!c || macOf(c) === mac) return false;
  await fresh("full", "hist");
  toast("Another device may have this address now. Nothing was changed. Look at the list again.", null, 1);
  return true;
}
// What goes by an address needs to be sure who has it now.
const whoNow = async (d) => !!target(d).mac || sure("live");
// Sends a change for this device. If its hardware address turns out to stand for several devices, once
// more by IP address, but only if that is still this one's.
async function tell(path, d, x) {
  const send = () => {
    const t = target(d);
    return post(path, { ...(/profiles/.test(path) ? { device: t.mac || t.ip } : t), ...x });
  };
  const r = await send();
  if (r.status !== 400 || !/^several devices/.test(r.text)) return r;
  if (!(await sure("live"))) return { moved: 1 };
  if (target(d).mac) return r;
  return (await moved(d)) ? { moved: 1 } : send();
}
// The blocker only has a toggle, so what it did is compared with what was meant.
async function pauseDevice(d, on) {
  if (!(await whoNow(d)) || (await moved(d))) return;
  // Said without the list around it, so a name that the device chose has its address with it.
  const who = foundName(client(d.ip)) ? `${client(d.ip).found} (${d.ip})` : label(d.ip),
    send = () => tell("/api/clients/ban", d);
  let r = await send();
  // Someone else had just done the same: switch it back. Then it isn't this page's to undo.
  const theirs = r.ok && (r.text === "banned") !== on;
  if (theirs) r = await send();
  if (r.moved) return;
  if (r.status === 401) return signedOut();
  if (isBad(r)) return toast(plain(r.text), null, 1);
  await fresh("full");
  if (on) toast(`${who} has no internet now.`, theirs ? null : () => pauseDevice(d, false));
}
const askPause = (d) => (e) =>
  d.off || !(isMe(d.ip) || (d.mac && d.mac === macOf(client(me()))))
    ? busy(e.currentTarget, "", () => pauseDevice(d, !d.off))
    : ask(
        "Pause your own device?",
        "This is the device you’re using. It loses internet until you resume it.",
        "Pause it",
        () => pauseDevice(d, true),
        "p" + d.ip,
      );
function nameIt(d) {
  // What was found is filled in. Saving keeps the name, but a kind only if it was chosen here: a better guess
  // can still take the place of this one.
  const kind = kindOf(d.foundType) ? d.foundType : "";
  let type;
  sheet(
    d.name ? "Rename this device" : "Name this device",
    "",
    (x) =>
      form(
        async (el, b) => {
          const name = el.dn.value.trim();
          if ([...name].length > 32) return bad(el.dn, "Use up to 32 characters.");
          if (!(await busy(b, "Saving", () => sure("live")))) return;
          if (await moved(d)) return x();
          // Behind a repeater a hardware address stands for several devices.
          const c =
            client(d.ip) ||
            S.clients.find((q) => d.mac && macOf(q) === d.mac && d.key !== "ip" && q.key !== "ip");
          if (!c) {
            x();
            return toast("The blocker doesn’t know this device right now. Nothing was saved.", null, 1);
          }
          if (["name", "type"].some((k) => (c[k] || "") !== (d[k] || ""))) {
            x();
            nameIt({ ...c, ip: idOf(c), mac: macOf(c) });
            return toast(
              "The name or kind of this device was changed elsewhere. Nothing was saved. This is how it is now.",
              null,
              1,
            );
          }
          // With the name the blocker would drop the kind, too.
          if (!name) type ??= d.type || undefined;
          const r = await busy(b, "Saving", async () =>
            settle(await tell("/api/devices/set", d, { name, ...(type != null && { type }) })),
          );
          if (!r.moved && (!r.ok || r.bad)) return;
          x();
          // Else it would look as if nothing had been saved.
          if (!r.moved && !name && foundName(client(d.ip)))
            toast(`It has no name from you, so the found one is shown: ${label(d.ip)}`);
        },
        fld({
          id: "dn",
          label: "Name",
          ph: "Kitchen tablet",
          val: nameOf(d),
          clear: 1,
          hint: foundName(d)
            ? "The device chose this name itself. Save to keep it, or write your own." +
              (label(d.ip) === d.found
                ? ""
                : ` Look twice: it could mean another device. This one has the address ${d.ip}.`)
            : !d.name
              ? ""
              : d.found
                ? `Leave it empty to use the name that was found: ${d.found}`
                : "Leave it empty to remove the name.",
        }),
        h(
          "ul",
          { class: "set" },
          row(
            "Kind of device",
            kind && d.type ? "Found by itself: " + kindWord(kind) : guess(d),
            sel(
              "Kind of device",
              kind ? [["", "As found"], ...KINDS.slice(1)] : KINDS,
              d.type || "",
              (v) => (type = v),
              "",
              "lt",
            ),
          ),
        ),
        two("Cancel", submit("Save"), x),
      ),
    "n" + d.ip,
  );
}
// Which hardware address, and what the name and the pause go by.
const hwRow = (d) =>
  row(
    "Hardware address",
    !d.mac
      ? "Not known, so name, pause and profile go by the address."
      : [
          d.mac,
          d.key === "ip"
            ? [
                h("br"),
                "Several devices share it, probably behind a repeater. Name, pause and profile go by the address.",
              ]
            : // The second digit says that the device made it up.
              private1(d.mac)
              ? [
                  h("br"),
                  "This is a private address. If the device changes it, it shows up as a new one, without its name, pause and profile.",
                ]
              : null,
        ],
  );
// Saved things that can't be read completely: nothing can be changed until the owner starts again with
// what is left. what: their names in the first sentence.
// done: what is left to do then, if something was lost.
const broken1 = (path, what, text, q, lost, done) =>
  note(
    path,
    0,
    "warn",
    [B(what + " couldn’t be read,"), " " + text],
    follows()
      ? null
      : sm(
          "Start again",
          () =>
            ask(
              q,
              lost + givesUp(),
              "Start again",
              async () => {
                const r = await post(`/api/${path}/reset`, {});
                LAST.prof = 0;
                await settle(r);
                if (r.ok && !r.bad) toast(done && /the rest is lost/.test(r.text) ? done : plain(r.text));
              },
              "z" + path,
              1,
            ),
          { k: "z" + path },
        ),
  );
const damaged = () => [
  S.devicesIncomplete &&
    broken1(
      "devices",
      "Some device names",
      "so no name can be changed. Restart the blocker first, under Settings. If this stays, start again with the names that are left.",
      "Start again with the names that are left?",
      "Names you gave that are still shown here stay. The others are lost.",
    ),
  S.bansIncomplete &&
    broken1(
      "bans",
      "Some pauses",
      "so a device you paused may be online again. Pausing and resuming don’t work until this is solved. Restart the blocker first, under Settings. If this stays, start again with the pauses that are left.",
      "Start again with the pauses that are left?",
      "Devices shown as paused here stay paused. All others are online. A pause may also be on the wrong device: look through the list afterwards.",
      "Done. Look through your devices: pause again what is missing, and resume what is paused by mistake.",
    ),
];
function devicesPage() {
  const { list, today } = devices(),
    // Which profile it has, and whether that has no internet now.
    inP = (d) => profOf(d.profile),
    shut = (d) => d.off || (inP(d) && inP(d).state !== "open"),
    off = list.filter(shut).length,
    q = st.dq || "",
    o = list
      .filter((d) => [nameOf(d), d.ip, d.mac].some((x) => (x || "").toLowerCase().includes(q)))
      .sort((a, b) => (st.sort === "n" ? 0 : b[st.sort] - a[st.sort]) || byName(a, b)),
    mx = Math.max(1, ...list.map((d) => d.q)),
    day = today ? sinceWords() : "since the last start",
    asked = (d) =>
      d.q
        ? `${many(d.q, "lookup", "lookups")}, ${d.b ? f(d.b) : "none"} blocked`
        : d.seen === false
          ? "Not seen since the last start"
          : "No lookups " + day,
    order =
      list.length > 1
        ? sel(
            "Sort",
            [
              ["q", "Most lookups"],
              ["b", "Most blocked"],
              ["n", "By name"],
            ],
            st.sort,
            (v) => go("sort", v),
            "so",
          )
        : null;
  return [
    h(
      "div",
      { class: "pg" },
      h(
        "div",
        {},
        h("h1", {}, "Devices"),
        h(
          "p",
          {},
          list.length
            ? `${many(list.length, "device", "devices")}${noStore() ? ", pauses are off" : off ? `, ${off} without internet` : ""}. Counted ${day}`
            : "Everything that uses the blocker",
        ),
      ),
      profs().length ? null : order,
    ),
    requests(),
    profiles(),
    profs().length && !noStore() ? h("div", { class: "pg sec" }, h("h2", {}, "All devices"), order) : null,
    noStore() ? null : damaged(),
    list.length > 12 || q || inUse("dq")
      ? h(
          "div",
          { class: "all find" },
          fld({
            id: "dq",
            label: "Find a device",
            type: "search",
            ph: "Part of its name or address",
            icon: "search",
            clear: 1,
            max: 40,
            val: q,
            oninput: (e) => go("dq", e.target.value.trim().toLowerCase()),
          }),
        )
      : null,
    !list.length
      ? card(
          "all",
          none(
            "devices",
            "No device has asked yet",
            "Your router has to send devices to the blocker first. ",
            h("button", { type: "button", class: "lk", onclick: openSetup }, "Show me how"),
          ),
        )
      : !o.length
        ? card("all", none("search", "Nothing here", "No device fits this search."))
        : null,
    o.map((d) => {
      const open = st.dopen === d.ip,
        c = client(d.ip);
      return h(
        "section",
        { class: "card dv" + (d.off ? " off" : ""), "data-id": "v" + d.ip },
        h(
          "div",
          { class: "r" },
          dic(d),
          h(
            "button",
            {
              type: "button",
              class: "nm",
              "aria-expanded": String(open),
              "data-k": "d" + d.ip,
              onclick: () => go("dopen", open ? "" : d.ip),
            },
            h("h2", { class: "brk" }, label(d.ip), mineTag(d.ip)),
            h(
              "span",
              { class: "sub tn brk" },
              foundWords(d),
              pausedTil(d) && !shut(d) ? `Ad blocking paused until ${clk(pausedTil(d))}. ` : null,
              d.off
                ? "Internet paused"
                : !inP(d)
                  ? asked(d)
                  : inP(d).state === "open"
                    ? [inP(d).name, ": ", asked(d)]
                    : `${inP(d).name}: ${shutWords(inP(d))}`,
            ),
          ),
          // Pauses can't be saved then, and the blocker refuses them.
          noStore() || S.bansIncomplete || follows()
            ? null
            : rnd(
                d.off ? "play" : "pause",
                (d.off ? "Resume" : "Pause") + " the internet of " + label(d.ip),
                calm(askPause(d)),
                "p" + d.ip,
              ),
        ),
        shut(d) ? h("div", { class: "hb hatch", "data-id": "h" }) : hb(d, mx),
        open
          ? h(
              "ul",
              { class: "set swap" },
              c
                ? row(
                    "Name",
                    foundName(d)
                      ? [d.found, h("br"), "The device chose this name itself, so it may be wrong."]
                      : d.name || (S.devicesIncomplete ? "Not known" : "None yet"),
                    noStore() || S.devicesIncomplete || follows()
                      ? null
                      : sm(d.name ? "Rename" : d.found ? "Keep or change" : "Name", () => nameIt(d), {
                          k: "n" + d.ip,
                          l:
                            (d.name ? "Rename " : d.found ? "Keep or change the name " : "Name ") +
                            label(d.ip),
                        }),
                  )
                : null,
              c && nameOf(d) ? row("Address", c.ip || "None at the moment") : null,
              c && guess(d) ? row("Kind of device", guess(d)) : null,
              c ? profRow(d) : null,
              c ? hwRow(d) : null,
              c ? row("Since the last start", many(c.blocked + c.allowed, "lookup", "lookups")) : null,
              follows() ? h("li", {}, copied()) : null,
              CF && CF.qlog === "full" && !d.ip.includes(":")
                ? row(
                    "Activity",
                    "What it asked for",
                    sm("Show", see("activity", { dev: d.ip }), { k: "da", l: "Show its activity" }),
                  )
                : null,
            )
          : null,
      );
    }),
  ];
}
