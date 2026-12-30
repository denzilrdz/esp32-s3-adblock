// Devices: who asks, how much, and pausing one.
// A row acts on the device it shows, by hardware address if the blocker goes by it.
const target = ({ ip, mac }) => {
  const c = client(ip);
  return mac && !(c && c.key !== "mac") ? { mac } : { ip };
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
// The blocker only has a toggle, so what it did is compared with what was meant.
async function pauseDevice(d, on) {
  if (await moved(d)) return;
  const send = () => post("/api/clients/ban", target(d));
  let r = await send();
  // Someone else had just done the same: switch it back.
  if (r.ok && (r.text === "banned") !== on) r = await send();
  if (r.status === 401) return signedOut();
  if (isBad(r)) return toast(plain(r.text), null, 1);
  await fresh("full");
}
const askPause = (d) => (e) =>
  d.off || !isMe(d.ip)
    ? busy(e.currentTarget, "", () => pauseDevice(d, !d.off))
    : ask(
        "Pause your own device?",
        "This is the device you’re using. It loses internet until you resume it.",
        "Pause it",
        () => pauseDevice(d, true),
        "p" + d.ip,
      );
function devicesPage() {
  const { list, today } = devices(),
    off = list.filter((d) => d.off).length,
    q = st.dq || "",
    o = list
      .filter((d) => !q || d.ip.includes(q) || (d.mac || "").toLowerCase().includes(q))
      .sort((a, b) => (st.sort === "n" ? 0 : b[st.sort] - a[st.sort]) || ipn(a.ip) - ipn(b.ip)),
    mx = Math.max(1, ...list.map((d) => d.q)),
    day = today ? sinceWords() : "since the last start",
    asked = (d) =>
      d.q ? `${many(d.q, "lookup", "lookups")}, ${d.b ? f(d.b) : "none"} blocked` : "No lookups " + day;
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
            ? `${f(list.length)} at home, ${off ? off + " paused" : "none paused"}. Counted ${day}`
            : "Everything that uses the blocker",
        ),
      ),
      list.length > 1
        ? sel(
            "Sort",
            [
              ["q", "Most lookups"],
              ["b", "Most blocked"],
              ["n", "By address"],
            ],
            st.sort,
            (v) => go("sort", v),
            "so",
          )
        : null,
    ),
    list.length > 12 || q || inUse("dq")
      ? h(
          "div",
          { class: "all find" },
          fld({
            id: "dq",
            label: "Find a device",
            type: "search",
            ph: "Part of its address",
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
            h("span", { class: "sub tn" }, d.off ? "Internet paused" : asked(d)),
          ),
          rnd(
            d.off ? "play" : "pause",
            (d.off ? "Resume " : "Pause ") + label(d.ip),
            askPause(d),
            "p" + d.ip,
          ),
        ),
        d.off ? h("div", { class: "hb hatch", "data-id": "h" }) : hb(d, mx),
        open
          ? h(
              "ul",
              { class: "set swap" },
              d.mac ? row("Hardware address", d.mac) : null,
              c ? row("Since the last start", many(c.blocked + c.allowed, "lookup", "lookups")) : null,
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
