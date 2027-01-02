// Home. Every card is made from data that is there; what is unknown is left out, never drawn as zero.
let M = null; // days() of this drawing: hours, today, the last 24
const pc = (a, b) => (b ? Math.round((100 * a) / b) : 0),
  frac = (n) =>
    n >= 45 && n <= 55
      ? "About half"
      : n >= 30 && n <= 37
        ? "One in three"
        : n >= 23 && n <= 27
          ? "One in four"
          : n >= 18 && n <= 22
            ? "One in five"
            : n >= 9 && n <= 11
              ? "One in ten"
              : n
                ? n + "%"
                : "Less than 1%";
const PART = [
    "night",
    "early morning",
    "morning",
    "late morning",
    "afternoon",
    "afternoon",
    "evening",
    "evening",
  ],
  // Name of the day `back` days ago in the blocker's time
  dayName = (back, weekday) =>
    new Intl.DateTimeFormat("en", { weekday, timeZone: "UTC" }).format((M.now.n - back) * 864e5);
// Nearly everything stopped: a rule that is far too wide. Not worth a warning for a handful of lookups.
const tooMuch = () => M && M.T.q > 50 && M.T.b / M.T.q > 0.97;
const fixIt = (e) => see("activity", { flt: "b", dev: CF && CF.qlog === "full" ? me() : "", help: 1 })(e);
const cmp = [
  ["s-or", "Blocked"],
  ["s-ye", "Let through"],
];

function hero() {
  const off = !S.blocking,
    x = tooMuch(),
    dv = devices(),
    lead = dv.today && [...dv.list].sort((a, b) => b.b - a.b)[0],
    T = M ? M.T : { q: S.dns.queries, b: S.dns.blocked },
    y = M && yesterday(M),
    Y = y && Math.round(y),
    d = Y ? Math.round((100 * (T.b - Y)) / Y) : 0,
    had = lead && lead.b && sinceWords() === "today" ? [B(label(lead.ip)), " had the most."] : null,
    line = off
      ? offText()
      : x
        ? [
            B("Nearly every lookup is being stopped"),
            ", so most sites won’t open. One of your blocked sites may cover too much.",
          ]
        : !M
          ? [
              "Counted since the last start, ",
              B(span(S.uptimeSec) + " ago"),
              !S.timeSynced
                ? ". Days and hours follow as soon as the clock is set."
                : HI && HI.none === 503
                  ? ". The blocker is short of memory, so there are no charts right now."
                  : HI && HI.none === 404
                    ? ". This version keeps no history for charts."
                    : HI && HI.none
                      ? ". The charts couldn’t be read."
                      : ".",
            ]
          : !T.b
            ? [
                B("Nothing has needed blocking"),
                Y === 0 ? " yet today, and none by this time yesterday." : " yet today.",
              ]
            : Y == null
              ? ["There is no full day before this one to compare with yet. ", had]
              : !Y
                ? ["None by this time yesterday. ", had]
                : // A share of a handful, just after midnight, would be any number at all.
                  Y < 20
                  ? [B(f(Y)), " by this time yesterday. ", had]
                  : [
                      B(
                        Math.abs(d) < 3
                          ? "About the same"
                          : f(Math.abs(d)) + "% " + (d < 0 ? "fewer" : "more"),
                      ),
                      Math.abs(d) < 3 ? " as yesterday at this time. " : " than yesterday at this time. ",
                      had,
                    ];
  return card(
    M ? "hero" : "hero flat",
    head(M ? "Blocked today" : "Blocked", M && tb("h", "blocked today and yesterday")),
    big(
      T.b,
      off
        ? pill("y", "pause", S.resumeIn ? "Paused until " + until() : "Paused")
        : mute() || noStore()
          ? pill("c-or", "warn", mute() ? "Not answering" : "Nothing is blocked")
          : x
            ? pill("c-or", "warn", "Blocking too much")
            : pill("g", "ok", "Blocking is on"),
    ),
    say(line),
    acts(
      // Allowing a site or a pause wouldn't change anything then.
      mute() || noStore()
        ? null
        : x && !off
          ? btn("Look at your blocked sites", toRules, { cls: "main", k: "fix" })
          : btn("A site isn’t working", fixIt, { cls: "main", k: "fix" }),
      off ? resume() : mute() || noStore() ? null : btn("Pause", pauseBox, { k: "ps", i: "pause" }),
      st.nochk ? null : btn("Check this device", () => checkSheet("cm"), { k: "cm" }),
    ),
    M ? heroChart(T, Y) : null,
  );
}
function toRules(e) {
  see("blocking")(e);
  setTimeout(() => {
    const g = $("#rules");
    if (g) g.scrollIntoView({ behavior: RM.matches ? "auto" : "smooth", block: "start" });
  }, 320);
}
function heroChart(T, Y) {
  const { H, now } = M,
    yd = H[5].some(Boolean),
    // The running hour isn't over, so it isn't a point of the line yet.
    pts = (a, end) => a.map((x, i) => (x && i < end ? [i, x.b] : null)).filter(Boolean),
    t = pts(H[6], now.h),
    y = pts(H[5], 24),
    upTo = (a, q) => a.slice(0, q).reduce((r, x) => r + (x ? x.b : 0), 0);
  if (st.tbl.h)
    return table(
      ["Blocked by", "Today", "Yesterday"],
      [3, 6, 9, 12, 15, 18, 21, 24].map((q) => [
        hr(q),
        q - 3 > now.h ? "" : q > now.h ? f(T.b) + " so far" : f(upTo(H[6], q)),
        yd ? f(upTo(H[5], q)) : "",
      ]),
    );
  // One or two points in an empty field say nothing.
  if (!yd && t.length < 3)
    return h(
      "div",
      { class: "pan swap soon" },
      h(
        "ul",
        {},
        H[6].map(
          (x, i) => x && h("li", {}, h("span", {}, hr(i)), h("b", { class: "tn" }, `${f(x.b)} blocked`)),
        ),
      ),
      h("p", {}, "The curve of the day starts here after three full hours."),
    );
  return h(
    "div",
    { class: "pan swap" },
    key([["s-l1", "Today"], ...(yd ? [["s-l2", "Yesterday"]] : [])]),
    comp(
      "line",
      {
        t,
        y,
        now: Math.max(0, now.h - 1),
        mx: Math.max(10, ...t.map((a) => a[1]), ...y.map((a) => a[1])),
        l:
          `Blocked per hour. Blocked so far today: ${f(T.b)}.` +
          (Y == null ? "" : ` Yesterday at this time: ${f(Y)}.`),
      },
      "ln",
    ),
    h(
      "div",
      { class: "ax" },
      [0, 6, 12, 18, 23].map((a) => h("span", {}, h2(a))),
    ),
  );
}
C.line = (el) => {
  let D,
    at = null;
  const slide = "transition:transform .18s var(--e)",
    line = (o) => s("path", { fill: "none", "stroke-linejoin": "round", "stroke-linecap": "round", ...o }),
    dot = () =>
      s("circle", { r: 6, fill: "var(--a1)", stroke: "var(--on)", "stroke-width": 3.2, style: slide }),
    area = s("path", { fill: "url(#dg)", class: "fa" }),
    base = s("path", { stroke: "var(--on)", "stroke-opacity": 0.6 }),
    rule = s("path", { stroke: "var(--on)", "stroke-width": 1.2, "stroke-dasharray": "4 4", style: slide }),
    today = line({ class: "dr", pathLength: 1, stroke: "var(--on)", "stroke-width": 3 }),
    yest = line({ class: "fa", stroke: "var(--on)", "stroke-width": 1.8, "stroke-dasharray": "1.5 5" }),
    c1 = dot(),
    c2 = dot(),
    bub = h("span", { class: "bub tn" }),
    svg = s(
      "svg",
      { role: "img" },
      s(
        "defs",
        {},
        s(
          "pattern",
          { id: "dg", width: 7, height: 7, patternUnits: "userSpaceOnUse", patternTransform: "rotate(28)" },
          s("rect", { width: 7, height: 2, fill: "var(--on)", "fill-opacity": 0.42 }),
        ),
      ),
      [area, base, rule, yest, today, c2, c1],
    );
  el.append(svg, bub);
  const W = () => el.clientWidth,
    HH = () => el.clientHeight,
    X = (i) => (i / 23) * W(),
    Y = (v) => HH() - 10 - (v / D.mx) * (HH() - 66),
    // Hours without data are gaps: the line starts again after them.
    path = (a) =>
      a
        .map(
          (q, i) =>
            (i && a[i - 1][0] === q[0] - 1 ? "L" : "M") + X(q[0]).toFixed(1) + " " + Y(q[1]).toFixed(1),
        )
        .join(""),
    under = (a) => {
      let r = "";
      for (let i = 0, from = 0; i < a.length; i++)
        if (i === a.length - 1 || a[i + 1][0] !== a[i][0] + 1) {
          const p = a.slice(from, i + 1);
          r += path(p) + `L${X(a[i][0])} ${HH()}L${X(p[0][0])} ${HH()}z`;
          from = i + 1;
        }
      return r;
    };
  const lines = () => {
    if (!W()) return;
    svg.setAttribute("viewBox", `0 0 ${W()} ${HH()}`);
    area.setAttribute("d", under(D.t));
    base.setAttribute("d", `M0 ${HH()}H${W()}`);
    rule.setAttribute("d", `M0 40V${HH()}`);
    today.setAttribute("d", path(D.t));
    yest.setAttribute("d", path(D.y));
  };
  const mark = () => {
    if (!W()) return;
    const e = D.t[D.t.length - 1],
      i = at ?? (e ? e[0] : D.now),
      a = D.t.find((q) => q[0] === i),
      b = D.y.find((q) => q[0] === i),
      x = X(i),
      put = (c, q) => {
        c.style.opacity = q ? 1 : 0;
        if (q) c.style.transform = `translate(${x}px,${Y(q[1])}px)`;
      };
    put(c1, a);
    put(c2, b);
    rule.style.transform = `translateX(${x}px)`;
    bub.textContent =
      hr(i) +
      "  " +
      ([a && f(a[1]) + " today", b && f(b[1]) + " yesterday"].filter(Boolean).join(", ") || "no data");
    const w = bub.offsetWidth;
    bub.style.transform = `translate(${Math.max(8, Math.min(W() - w - 8, x - w / 2))}px,10px)`;
  };
  el.onpointermove = el.onpointerdown = (e) => {
    at = Math.max(0, Math.min(23, Math.round(((e.clientX - el.getBoundingClientRect().left) / W()) * 23)));
    mark();
  };
  el.onpointerleave = () => {
    at = null;
    mark();
  };
  const same = (a, b) => a.length === b.length && a.every((q, i) => q[0] === b[i][0]);
  return (d) => {
    if (d) {
      svg.setAttribute("aria-label", d.l);
      const o = D;
      cancelAnimationFrame(el._r);
      if (o && same(o.t, d.t) && same(o.y, d.y) && JSON.stringify(o) !== JSON.stringify(d)) {
        const mix = (a, b, q) => b.map((v, i) => [v[0], a[i][1] + (v[1] - a[i][1]) * q]);
        return tween(el, 420, (q) => {
          D =
            q === 1
              ? d
              : { t: mix(o.t, d.t, q), y: mix(o.y, d.y, q), mx: o.mx + (d.mx - o.mx) * q, now: d.now };
          lines();
          mark();
        });
      }
      D = d;
    }
    lines();
    mark();
  };
};

// Full-size pills pushed out of their track: only transform moves.
const out = (v, min) => (v > 0 ? `min(100% - ${min}px,${(100 * (1 - Math.min(1, v))).toFixed(2)}%)` : "100%");
// Columns for 24 hours or 30 days. L: [name, totals, known only in part]. A day has large numbers: shortened, or
// they don't fit on a small phone.
const columns = (N) => (el) => {
  let D,
    at = null;
  const n = N > 24 ? cx : f,
    bub = h("span", { class: "bub w tn" }),
    bs = Array.from({ length: N }, (_, n) => {
      const y = h("u", { class: "s-ye" }),
        o = h("u", { class: "s-or" });
      return [h("i", { style: "--n:" + n }, y, o), y, o];
    });
  el.append(...bs.map((b) => b[0]), bub);
  const show = () => {
    const i = at ?? D.pk,
      [o, x, hole] = D.L[i],
      W = el.clientWidth;
    bs.forEach((b, j) => (b[0].className = (j === i ? "at" : "") + (D.L[j][2] ? " hatch" : "")));
    bub.textContent =
      o +
      "  " +
      (!x ? "no data" : hole ? `${n(x.q)} asked in ${x.part}` : `${n(x.q)} asked, ${n(x.b)} blocked`);
    const w = bub.offsetWidth;
    bub.style.transform = `translate(${Math.max(0, Math.min(W - w, ((i + 0.5) / N) * W - w / 2))}px,-40px)`;
  };
  el.onpointermove = el.onpointerdown = (e) => {
    const r = el.getBoundingClientRect();
    at = Math.max(0, Math.min(N - 1, Math.floor(((e.clientX - r.left) / r.width) * N)));
    show();
  };
  el.onpointerleave = () => {
    at = null;
    show();
  };
  return (d) => {
    if (d) {
      D = d;
      bs.forEach(([, y, o], i) => {
        const x = d.L[i][1];
        y.style.transform = `translateY(${out(x && x.q > x.b ? x.q / d.mx : 0, 14)})`;
        o.style.transform = `translateY(${out(x ? x.b / d.mx : 0, 7)})`;
        o.style.visibility = x && x.b ? "" : "hidden";
      });
    }
    show();
  };
};
C.bars = columns(24);
C.days = columns(30);
function bars() {
  const can = HI.days && HI.days.length,
    days30 = can && st.days,
    L = days30
      ? month(HI, M).map(([n, x], i) => [
          i < 29 ? ds.format(n * 864e5) : "Today",
          x,
          !x || !!x.part,
          i < 29 ? dw.format(n * 864e5) : "Today",
        ])
      : M.L.map(([i, x]) => [hr(i), x, 0, hr(i)]),
    T = days30 ? sum(L.map((a) => a[1] && { ...ZERO, q: a[1].q, b: a[1].b })) : M.D,
    // A new blocker: what was before it isn't missing.
    first = L.findIndex((a) => a[1]),
    holes = days30 ? L.slice(first).filter((a) => a[2]).length : 0,
    per = days30 ? "Lookups per day" : "Lookups per hour";
  let pk = L.length - 1;
  L.forEach((a, i) => {
    if (a[1] && (!L[pk][1] || a[1].q > L[pk][1].q)) pk = i;
  });
  const [, P, , o] = L[pk];
  return card(
    "x7",
    h(
      "div",
      { class: "hd rg" },
      h("h2", {}, days30 ? "Last 30 days" : "Last 24 hours"),
      can
        ? seg(
            "Time shown",
            [
              [0, "24 hours"],
              [1, "30 days"],
            ],
            days30 ? 1 : 0,
            (v) => {
              st.days = v;
              draw();
            },
            "rg",
          )
        : null,
      tb("b", per.toLowerCase()),
    ),
    big(T.q, h("small", {}, T.q === 1 ? "lookup" : "lookups")),
    T.q
      ? say(
          days30 ? (pk === 29 ? "Today is the busiest day" : "Busiest on ") : "Busiest at ",
          days30 && pk === 29 ? null : B(o),
          `, with ${many(P.q, "lookup", "lookups")}. `,
          !T.b
            ? "None had to be blocked."
            : T.b === T.q
              ? B("All of them were blocked.")
              : [B(f(T.b)), T.b === 1 ? " was blocked in all." : " were blocked in all."],
          days30
            ? [
                first ? ` Counted since ${L[first][0]}.` : null,
                holes ? ` ${many(holes, "day is", "days are")} not fully known.` : null,
              ]
            : RATE == null
              ? null
              : ` Right now ${RATE < 1 && RATE ? "less than one" : f(RATE)} a minute.`,
        )
      : say("Nobody has asked for anything yet."),
    st.tbl.b
      ? table(
          [days30 ? "Day" : "Hour", "Lookups", "Blocked"],
          L.map(([, x, , l]) => [
            l + (x && x.part ? `, only ${x.part}` : ""),
            x ? f(x.q) : "no data",
            x ? f(x.b) : "",
          ]),
        )
      : [
          fill(),
          comp(
            days30 ? "days" : "bars",
            { L, mx: Math.max(1, ...L.map((a) => (a[1] ? a[1].q : 0))), pk },
            "bars swap",
            {
              role: "img",
              "aria-label": `${per}. Most ${days30 ? "on" : "at"} ${o}: ${f(P.q)}, ${f(P.b)} blocked.`,
            },
          ),
          h(
            "div",
            { class: "bax tn" },
            (days30 ? [0, 10, 20] : [0, 6, 12, 18]).map((i) => h("span", {}, L[i][0])),
            h("span", {}, days30 ? "today" : "now"),
          ),
          h(
            "div",
            { class: "gap" },
            key([...cmp, ...(days30 && L.some((a) => a[2]) ? [["hatch", "Not fully known"]] : [])]),
          ),
        ],
  );
}
// Whole percents that add up to 100; something is never "0%". The first is rounded as everywhere else, the others share what is left.
function shares(q, [b, ...L]) {
  const left = q ? 100 - pc(b, q) : 0,
    all = L.reduce((r, n) => r + n, 0) || 1,
    x = L.map((n) => (n * left) / all),
    v = x.map(Math.floor),
    most = x.map((n, i) => i).sort((i, j) => x[j] - v[j] - (x[i] - v[i]));
  for (let i = 0, n = left - v.reduce((r, a) => r + a, 0); L.some(Boolean) && i < n; i++) v[most[i]]++;
  return [pc(b, q), ...v].map((n, i) => ([b, ...L][i] && !n ? "<1" : n) + "%");
}
// Are most of these `o` others lookups without an answer? The board counts those since its start, not by the
// hour, so all others of the hours before are taken off: they may have been some of them. The board's own
// lookups are in that number too, but not in the hours, so it can be a little too high.
// 2: all of them. 1: most.
function unanswered(o) {
  let n = S.dns.servfail;
  if (M) {
    if (S.uptimeSec > 7.9 * 86400) return 0; // the hours don't go back that far
    const day = HI.now - 86400;
    for (const [t, q, b, m, s] of HI.hours)
      if (t <= day && t + 3600 > HI.now - S.uptimeSec) n -= q - b - m - s;
  }
  return n >= o ? 2 : n > o / 2 ? 1 : 0;
}
function arcs() {
  const d = S.dns,
    // Since the start: what was sent on and got no answer is in both numbers.
    T = M
      ? M.D
      : {
          q: d.queries,
          b: d.blocked,
          m: d.cacheHits,
          s: Math.max(0, Math.min(d.forwarded, d.queries - d.blocked - d.cacheHits - d.local - d.servfail)),
        },
    o = Math.max(0, T.q - T.b - T.m - T.s),
    all = unanswered(o),
    other = o && (o >= T.q / 100 || !(T.s + T.m)),
    v = [
      ["Blocked", T.b, "var(--a1)", "s-or"],
      ["Sent on", T.s, "var(--a2)", "s-ye"],
      ["From memory", T.m, "url(#ast)", "s-st"],
    ],
    rows = other ? [...v, ["Other", o, "", "s-in"]] : v,
    P = shares(
      T.q,
      rows.map((a) => a[1]),
    ),
    p = pc(T.b, T.q),
    arc = (r, c, share, cls) =>
      s("circle", {
        cx: 100,
        cy: 100,
        r,
        fill: "none",
        stroke: c,
        "stroke-width": 17,
        "stroke-linecap": "round",
        class: cls,
        style: `stroke-dasharray:${Math.max(0.1, 1.5 * Math.PI * r * share).toFixed(1)}px 999px;opacity:${share ? 1 : 0}`,
        transform: "rotate(180 100 100)",
      });
  return card(
    "x4",
    h("div", { class: "hd hdr0" }, h("h2", {}, "Where answers come from")),
    h("div", { class: "big" }, h("span", {}, T.b && !p ? "<1" : num(p), "%")),
    h(
      "p",
      { class: "say aw" },
      !T.b
        ? [B("Nothing blocked"), M ? " in 24 hours." : " so far."]
        : p >= 97
          ? [B("Nearly all"), " was blocked."]
          : [B(frac(p)), M && M.H[5].some(Boolean) ? " blocked in 24 hours." : " blocked so far."],
    ),
    h(
      "div",
      { class: "arc" },
      h(
        "ul",
        {},
        rows.map(([l, , , c], i) =>
          h("li", {}, h("i", { class: "sw " + c }), l, h("b", { class: "tn" }, P[i])),
        ),
      ),
      s(
        "svg",
        { viewBox: "0 0 200 200", "aria-hidden": "true" },
        s(
          "defs",
          {},
          s(
            "pattern",
            {
              id: "ast",
              width: 5,
              height: 5,
              patternUnits: "userSpaceOnUse",
              patternTransform: "rotate(20)",
            },
            s("rect", { width: 2.4, height: 5, fill: "var(--ink)" }),
          ),
        ),
        v.map(([, n, c], i) => [
          arc(88 - i * 24, "var(--track)", 1),
          arc(88 - i * 24, c, T.q ? n / T.q : 0, "arcv"),
        ]),
      ),
    ),
    other
      ? sub(
          all > 1
            ? "Other: lookups that got no answer."
            : all
              ? `Other: mostly lookups that got no answer. The rest are names the blocker answers itself${M ? ", redirects and devices you paused" : " and redirects"}.`
              : `Other: names the blocker answers itself, redirects${M ? ", devices you paused" : ""} and lookups without an answer.`,
        )
      : null,
  );
}
function speed() {
  const T = M.D,
    ms = (t, n) => (n ? t / n : 0),
    n = T.b + T.m + T.s,
    av = ms(T.tb + T.tm + T.ts, n),
    L = [
      ["Blocked", ms(T.tb, T.b), T.b],
      ["From memory", ms(T.tm, T.m), T.m],
      ["Sent on", ms(T.ts, T.s), T.s],
    ].filter((a) => a[2]),
    mx = Math.max(1, ...L.map((a) => a[1])),
    slow = " Names sent on take the longest.";
  return card(
    "x3 c-ye",
    head("Waiting time"),
    n ? big(Math.max(1, Math.round(av)), h("small", {}, "ms on average")) : big("–"),
    say(
      !n
        ? T.q
          ? "Nothing got an answer that could be timed."
          : "Nothing has been asked yet."
        : !T.s
          ? [B("Nothing is sent on"), " right now."]
          : av < 60
            ? [B("Too short to notice."), " Only names sent on take a little longer."]
            : [B(av < 200 ? "Hardly noticeable." : "Longer than usual."), slow],
    ),
    h(
      "ul",
      { class: "spd" },
      L.map(([l, v]) =>
        h(
          "li",
          {},
          h("div", { class: "sb" }, h("span", {}, l), h("span", { class: "tn" }, took(v))),
          h("div", { class: "sbar" }, h("i", { style: `width:max(12px,${Math.round((92 * v) / mx)}%)` })),
        ),
      ),
    ),
  );
}
const took = (v) => (v < 1 ? "under 1 ms" : f(v) + " ms");
function heat() {
  const { H } = M,
    G = H.map((d) =>
      Array.from({ length: 8 }, (_, b) => {
        const x = d.slice(b * 3, b * 3 + 3).filter(Boolean);
        return x.length ? sum(x).b : null;
      }),
    ),
    all = G.flat().filter((x) => x != null),
    mx = Math.max(...all);
  let pd = 6;
  while (!G[pd].includes(mx)) pd--;
  const pb = G[pd].lastIndexOf(mx),
    tm = `${hr(pb * 3)} and ${hr(pb * 3 + 3)}`,
    name = (d, w) => (d === 6 ? "Today" : dayName(6 - d, w)),
    shade = (v) => "h" + (mx ? (v / mx > 0.62 ? 3 : v / mx > 0.34 ? 2 : v / mx > 0.14 ? 1 : 0) : 0);
  return card(
    "x7",
    head("Blocked this week", tb("w", "blocked this week")),
    big(all.reduce((a, b) => a + b, 0)),
    say(
      !mx
        ? "A quiet week. This fills in as soon as something is blocked."
        : pd === 6
          ? [B(`Today between ${tm}`), ` was the busiest, with ${f(mx)} blocked.`]
          : [B(`${name(pd, "long")} ${PART[pb]}`), ` was the busiest: ${f(mx)} blocked between ${tm}.`],
    ),
    fill(),
    st.tbl.w
      ? table(
          ["Day", ...G[0].map((_, b) => h2(b * 3))],
          G.map((r, d) => [name(d, "short"), ...r.map((v) => (v == null ? "" : cx(v)))]),
        )
      : h(
          "div",
          {
            class: "heat tn swap",
            role: "img",
            "aria-label": `Blocked per three hours over seven days. Most: ${f(mx)}.`,
          },
          h("span", { class: "hx" }),
          G[0].map((_, b) => h("span", { class: "hx" }, h2(b * 3))),
          G.map((r, d) => {
            const top = Math.max(...r.filter((x) => x != null));
            return [
              h("span", { class: "lb" }, name(d, "short")),
              r.map((v, b) =>
                h(
                  "span",
                  {
                    style: "--n:" + (b + d),
                    class:
                      v == null
                        ? "hatch"
                        : v && b === r.indexOf(top)
                          ? "pk" + (v === mx ? " top1" : "")
                          : shade(v),
                  },
                  v == null ? "" : cx(v),
                ),
              ),
            ];
          }),
        ),
    mx
      ? h(
          "div",
          { class: "gap" },
          key([
            ["s-pk", "Busiest part of each day"],
            ["s-or", "Many blocked"],
            ["s-in", "Few"],
          ]),
        )
      : null,
  );
}
const pbar = (c, v, m) =>
    h("i", {
      class: c,
      style: v
        ? `transform:translateX(calc(-1*${out(v, m)}))`
        : "transform:translateX(-101%);box-shadow:none",
    }),
  hb = (d, mx) =>
    h(
      "div",
      { class: "hb", "aria-hidden": "true" },
      pbar("s-ye", d.q > d.b ? d.q / mx : 0, 24),
      pbar("s-or", d.b / mx, 12),
    ),
  // What stands for a device in a circle: its kind, or else the last number of its address.
  dic = (d) => {
    const t = d.type || d.foundType;
    return h(
      "span",
      { class: "dic tn", "aria-hidden": "true" },
      kindOf(t) ? ic(t) : d.ip.split(/[.:]/).pop(),
    );
  },
  mineTag = (ip) => (isMe(ip) ? h("span", { class: "sub" }, " this device") : null);
function who() {
  const { list, today } = devices(),
    o = [...list].sort((a, b) => b.q - a.q).filter((d) => d.q),
    T = o.reduce((a, d) => a + d.q, 0);
  if (!o.length) return null;
  const day = today ? sinceWords() : "since the last start";
  return card(
    M || JB || !CF || CF.qlog !== "off" ? "x5" : "all",
    head(day === "today" ? "Who asks most today" : "Who asks most", to("All devices", "devices")),
    big(o.length, h("small", {}, o.length === 1 ? "device" : "devices")),
    say(B(label(o[0].ip)), ` makes ${pc(o[0].q, T)}% of all lookups. Together: ${f(T)} ${day}.`),
    h(
      "ul",
      { class: "rows" },
      o
        .slice(0, wide() ? 6 : 5)
        .map((d) =>
          h(
            "li",
            { "data-id": "w" + d.ip },
            dic(d),
            h(
              "div",
              { class: "rw" },
              h(
                "div",
                { class: "t" },
                h(
                  "span",
                  { class: "brk" },
                  label(d.ip),
                  mineTag(d.ip),
                  d.off ? h("span", { class: "sub" }, ", paused") : null,
                ),
                h("span", { class: "tn" }, num(d.q)),
              ),
              hb(d, o[0].q),
            ),
          ),
        ),
    ),
    fill(),
    h("div", { class: "gap" }, key(cmp)),
  );
}
// Also the first card under Blocking.
function listCard(cls) {
  const b = S.blocklist,
    own = b.source === "uploaded",
    age = HL && HL.blocklist && HL.blocklist.successAgeH,
    tried = when(b.lastAttempt),
    next = S.timeSynced && b.url && b.time && !own ? daily(b.time) : "",
    used = HL && HL.fsUsedPct;
  if (!b.entries)
    return card(
      cls + " c-in",
      head("Your blocklist"),
      big("None"),
      say(
        B("No blocklist is loaded"),
        noStore()
          ? ", because the storage can’t be read."
          : b.downloading
            ? ". One is on its way."
            : next
              ? `. Next try ${next}.`
              : ".",
      ),
    );
  return card(
    cls + " c-in",
    head("Your blocklist"),
    big(b.entries),
    say(
      B((b.entries === 1 ? "name is " : "names are ") + (mute() ? "on it." : "turned away.")),
      own
        ? ` From your own file${b.lastOk && tried ? ", received " + tried : ""}. Daily updates are off.`
        : b.lastOk && tried
          ? ` Updated ${tried}${next ? ", next " + next : ""}.`
          : `${age >= 0 && age != null ? ` Last updated ${span(age * 3600)} ago.` : ""}${next ? ` Next try ${next}.` : ""}`,
      S.timeSynced ? "" : " Updates wait until the clock is set.",
    ),
    fill(),
    used == null
      ? null
      : [
          h("div", { class: "sb stl" }, h("span", {}, "Storage"), h("span", {}, `${used}% used`)),
          h("div", { class: "stb" }, h("i", { style: `width:${used}%` })),
        ],
  );
}
function justBlocked(cls) {
  if (CF && CF.qlog === "off") return null;
  // A bedtime blocks everything: that says nothing about a name.
  const g = JB ? group(JB.filter((r) => r.by !== "closed")).slice(0, wide() ? 6 : 4) : [];
  return card(
    cls,
    head("Just blocked", to("All activity", "activity")),
    g.length
      ? h(
          "ul",
          { class: "list two" },
          g.map((r) => h("li", { "data-id": "j" + r.id }, logRow(r, 1))),
        )
      : JB
        ? none("ok", "Nothing yet", "Blocked names show up here, so you can allow one with a tap.")
        : grey(54, 88, 70),
  );
}
// Seconds until seven in the morning, by the clock of the person who asks.
const tillMorning = () => {
  const at = new Date();
  return ((31 - at.getHours()) % 24 || 24) * 3600 - at.getMinutes() * 60;
};
const pauseBox = () => {
  const set = (sec, x) =>
    work("Pausing", async () => {
      const r = await act("/api/blocking/pause", { s: sec });
      if (r.ok) x();
    });
  return sheet(
    "Pause blocking",
    [
      "Ads come back for ",
      B("every device"),
      ". For one site, allow just that site instead.",
      S.family && S.family.profiles ? " Bedtimes and limits of profiles stay on." : "",
      onBoth("This counts for this blocker only. Devices may use the other one too."),
    ],
    (x) => [
      h(
        "div",
        { class: "g" },
        [
          ["5 minutes", 300],
          ["30 minutes", 1800],
          ["2 hours", 7200],
          ["Until morning", tillMorning()],
        ].map(([l, sec]) =>
          h(
            "button",
            { type: "button", class: "btn two", onclick: set(sec, x) },
            l,
            h("span", { class: "sub" }, "until " + clk(Date.now() + sec * 1000)),
          ),
        ),
      ),
      btn("Until I turn it on", set(0, x), { cls: "wd" }),
      sub("Blocking is then off for every device until you turn it on again (or the blocker restarts)."),
      btn("Keep blocking", x, { cls: "main wd" }),
    ],
    "ps",
  );
};
function home() {
  const w = who();
  if (!M) return [hero(), arcs(), listCard("x3"), w, justBlocked(w ? "x7" : "all")];
  const j = justBlocked(w ? "x8" : "all");
  return [hero(), bars(), arcs(), speed(), heat(), w, listCard(!w ? "x5" : j ? "x4" : "all"), j];
}
