"""What the pages of the dashboard say and send, with the whole script running in Node
(tools/page_harness.js): tables of what goes in and what has to come out. Parts of it and
polling: test_dashboard_script.py. How it is built and served: test_web_pages.py.
"""

import json
import os
import pathlib
import re
import shutil
import subprocess
import unittest

from web_page import SCRIPT, PAGE

ROOT = pathlib.Path(__file__).resolve().parent.parent
HARNESS = pathlib.Path(__file__).with_name("page_harness.js")


def whole_page() -> str:
    """Every script of the page, without the lines at the end that start it."""
    text = "\n".join((PAGE / f"{n}.js").read_text(encoding="utf-8") for n in SCRIPT)
    end = text.index("if (POP) document.body.append(menu);")
    return text[:end].replace("\nfunction post(", "\nfunction realPost(", 1)


# The requests a test sees, and what they get.
ANSWERS = r"""
let SENT = [], reply = () => [200, 'ok'], GET = {};
async function post(path, data, progress) {
  SENT.push([path, data instanceof FormData ? 'file' : data]);
  const [status, text = '', retry = 0] = await reply(path, data, progress);
  return {status, ok: status === 200, text, retry};
}
const GOT = [];
globalThis.fetch = async path => {
  GOT.push(path);
  const p = path.split('?')[0], own = GET[path] || GET[p], r = own ? own(path) : p === '/api/stats' ? aStats() : p === '/api/config' ? aConfig()
    : p === '/api/history' ? aHist([]) : p === '/api/health' ? {issues: [], version: '1.2.0', uptimeS: 90000}
    : p === '/api/log' ? {records: [], reset: 1, newest: 0} : {};
  if (r instanceof Error) throw r;
  if (typeof r === 'number') return {ok: false, status: r, text: async () => 'no', json: async () => ({})};
  return {ok: true, status: 200, json: async () => r, text: async () => JSON.stringify(r)};
};
const at = v => { Object.assign(st, {ph: 'in', v, first: 0}); S = aStats(); S._at = NOW; CF = aConfig(); HI = aHist([]); HL = {issues: []};
  JB = []; SENT = []; reply = () => [200, 'ok']; for (const k in wants(v)) LAST[k] = NOW };
const said = () => text(document.querySelectorAll('.toast'));
const quiet = () => document.querySelectorAll('.toast').forEach(e => e.replaceChildren());
const dialog = () => document.querySelectorAll('dialog[open]').at(-1) || null;
"""


@unittest.skipUnless(shutil.which("node"), "node not installed")
class DashboardLogicTest(unittest.TestCase):
    def run_page(self, code: str, tz: str = "UTC") -> None:
        js = "\n".join(
            [
                HARNESS.read_text(encoding="utf-8"),
                whole_page(),
                ANSWERS,
                # Node ends with 0 when a test waits for something that never comes.
                "process.once('beforeExit', () => { console.error('never ended'); process.exit(3) });",
                "(async () => {" + code + "})().then(() => process.exit(0),",
                "e => { console.error(e); process.exit(1) });",
            ]
        )
        r = subprocess.run(
            ["node", "-"],
            input=js,
            capture_output=True,
            text=True,
            timeout=120,  # only against a hang: a busy computer is slow
            env={"TZ": tz, "LANG": "en_US.UTF-8", "PATH": os.environ.get("PATH", "")},
        )
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])

    def test_the_first_card_says_how_today_compares(self):
        self.run_page(r"""
        // It is 15:30. Yesterday: `per` blocked in every hour, today `n` in all.
        const day = (n, per) => aHist([[0, n * 2, n], ...Array.from({length: 39 - 0}, (_, i) => i + 1)
          .map(i => [i, 100, i > 15 ? per : 0])]);
        const say = (hi, o = {}) => { at('home'); HI = hi; Object.assign(S, o); M = days(HI, zoneMs());
          return text(hero()).replace(/The curve.*/, '') };
        for (const [n, per, words] of [
          [310, 20, /About the same as yesterday at this time/],
          [155, 20, /50% fewer than yesterday at this time/],
          [620, 20, /100% more than yesterday at this time/],
          [40, 1, /16 by this time yesterday/],
          [40, 0, /None by this time yesterday/],
          [0, 0, /Nothing has needed blocking yet today, and none by this time yesterday\./],
          [0, 20, /Nothing has needed blocking yet today\./],
        ]) assert.match(say(day(n, per)), words, `${n} ${per}`);
        assert.doesNotMatch(say(day(40, 1)), /%/);
        assert.doesNotMatch(say(day(0, 0)), /got an answer|or yesterday/);
        assert.match(say(day(0, 0)), /Blocking is on/);
        assert.match(say(aHist([[0, 40, 20], [1, 9, 9]])), /no full day before this one/);
        assert.match(say(day(99, 1), {blocking: false, resumeIn: 600}), /Paused until 3:40.PM.*Turn on/);
        const x = aHist([[0, 200, 199]]);
        for (const [q, b, much] of [[50, 50, 0], [51, 51, 1], [100, 97, 0], [100, 98, 1]])
          assert.equal(/Blocking too much/.test(say(aHist([[0, q, b]]))), !!much, `${b} of ${q}`);
        assert.match(say(x), /Blocking too much.*Nearly every lookup.*Look at your blocked sites/);
        // Without history: since the start, and why.
        for (const [none, words] of [[503, /short of memory/], [404, /keeps no history/], [500, /charts couldn’t be read/]])
          assert.match(say({now: 0, hours: [], none}), words);
        assert.match(say(null), /Counted since the last start, 25 hours ago\./);
        """)

    def test_the_30_days(self):
        self.run_page(r"""
        const d0 = Math.floor(NOW / 864e5), show = (l, o = {}) => { at('home'); HI = aHist([[0, 40, 10], [1, 20, 5]], {days: l, ...o}); M = days(HI, zoneMs()); return bars() };
        const day = (back, q, b = 0, had = 24, of = 24) => [d0 - back, q, b, had, of];
        // Without a finished day there is nothing to choose.
        assert.ok(!button(show([]), '30 days')); assert.ok(!button(show(undefined), '30 days'));
        let c = show([day(1, 500, 100)]); assert.match(text(c), /^Last 24 hours/); assert.equal(button(c, '24 hours').at['aria-pressed'], 'true');
        press(c, '30 days'); assert.equal(st.days, true);
        // Only a day that is no longer shown: no choice either.
        assert.ok(!button(show([day(30, 9)]), '30 days')); assert.ok(button(show([day(29, 9)]), '30 days'));
        // Every number in words; today is in it.
        const all = Array.from({length: 30}, (_, i) => day(30 - i, 100 + i, 10)); c = show(all);
        assert.match(text(c), /^Last 30 days/); assert.equal(button(c, '30 days').at['aria-pressed'], 'true');
        const q = all.slice(1).reduce((s, d) => s + d[1], 60);
        assert.equal(text(c.querySelector('.big')), f(q) + 'lookups');
        assert.match(text(c), /Busiest: [^,]+, with 129 lookups\. 305 were blocked in all\./);
        assert.doesNotMatch(text(c), /a minute|known|Counted since/);
        assert.equal(c.querySelector('.bars')._c.d.L.length, 30);
        assert.match(c.querySelector('.bars').at['aria-label'], /^Lookups per day\. Most: [^,]+, 129, 10 blocked\.$/);
        // A gap and a day known in part look and read unlike a quiet day.
        c = show(all.filter((_, i) => i !== 9).map((d, i) => i === 19 ? [d[0], 3, 1, 13, 24] : i === 21 ? [d[0], 0, 0, 24, 24] : d));
        assert.match(text(c), /2 days are not fully known\./); assert.match(text(c), /Not fully known$/);
        const L = c.querySelector('.bars')._c.d.L; assert.deepEqual(L.map((x, i) => x[2] ? i : 0).filter(Boolean), [8, 19]);
        st.tbl.b = 1; c = bars(); const rows = inside(c, 'tr').map(text); assert.equal(rows.length, 31); assert.match(rows[0], /^DayLookupsBlocked$/);
        assert.match(rows[9], /no data$/); assert.match(rows[20], /, only 13 of 24 hours31$/); assert.match(rows[22], /00$/); assert.match(rows[30], /^Today6015$/); st.tbl.b = 0;
        // A new blocker: the days before it are not called missing in words.
        c = show([day(2, 30, 3, 9), day(1, 50, 5)]); assert.match(text(c), /Busiest: Today, with 60 lookups.*Counted since .*1 day is not fully known\./);
        press(c, '24 hours'); assert.match(text(bars()), /^Last 24 hours/);
        // Just after midnight yesterday comes from its hours.
        st.days = true; c = show([day(2, 9, 1)], {hours: aHist([[0, 1, 0], [20, 40, 4], [21, 30, 3]]).hours}); let L1 = c.querySelector('.bars')._c.d.L; assert.deepEqual([L1[28][1].q, L1[28][1].b, L1[28][2]], [70, 7, false]);
        assert.doesNotMatch(text(c), /not fully known\./);
        // The busiest day can be one that is known in part: its column is hatched all the same.
        c = show([day(2, 900, 90, 22), day(1, 50, 5)]); const e0 = c.querySelector('.bars'); C.days(e0)(e0._c.d); assert.deepEqual(inside(e0, 'i').map(x => x.className).filter(x => /^at/.test(x)), ['at hatch']);
        // The pointer.
        c = show([day(2, 1200, 100, 9), day(1, 50, 5)]); const e = c.querySelector('.bars'); const up = C.days(e); up(e._c.d);
        const at1 = i => { e.onpointermove({clientX: (i + 0.5) * 100 / 30}); return text(e.querySelector('.bub')) };
        assert.match(at1(0), /no data$/); assert.match(at1(27), /1.2k asked in 9 of 24 hours$/); assert.match(at1(28), /50 asked, 5 blocked$/); assert.equal(at1(29), 'Today  60 asked, 15 blocked');
        """)

    def test_shares_are_never_zero_for_something(self):
        self.run_page(r"""
        at('home');
        assert.deepEqual([[1, 1000], [0, 5], [5, 1000], [10, 100]].map(([n, q]) => shares(q, [n, q - n])[0]), ['<1%', '0%', '1%', '10%']);
        HI = aHist([[0, 1000, 2]]); M = days(HI, zoneMs());
        assert.match(text(arcs()), /<1%Less than 1% blocked so far.*Blocked<1%/);
        HI = aHist([[0, 1000, 100]]); M = days(HI, zoneMs());
        assert.match(text(arcs()), /10%One in ten blocked/);
        for (const [n, words] of [[0, 'Less than 1%'], [1, '1%'], [8, '8%'], [9, 'One in ten'], [11, 'One in ten'], [12, '12%'],
          [17, '17%'], [18, 'One in five'], [22, 'One in five'], [25, 'One in four'], [28, '28%'], [33, 'One in three'], [38, '38%'],
          [44, '44%'], [45, 'About half'], [55, 'About half'], [56, '56%']]) assert.equal(frac(n), words);
        """)

    def test_where_answers_come_from_adds_up(self):
        self.run_page(r"""
        const h0 = Math.floor(NOW / 36e5) * 3600, read = () => { const c = arcs(), L = inside(c, 'li').map(l => { const n = text(l.querySelector('b')); return [text(l).slice(0, -n.length), n] }); return {c, L, all: L.reduce((s, [, n]) => s + (n === '<1%' ? 0 : parseInt(n)), 0), why: inside(c, '.sub').map(text).join()} };
        // hours: [hours ago, asked, blocked, from memory, sent on]
        const hours1 = (rows, dns = {}, o = {}) => { at('home'); Object.assign(S, o); S.dns = {...S.dns, ...dns}; HI = aHist([]); HI.hours = rows.map(([ago, q, b, m, s]) => [h0 - ago * 3600, q, b, m, s, 0, 0, 0]); M = days(HI, zoneMs()); return read() };
        const start1 = dns => { at('home'); HI = {now: 0, hours: []}; M = null; S.dns = {...S.dns, ...dns}; return read() };
        // The picture this came from: 25 + 29 + 43 was 97.
        let r = hours1([[0, 1000, 251, 432, 287]]); assert.deepEqual(r.L, [['Blocked', '25%'], ['Sent on', '29%'], ['From memory', '43%'], ['Other', '3%']]);
        assert.equal(r.why, 'Other: names the blocker answers itself, redirects, devices you paused and lookups without an answer.');
        // Whatever the numbers are, the shares add up, "Blocked" is the big number, and each is less than two off.
        let x = 7; const rnd1 = n => (x = (x * 16807) % 2147483647) % n;
        for (let i = 0; i < 3000; i++) {
          const b = rnd1(3) ? rnd1(400) : 0, m = rnd1(4) ? rnd1(900) : 0, s = rnd1(4) ? rnd1(700) : 0, o = rnd1(3) ? rnd1(90) : 0, q = b + m + s + o; if (!q) continue;
          const {c, L, all} = hours1([[0, q, b, m, s]]), say1 = JSON.stringify([[b, s, m, o], L]); assert.equal(all, 100, say1);
          assert.equal(text(c.querySelector('.big')), b && !pc(b, q) ? '<1%' : pc(b, q) + '%', say1); assert.equal(L[0][1], text(c.querySelector('.big')), say1);
          assert.equal(L.length === 4, o >= q / 100 || (!!o && !s && !m), say1);
          for (const [k, n] of [[1, s], [2, m], ...(L[3] ? [[3, o]] : [])]) { const v = L[k][1]; if (v === '<1%') assert.ok(n && (100 * n) / q < 1.01, say1); else { assert.equal(v === '0%', !n, say1); assert.ok(Math.abs(parseInt(v) - (100 * n) / q) < 2, say1) } }
        }
        // Nothing asked: nothing to add up.
        assert.deepEqual(hours1([[0, 0, 0, 0, 0]]).L.map(l => l[1]), ['0%', '0%', '0%']); assert.equal(read().why, '');
        r = hours1([[0, 1000, 200, 400, 393]]); assert.equal(r.L.length, 3); assert.equal(r.all, 100); assert.equal(r.why, '');
        // Mostly without an answer: only said if the numbers prove it. The board counts them since its start, not by the hour.
        const mostly = /^Other: mostly lookups that got no answer\. The rest are names the blocker answers itself, redirects and devices you paused\.$/, out1 = [2, 500, 50, 50, 100];
        for (const [rows, servfail, uptimeSec, yes] of [
          [[out1], 299, 90000, 1], [[out1], 150, 90000, 0], [[out1], 151, 90000, 1], [[out1], 0, 90000, 0],
          // The day before had others too. They may have been the ones without an answer.
          [[[30, 900, 100, 300, 300], out1], 290, 4 * 86400, 0], [[[30, 900, 100, 300, 300], out1], 351, 4 * 86400, 1], [[[30, 900, 100, 300, 300], out1], 290, 5 * 3600, 1],
          // Older than what the charts know.
          [[out1], 290, 8 * 86400, 0],
        ]) assert.equal(mostly.test(hours1(rows, {servfail}, {uptimeSec}).why), !!yes, JSON.stringify([rows, servfail, uptimeSec]));
        // All of them: no rest to name.
        for (const n of [300, 420]) assert.equal(hours1([out1], {servfail: n}, {uptimeSec: 90000}).why, 'Other: lookups that got no answer.');
        // Without hours, since the start. A lookup that was sent on and got no answer is in both of the board's numbers; a paused device's is a blocked one.
        r = start1({queries: 1000, blocked: 100, cacheHits: 300, forwarded: 560, local: 40, servfail: 400}); assert.deepEqual(r.L, [['Blocked', '10%'], ['Sent on', '16%'], ['From memory', '30%'], ['Other', '44%']]); assert.equal(r.why, 'Other: mostly lookups that got no answer. The rest are names the blocker answers itself and redirects.');
        r = start1({queries: 1000, blocked: 100, cacheHits: 300, forwarded: 560, local: 40, servfail: 0}); assert.deepEqual(r.L.at(-1), ['Other', '4%']); assert.equal(r.why, 'Other: names the blocker answers itself, redirects and lookups without an answer.');
        r = start1({queries: 100, blocked: 50, cacheHits: 60, forwarded: 9, local: 5, servfail: 9}); assert.equal(r.L.length, 3); assert.equal(r.L[1][1], '0%');
        // Everything failed: the waiting time doesn't say that nothing was asked.
        hours1([[0, 50, 0, 0, 0]]); assert.match(text(speed()), /Nothing got an answer that could be timed\./); hours1([[0, 0, 0, 0, 0]]); assert.match(text(speed()), /Nothing has been asked yet\./);
        """)

    def test_the_chart_waits_for_enough_hours(self):
        self.run_page(r"""
        const chart = h => { at('home'); HI = aHist(h); M = days(HI, zoneMs()); return hero() };
        assert.match(text(chart([[0, 5, 1], [1, 5, 2], [2, 5, 1]])), /2 blocked.*1 blocked.*starts here after three full hours/);
        assert.equal(inside(chart([[0, 5, 1], [1, 5, 1]]), '.ln').length, 0);
        assert.equal(inside(chart([[0, 5, 1], [1, 5, 1], [2, 5, 1], [3, 5, 1]]), '.ln').length, 1);
        assert.equal(inside(chart([[0, 5, 1], [20, 5, 1]]), '.ln').length, 1);  // yesterday has a line
        """)

    def test_pausing_lasts_as_long_as_the_button_says(self):
        self.run_page(r"""
        for (const [words, seconds] of [['5 minutes', 300], ['30 minutes', 1800], ['2 hours', 7200],
          ['Until morning', 15.5 * 3600], ['Until I turn it on', 0]]) {
          at('home'); pauseBox();
          const d = dialog();
          await press(d, words); await flush();
          assert.deepEqual(SENT, [['/api/blocking/pause', {s: seconds}]], words);
          assert.ok(!dialog());
        }
        at('home'); pauseBox(); press(dialog(), 'Keep blocking'); assert.deepEqual(SENT, []); assert.ok(!dialog());
        // Refused: it stays open and says why.
        pauseBox(); reply = () => [500, 'no']; await press(dialog(), '5 minutes'); await flush();
        assert.ok(dialog()); assert.match(said(), /No\./); dialog().close();
        at('home'); await press(resume()); await flush(); assert.deepEqual(SENT, [['/api/blocking/resume', undefined]]);
        """)

    def test_the_reason_panel_sends_what_its_buttons_say(self):
        self.run_page(r"""
        const n = 'a.ads.example', ip = '192.168.1.20', add = '/api/rules/add', del = '/api/rules/remove';
        const one = async (y, words, sent, undo) => {
          at('activity'); GET['/api/why'] = () => y;
          const w = {id: 'x', r: {n, ip, o: 'b', t: NOW, ms: 1, x: 1}, data: y}; WY = w;
          await press(whyActs(w), words); await flush();
          assert.deepEqual(SENT, sent, words);
          if (!undo) return;
          SENT = []; await press(whyActs(w), 'Undo'); await flush();
          assert.deepEqual(SENT, undo, 'undo ' + words); assert.equal(w.did, '');
        };
        await one({by: 'blocklist', outcome: 'blocked'}, 'Allow for 1 hour', [[add, {list: 'allow', d: n, s: 3600, client: ip}]], [[del, {list: 'allow', d: n}]]);
        await one({by: 'blocklist', outcome: 'blocked'}, 'Always allow', [[add, {list: 'allow', d: n, client: ip}]], [[del, {list: 'allow', d: n}]]);
        await one({by: 'none', outcome: 'forwarded'}, 'Block this name', [[add, {list: 'block', d: n}]], [[del, {list: 'block', d: n}]]);
        await one({by: 'block', rule: 'ads.example', outcome: 'blocked'}, 'Stop blocking ads.example', [[del, {list: 'block', d: 'ads.example'}]], [[add, {list: 'block', d: 'ads.example'}]]);
        await one({by: 'allow', rule: n, outcome: 'forwarded'}, 'Stop allowing it', [[del, {list: 'allow', d: n}]], [[add, {list: 'allow', d: n}]]);
        await one({by: 'allow_until', rule: n, secondsLeft: 900, outcome: 'forwarded'}, 'Stop allowing it', [[del, {list: 'allow', d: n}]], [[add, {list: 'allow', d: n, s: 900}]]);
        await one({by: 'paused', outcome: 'forwarded'}, 'Turn blocking on', [['/api/blocking/resume', undefined]]);
        reply = () => [200, 'unbanned'];
        at('activity'); reply = () => [200, 'unbanned']; const w = {id: 'x', r: {n, ip, o: 'p'}, data: {by: 'ban', outcome: 'banned'}};
        GET['/api/why'] = () => ({by: 'ban', outcome: 'banned'}); await press(whyActs(w), 'Resume ' + ip); assert.deepEqual(SENT, [['/api/clients/ban', {ip}]]);
        // The blocker says that something else still decides.
        at('activity'); reply = () => [200, `rule set, but the DNS rewrite x still answers ${n}`]; quiet();
        const v = {id: 'x', r: {n, ip, o: 'b'}, data: {by: 'blocklist', outcome: 'blocked'}};
        await press(whyActs(v), 'Always allow'); await flush(); assert.match(said(), /the redirect x still answers/);
        """)

    def test_allowing_a_site_says_what_the_blocker_said(self):
        self.run_page(r"""
        const site1 = async (list, answer, name = 'shop.example') => {
          at('blocking'); app = document.querySelector('#app'); app.replaceChildren(); draw();
          const F = document.querySelector('form'); F.elements.nr.value = name;
          reply = () => [200, answer];
          await F.onsubmit({preventDefault() {}, currentTarget: F, submitter: inside(F, 'button').find(b => b.at.value === list)});
          return text(inside(F, '.msg'));
        };
        for (const [answer, words] of [
          ['shop.example is always allowed', /^shop.example is allowed now/], ['shop.example is not blocked', /^shop.example is allowed now/],
          ['shop.example is still blocked (example)', /^Shop.example is still blocked \(example\)\.$/],
          ['rule set, but the DNS rewrite shop.example still answers shop.example', /^Rule set, but the redirect/],
          ['blocking is paused for every name; without the pause: shop.example is always allowed', /^Blocking is paused/],
          ["shop.example is allowed for 1 h; the clock isn't set yet, so a restart ends it", /clock isn't set/],
          ['shop.example is always allowed; your own block rule example was off after a failed start, and this goes over it', /^Shop\.example is always allowed; your own block rule example was off after a failed start, and this goes over it\.$/],
          ["shop.example is always allowed; some of your own block rules can't be read, and this may go over one of them", /; some of your own block rules can't be read, and this may go over one of them\.$/],
        ]) assert.match(await site1('allow', answer), words, answer);
        // The same from Activity.
        at('activity'); quiet(); reply = () => [200, 'a.example is always allowed; your own block rule example was off after a failed start, and this goes over it'];
        const box1 = h('div', {}, [whyActs({id: 'x', r: {n: 'a.example', ip: '192.168.1.12', o: 'b', t: NOW}, data: {by: 'blocklist', outcome: 'blocked'}})].flat().filter(Boolean)); GET['/api/why'] = () => ({by: 'allow', rule: 'a.example', outcome: 'forwarded'});
        await press(box1, 'Always allow'); await flush(); assert.equal(SENT.length, 1); assert.match(document.querySelector('.tst span').textContent, /your own block rule example was off after a failed start, and this goes over it\.$/);
        GET['/api/why'] = () => ({by: 'block', rule: 'shop.example', outcome: 'blocked'});
        assert.match(await site1('block', 'ok'), /^shop.example is blocked now/);
        // Something stronger decides: the site above it is allowed, or blocking is off.
        GET['/api/why'] = () => ({by: 'allow', rule: 'shop.example', outcome: 'forwarded'});
        assert.match(await site1('block', 'ok', 'ads.shop.example'), /^ads.shop.example is added, but not blocked now. You always allow shop.example, which covers every name under it.$/);
        GET['/api/why'] = () => ({by: 'paused', rule: '', outcome: 'forwarded'});
        assert.match(await site1('block', 'ok'), /not blocked now. Blocking is off right now/);
        GET['/api/why'] = () => 503; assert.match(await site1('block', 'ok'), /^shop.example is added\.$/);
        assert.equal(odd({text: 'shop.example is allowed for 1 h'}), '');
        """)

    def test_patterns_mean_the_same_as_on_the_blocker(self):
        # The tables of the native test, so that both sides answer the same questions.
        c = (ROOT / "test/test_patterns/test_main.cpp").read_text(encoding="utf-8")
        names = re.findall(r'^ +\{"([^"\\]*)", "([^"]*)"\},', c, re.M)
        fit = re.findall(r'^ +\{"([^"]*)", "([^"]*)", (true|false)\},', c, re.M)
        self.assertGreater(len(names), 25)
        self.assertGreater(len(fit), 25)
        # A path is cut off here, as of every pasted address.
        names = [
            (a, "ads*.com" if a == "ads*.com/x" else "" if b == "-" else b)
            for a, b in names
        ]
        demo = (ROOT / "installer/demo/api.js").read_text(encoding="utf-8")
        demo_fits = re.search(
            r"const fits = (\(p, name\) => \{.*?\n  \});\n", demo, re.S
        ).group(1)
        self.run_page(
            f"const names = {json.dumps(names)}, fit = {json.dumps(fit)}, demo = {demo_fits};"
            r"""
        for (const [typed, want] of names) assert.equal(site(typed) || starred(typed), want, typed);
        for (const [p, n, yes] of fit) for (const ask of [starFits, demo]) assert.equal(ask(p, n), yes === 'true', p + ' ' + n);
        """
        )

    def test_a_pattern_is_shown_before_it_is_saved(self):
        self.run_page(r"""
        const rec = (...n) => n.map((name, i) => ({name, seq: 99 - i, ageMs: i, client: '', outcome: 'cached', qtype: 1, ms: 1}));
        const shops = Array.from({length: 30}, (_, i) => `shop${i}.example`);
        const some = (names, o = {}) => ({level: 'full', available: true, newest: 99, reset: 1, more: false, records: rec(...names), ...o});
        const open = async (typed, list, found, all = shops) => {
          at('blocking'); app = document.querySelector('#app'); app.replaceChildren(); draw();
          const asked = []; GET['/api/log'] = p => { asked.push(p); return p.includes('q=') ? typeof found === 'function' ? found(p) : found : typeof found === 'number' ? found : found.level === 'off' ? found : some(all) };
          const F = document.querySelector('form'); F.elements.nr.value = typed;
          await F.onsubmit({preventDefault() {}, currentTarget: F, submitter: inside(F, 'button').find(b => b.at.value === list)});
          return [dialog(), F, asked];
        };
        let [D, F, asked] = await open(' ADS*.Example.com', 'block', some(['ads1.example.com', 'x.ads2.example.com', 'ads1.example.com', 'bads.example.com']));
        assert.deepEqual(SENT, []);  // nothing is saved yet
        assert.match(asked[1], /q=.example.com/);
        assert.match(text(D), /^Block everything that fits ads\*\.example\.com\?Fits 2 names that your devices asked for: ads1\.example\.com, x\.ads2\.example\.com\. What you allow stays allowed\./);
        await press(D, 'Block'); await flush();
        assert.deepEqual(SENT, [['/api/rules/add', {list: 'block', d: 'ads*.example.com'}]]);
        assert.match(text(inside(F, '.msg')), /^ads\*\.example\.com is added\.$/);
        D.remove();
        // Too much: said, and the way out is the filled button.
        [D] = await open('*.example', 'block', some(shops, {more: true}));
        assert.match(text(D), /Fits at least 30 names .* and 25 more\. That is a lot: 30 of the latest 30 names, so sites may stop working\./);
        assert.match(button(D, 'Cancel').at.class, /main/); assert.doesNotMatch(button(D, 'Block').at.class || '', /main/); D.remove();
        [D] = await open('*ads*', 'allow', some([]));
        assert.match(text(D), /None of the lookups remembered here fits it\. Such a short part is in many names, so ads and trackers may come back\./); D.remove();
        // Nothing to look at.
        [D] = await open('ads*', 'block', some([], {level: 'off'})); assert.match(text(D), /Lookups aren’t remembered here/); D.remove();
        [D] = await open('ads*', 'block', 503); assert.match(text(D), /can’t be read now/); D.remove();
        // No pattern.
        [D, F] = await open('*', 'block', 503); assert.equal(dialog(), null); assert.match(text(inside(F, '.msg')), /at least two letters or digits/);
        assert.deepEqual(SENT, []);
        // One that fits comes after hundreds that only have a piece of it. The piece isn't ".com".
        [D, F, asked] = await open('ads*.com', 'block', p => p.includes('before=') ? some(['ads1.foo.com']) : some(['loads.net'], {more: true}));
        assert.match(asked[1], /q=ads$/); assert.match(asked[2], /before=99/); assert.equal(asked.length, 3);
        assert.match(text(D), /Fits 1 name that your devices asked for: ads1\.foo\.com\./); D.remove();
        [D, F, asked] = await open('ads*.com', 'block', some(['loads.net'], {more: true}));
        assert.match(text(D), /None of the latest lookups fits it/); assert.equal(asked.length, 9); D.remove();
        // Nothing known, and a short part: a warning all the same.
        for (const p of ['*.com', '*e*a*', '*.info']) { [D] = await open(p, 'block', some([], {level: 'off'})); assert.match(text(D), /short part is in many names/); D.remove() }
        // A later page fails: what was found before still counts.
        [D] = await open('ads*.com', 'block', p => p.includes('before=') ? 503 : some(['ads1.foo.com'], {more: true}));
        assert.match(text(D), /Fits at least 1 name that your devices asked for: ads1\.foo\.com\./); D.remove();
        // There already: said at the field, without a question.
        at('blocking'); app.replaceChildren(); S.rules = {block: ['ads*'], allow: [], allowUntil: []}; draw();
        F = document.querySelector('form'); F.elements.nr.value = 'ads*'; await addSite(F, 'block');
        assert.equal(dialog(), null); assert.match(text(inside(F, '.msg')), /ads\* is already blocked/); assert.deepEqual(SENT, []);
        // On another page by the time of the answer: no question there.
        GET['/api/log'] = () => { st.v = 'home'; return some([]) }; F.elements.nr.value = 'pix*'; await addSite(F, 'block');
        assert.equal(dialog(), null); assert.deepEqual(SENT, []);
        for (const [v, want] of [['*.example.123', ''], ['*..b*x', ''], ['ads..*', ''], ['ads*.com:443', 'ads*.com']]) assert.equal(site(v) || starred(v), want, v);
        """)

    def test_the_reason_names_a_pattern(self):
        self.run_page(r"""
        at('activity'); const say = (by, rule) => text(h('p', {}, because({data: {by, rule, outcome: 'blocked'}, r: {n: 'ads1.example.com', o: 'b'}})));
        assert.equal(say('block', 'ads*'), 'You block ads*, and this name fits.');
        assert.equal(say('allow', '*ads1*'), 'You always allow *ads1*, and this name fits.');
        assert.equal(say('block', 'example.com'), 'You block example.com, which covers every name under it.');
        """)

    def test_block_and_allow_clicked_together_send_one(self):
        self.run_page(r"""
        at('blocking'); draw();
        const F = document.querySelector('form'); F.elements.nr.value = 'shop.example';
        const go = list => F.onsubmit({preventDefault() {}, currentTarget: F, submitter: inside(F, 'button').find(b => b.at.value === list)});
        await Promise.all([go('block'), go('allow')]);
        assert.deepEqual(SENT, [['/api/rules/add', {list: 'block', d: 'shop.example'}]]);
        // Any form: the second click while the first is on its way does nothing.
        let runs = 0, end; const G1 = form(() => { runs++; return new Promise(r => end = r) });
        const e = {preventDefault() {}, currentTarget: G1, submitter: null}; const first = G1.onsubmit(e); G1.onsubmit(e);
        assert.equal(runs, 1); end(); await first; G1.onsubmit(e); assert.equal(runs, 2);
        // And any button.
        let jobs = 0; const b = h('button', {}, 'x'), slow = busy(b, '', () => { jobs++; return flush(3) });
        busy(b, '', () => jobs++); await slow; assert.equal(jobs, 1);
        """)

    def test_a_new_site_replaces_the_opposite_rule(self):
        self.run_page(r"""
        const n = 'shop.example';
        for (const [list, rules, gone] of [
          ['block', {allow: [n]}, 'allow'], ['allow', {block: [n]}, 'block'], ['block', {allowUntil: [{d: n, s: 60}]}, 'allow'],
          ['block', {allow: ['x.example']}, ''], ['allow', {allowUntil: [{d: n, s: 60}]}, '']]) {
          at('blocking'); draw(); S.rules = {block: [], allow: [], allowUntil: [], ...rules}; const R = S.rules; GET['/api/stats'] = () => aStats({rules: R});
          const F = document.querySelector('form'); F.elements.nr.value = n; await addSite(F, list);
          assert.deepEqual(SENT, [['/api/rules/add', {list, d: n}], ...(gone ? [['/api/rules/remove', {list: gone, d: n}]] : [])], list + gone);
        }
        """)

    def test_changing_a_redirect_removes_the_old_one(self):
        self.run_page(r"""
        const was = {d: 'nas.home', t: '192.168.1.2', k: 'ipv4'}, add = '/api/rewrites/add', del = '/api/rewrites/remove';
        for (const [d, t, answer, gone] of [['nas.home', '192.168.1.3', 200, 1], ['box.home', '192.168.1.2', 200, 1], ['nas.home', '192.168.1.2', 200, 0], ['box.home', 'x', 400, 0]]) {
          at('blocking'); S.rewrites.items = [was]; redirect(was, 'e'); const D = dialog(), F = inside(D, 'form')[0];
          F.elements.rd.value = d; F.elements.rt.value = t; reply = p => [p === add ? answer : 200, 'ok'];
          await F.onsubmit({preventDefault() {}, currentTarget: F, submitter: button(D, 'Save')});
          assert.deepEqual(SENT, [[add, {d, t, m: 0}], ...(gone ? [[del, {d: was.d, t: was.t}]] : [])], d + t);
          D.close(); D.remove();
        }
        """)

    def test_removing_a_row_keeps_the_focus_nearby(self):
        self.run_page(r"""
        const rules = {block: ['a.example', 'b.example'], allow: [], allowUntil: []};
        GET['/api/stats'] = () => aStats({rules: {...rules, block: [...rules.block]}});
        at('blocking'); S = aStats({rules: {...rules, block: [...rules.block]}}); S._at = NOW; draw();
        reply = (p, d) => { rules.block = rules.block.filter(x => x !== d.d); return [200, 'ok'] };
        for (const [n, next] of [['a.example', 'xblockb.example'], ['b.example', 'nr']]) {
          const b = document.querySelector(`[aria-label="Remove ${n}"]`); b.focus();
          const gone = press(b); document.activeElement = document.body; await gone;  // a browser drops the focus with the row
          assert.equal(document.activeElement.dataset.k, next);
        }
        """)

    def test_pausing_a_device(self):
        self.run_page(r"""
        const ip = '192.168.1.20', me1 = '192.168.1.31';
        // The blocker only toggles: a wrong direction is turned back.
        for (const [on, answers, sent] of [[true, ['banned'], 1], [false, ['unbanned'], 1], [true, ['unbanned', 'banned'], 2], [false, ['banned', 'unbanned'], 2]]) {
          at('devices'); reply = () => [200, answers.shift()]; quiet(); await pauseDevice({ip, mac: ''}, on); assert.equal(SENT.length, sent, on + '');
          // A pause of somebody else isn't this page's to undo.
          assert.equal(said(), !on ? '' : '192.168.1.20 has no internet now.' + (sent === 1 ? 'Undo' : ''));
        }
        // It is offline at once, so that is said, with the way back. Going back needs no words.
        const off = {ip, mac: '', blocked: 0, allowed: 0, name: 'Dana’s phone', type: '', key: 'ip'};
        at('devices'); quiet(); S.clients = [off]; GET['/api/stats'] = () => aStats({clients: [off]}); reply = () => [200, 'banned']; await pauseDevice({ip, mac: ''}, true);
        assert.match(said(), /Dana’s phone has no internet now\./); reply = () => [200, 'unbanned'];
        // It can slide in under a finger, so it does nothing at first. A hint doesn't push it away.
        const undo1 = () => inside(document.querySelectorAll('.tst'), 'button').find(b => text(b) === 'Undo'); undo1().onclick(); await flush(); assert.equal(SENT.length, 1); assert.ok(undo1());
        toast('A hint.', null, 0, 1); assert.ok(undo1()); assert.match(said(), /A hint/); await press(undo1()); await flush();
        assert.deepEqual(SENT, [['/api/clients/ban', {ip}], ['/api/clients/ban', {ip}]]); quiet(); await pauseDevice({ip, mac: ''}, false); assert.equal(said(), '');
        for (const a of [() => [503, 'busy'], () => [507, 'not saved']]) { quiet(); reply = a; await pauseDevice({ip, mac: ''}, true); assert.doesNotMatch(said(), /no internet now/) }
        quiet(); delete GET['/api/stats'];
        const click = d => { const b = h('button', {}, 'x'); return askPause(d)({currentTarget: b}) };
        at('devices'); reply = () => [200, 'banned']; await click({ip, mac: '', off: false}); assert.equal(SENT.length, 1); assert.ok(!dialog());
        at('devices'); click({ip: me1, mac: '', off: false});
        assert.deepEqual(SENT, []); assert.match(text(dialog()), /Pause your own device/);
        reply = () => [200, 'banned']; await press(dialog(), 'Pause it'); await flush();
        assert.deepEqual(SENT, [['/api/clients/ban', {ip: me1}]]);
        at('devices'); reply = () => [200, 'unbanned']; await click({ip: me1, mac: '', off: true}); assert.equal(SENT.length, 1);
        """)

    def test_devices_that_have_no_address_now(self):
        self.run_page(r"""
        const mac = 'aa:bb:cc:dd:ee:0f', base = {blocked: 0, allowed: 0, name: '', type: '', key: 'mac'};
        at('devices'); S.clients = [{...base, ip: '192.168.1.20', mac: 'aa:bb:cc:dd:ee:01', allowed: 5, seen: true, banned: false},
          {...base, ip: '', mac, seen: false, banned: true}, {...base, ip: '', mac: 'aa:bb:cc:dd:ee:10', seen: false, banned: true},
          {...base, ip: '', mac: 'aa:bb:cc:dd:ee:11', name: 'Only a name', seen: false, banned: false}];
        // They stay in the list, or nobody could resume them or take their name away.
        const p = devicesPage(); assert.equal(inside(p, '.dv').length, 4); assert.match(text(p), /4 devices, 2 without internet/);
        assert.deepEqual(inside(p, '.dic').map(text), ['11', '20', '0f', '10']);
        assert.match(text(inside(p, '.dv')[0]), /Only a name.*Not seen since the last start/);
        reply = () => [200, 'unbanned']; await press(p, 'Resume the internet of ' + mac); assert.deepEqual(SENT, [['/api/clients/ban', {mac}]]);
        // By hardware address where the blocker knows it: the address may have gone to another device since.
        at('devices'); S.clients = [{...base, ip: '192.168.1.20', mac, seen: true, banned: false}]; reply = () => [200, 'banned'];
        await pauseDevice({ip: '192.168.1.20', mac}, true); assert.deepEqual(SENT, [['/api/clients/ban', {mac}]]);
        at('devices'); S.clients = [{...base, key: 'ip', ip: '192.168.1.20', mac, seen: true, banned: false}]; const now = S.clients; GET['/api/stats'] = () => aStats({clients: now}); reply = () => [200, 'banned'];
        await pauseDevice({ip: '192.168.1.20', mac}, true); assert.deepEqual(SENT, [['/api/clients/ban', {ip: '192.168.1.20'}]]);
        // That address went to another device a moment ago, or nobody knows: nothing is sent.
        for (const [answer, words] of [[() => aStats({clients: [{...now[0], mac: 'aa:bb:cc:dd:ee:0e'}]}), /Another device may have this address now/], [() => new TypeError('x'), /didn’t answer/]]) {
          at('devices'); quiet(); S.clients = now; GET['/api/stats'] = answer; await pauseDevice({ip: '192.168.1.20', mac}, true); assert.deepEqual(SENT, []); assert.match(said(), words);
        }
        // Its activity can't be asked for without an address.
        S.clients = [{...base, ip: '', mac, seen: false, banned: true}]; st.dopen = mac; assert.doesNotMatch(text(devicesPage()), /What it asked for/);
        assert.ok(isNew());
        """)

    def test_a_row_only_acts_on_the_device_it_shows(self):
        self.run_page(r"""
        // Numbers and devices are two answers; the address went from :0b to :0a between them.
        const ip = '192.168.1.20', a = 'aa:bb:cc:dd:ee:0a', b = 'aa:bb:cc:dd:ee:0b', c = {ip, mac: a, blocked: 0, allowed: 1, banned: false, seen: true, key: 'mac', name: '', type: ''};
        const hist = (mac, you) => aHist([], {you, today: {since: 1, names: true, devicesOn: true, top: [], devices: [{ip, mac, n: 3, b: 1}]}});
        for (const you of ['192.168.1.99', ip]) {
          at('devices'); quiet(); S.clients = [c]; HI = hist(b, you); GET['/api/stats'] = () => aStats({clients: [{...c, mac: a}]}); GET['/api/history'] = () => hist(a, you);
          st.dopen = ip; assert.match(text(devicesPage()), new RegExp(b)); await press(devicesPage(), 'Pause the internet of ' + ip);
          if (dialog()) await press(dialog(), 'Pause it'); await flush();
          assert.deepEqual(SENT, [], you); assert.match(said(), /Nothing was changed/); assert.match(text(devicesPage()), new RegExp(a));
          // Read again, both agree.
          reply = () => [200, 'banned']; await press(devicesPage(), 'Pause the internet of ' + ip); if (dialog()) await press(dialog(), 'Pause it'); await flush();
          assert.deepEqual(SENT, [['/api/clients/ban', {mac: a}]]);
        }
        """)

    def test_devices_without_an_address_in_todays_numbers(self):
        self.run_page(r"""
        const [m1, m2] = ['aa:bb:cc:dd:ee:01', 'aa:bb:cc:dd:ee:02'], c = {ip: '', mac: m1, blocked: 0, allowed: 9, banned: false, seen: true, key: 'mac', name: '', type: ''};
        const rows = (clients, ds) => { at('devices'); S.clients = clients; HI.today.devices = ds; return devicesPage() }, counts = p => inside(p, '.dv').map(x => text(inside(x, '.nm')));
        // One row each, with the numbers of today, closed, and paused by hardware address.
        for (const zero of ['', '00:00:00:00:00:00']) {
          let p = rows([c, {...c, mac: m2}, {...c, mac: zero}], [{ip: '', mac: m1, n: 30, b: 3}, {ip: '', mac: m2, n: 20, b: 2}, {ip: '', mac: zero, n: 10, b: 1}]);
          assert.deepEqual(counts(p), [m1 + '30 lookups, 3 blocked', m2 + '20 lookups, 2 blocked']); assert.equal(inside(p, '[aria-expanded=true]').length, 0);
          reply = () => [200, 'banned']; await press(p, 'Pause the internet of ' + m2); assert.deepEqual(SENT, [['/api/clients/ban', {mac: m2}]]);
        }
        // Two entries of one device count together.
        assert.deepEqual(counts(rows([c], [{ip: '', mac: m1, n: 30, b: 3}, {ip: '', mac: m1, n: 5, b: 1}])), [m1 + '35 lookups, 4 blocked']);
        // Also when only the numbers know it.
        assert.deepEqual(counts(rows([], [{ip: '', mac: m1, n: 30, b: 3}])), [m1 + '30 lookups, 3 blocked']);
        """)

    def test_resuming_from_a_lookup_means_the_device_it_names(self):
        self.run_page(r"""
        const ip = '192.168.1.20', A = 'aa:bb:cc:dd:ee:0a', B2 = 'aa:bb:cc:dd:ee:0b', c = {ip, mac: A, blocked: 0, allowed: 9, banned: true, seen: true, key: 'mac', name: 'Anna', type: ''};
        const resume = async (now, by) => {
          at('activity'); quiet(); S.clients = [c]; const w = WY = {id: 'a', r: {n: 'x.example', ip, o: 'b', t: NOW}, data: {outcome: 'banned', by: 'ban'}};
          GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({clients: now}); GET['/api/why'] = () => ({name: 'x.example', outcome: by === 'ban' ? 'banned' : 'allowed', by});
          reply = () => [200, 'unbanned']; const p = whyActs(w); await press(p, 'Resume Anna'); return SENT.map(x => x[1]);
        };
        assert.deepEqual(await resume([c], 'ban'), [{mac: A}]);
        // The address belongs to someone else now, who is paused too, and so is Anna's device elsewhere: neither is touched.
        const other = {...c, mac: B2, name: 'Ben'};
        for (const now of [[other], [other, {...c, ip: '192.168.1.21'}]]) { assert.deepEqual(await resume(now, 'ban'), []); assert.match(said(), /Another device may have this address now/) }
        // Resumed elsewhere meanwhile.
        assert.deepEqual(await resume([{...c, banned: false}], 'none'), []);
        """)

    def test_pausing_your_own_device_asks_at_its_other_address_too(self):
        self.run_page(r"""
        const mac = 'aa:bb:cc:dd:ee:01', c = {mac, blocked: 0, allowed: 9, banned: false, seen: true, key: 'mac', name: '', type: ''};
        for (const [m, asks] of [[mac, true], ['aa:bb:cc:dd:ee:02', false], ['', false]]) {
          at('devices'); HI.you = '192.168.1.31'; S.clients = [{...c, ip: HI.you, mac: m && mac}, {...c, ip: '192.168.1.20', mac: m}]; if (dialog()) dialog().close();
          reply = () => [200, 'banned']; await askPause({ip: '192.168.1.20', mac: m, off: false})({currentTarget: h('button', {}, 'x')}); assert.equal(!!dialog(), asks, m); assert.equal(SENT.length, asks ? 0 : 1);
        }
        """)

    def test_a_pause_for_a_shared_hardware_address(self):
        self.run_page(r"""
        const ip = '192.168.1.20', mac = 'aa:bb:cc:dd:ee:01', c = {ip, mac, blocked: 0, allowed: 9, banned: false, seen: true, key: 'mac', name: '', type: ''};
        const shared = 'several devices share this hardware address (a repeater?): use the IP address';
        const set = o => { quiet(); at('devices'); S.clients = [c]; GET['/api/stats'] = () => aStats({clients: [{...c, key: 'ip', ...o}]}); reply = (p, x) => x.mac ? [400, shared] : [200, p.endsWith('ban') ? 'banned' : 'ok'] };
        // Found out since the page asked last: once more, by address.
        set(); await pauseDevice({ip, mac}, true); assert.deepEqual(SENT.map(x => x[1]), [{mac}, {ip}]); assert.match(said(), /^192\.168\.1\.20 has no internet now\.Undo$/);
        // Meanwhile somebody else has that address: not that one.
        set({mac: 'aa:bb:cc:dd:ee:09'}); await pauseDevice({ip, mac}, true); assert.deepEqual(SENT.map(x => x[1]), [{mac}]); assert.match(said(), /Nothing was changed/);
        // Without an address it can't be told from the others.
        set(); S.clients = [{...c, ip: ''}]; GET['/api/stats'] = () => aStats({clients: [{...c, ip: ''}]}); await pauseDevice({ip: mac, mac}, true); assert.match(said(), /can’t be told apart/); assert.equal(SENT.length, 1);
        """)

    def test_an_unknown_hardware_address_is_not_shown(self):
        self.run_page(r"""
        const ip = '192.168.1.20', mac = '00:00:00:00:00:00';
        at('devices'); S.clients = [{ip, mac, blocked: 0, allowed: 1, banned: false, seen: true, key: 'ip', name: '', type: ''}]; st.dopen = ip;
        for (const m of ['', mac]) { HI.today.devices = [{ip, mac: m, n: 3, b: 1}]; assert.doesNotMatch(text(devicesPage()), /00:00/) }
        reply = () => [200, 'banned']; await press(devicesPage(), 'Pause the internet of ' + ip); assert.deepEqual(SENT, [['/api/clients/ban', {ip}]]);
        """)

    def test_names_stand_for_devices_everywhere(self):
        self.run_page(r"""
        const c = {ip: '192.168.1.20', mac: 'aa:bb:cc:dd:ee:01', blocked: 9, allowed: 91, banned: false, seen: true, key: 'mac', name: '<b>Dana</b>', type: 'phone'};
        const other = {...c, ip: '192.168.1.100', mac: 'a8:bb:cc:dd:ee:02', name: '', type: ''}, third = {...other, ip: '192.168.1.31'};
        const set = v => { at(v); S.clients = [other, third, {...c, allowed: 191}] };
        set('devices'); let p = devicesPage(); assert.equal(inside(p, 'h2').map(text).filter(x => x === '<b>Dana</b>').length, 1); assert.equal(inside(p, 'b').length, 0);
        assert.ok(button(p, 'Pause the internet of <b>Dana</b>')); assert.equal(inside(p, '.dic svg').length, 1);
        // By name: named ones first, addresses by their numbers.
        st.sort = 'n'; assert.deepEqual(inside(devicesPage(), 'h2').map(text), ['<b>Dana</b>', '192.168.1.31 this device', '192.168.1.100']); st.sort = 'q';
        // Found by name, address and hardware address.
        for (const [q, n] of [['dana', 1], ['1.20', 1], ['ee:02', 2], ['phone', 0]]) { st.dq = q; assert.equal(inside(devicesPage(), '.dv').length, n, q) } st.dq = '';
        HI.today.devicesOn = false; assert.match(text(who()), /<b>Dana<\/b> makes/);
        set('activity'); Object.assign(LG, {key: logKey(), reset: 1, rows: [{seq: 1, name: 'a.example', client: c.ip, outcome: 'blocked', at: NOW, ms: 1}]});
        assert.match(text(inside(activity(), '.lg')), /<b>Dana<\/b>/); assert.deepEqual(inside(activity(), 'option').map(text), ['All devices', '<b>Dana</b>', '192.168.1.31 (this one)', '192.168.1.100']);
        // An address nobody has now stays an address.
        assert.equal(label('192.168.1.99'), '192.168.1.99'); assert.equal(label(''), 'unknown device');
        """)

    def test_a_name_that_could_mean_another_device_has_its_address_with_it(self):
        self.run_page(r"""
        const c = (ip, name, mac = '') => ({ip, mac, name, type: '', blocked: 0, allowed: 1, banned: false, seen: true, key: 'ip'}), ip = '192.168.1.20';
        for (const [all, want] of [
          [[c(ip, 'TV')], 'TV'], [[c(ip, 'TV'), c('192.168.1.21', 'Radio')], 'TV'], [[c(ip, ''), c('192.168.1.21', '')], ip],
          [[c(ip, 'TV'), c('192.168.1.21', 'tv')], 'TV (' + ip + ')'], [[c(ip, 'TV'), c('', 'TV', 'aa:bb:cc:dd:ee:01')], 'TV (' + ip + ')'],
          [[c(ip, '192.168.1.31')], '192.168.1.31 (' + ip + ')'], [[c(ip, 'x 10.0.0.1')], 'x 10.0.0.1 (' + ip + ')'], [[c(ip, 'AA:bb:cc:dd:ee:01')], 'AA:bb:cc:dd:ee:01 (' + ip + ')'],
          [[c(ip, 'Pixel 9.1')], 'Pixel 9.1'],
          // The same to the eye: joiners, spaces, wide letters and digits. The name itself stays as it is.
          ...['T\u200cV', 'T\u200dV', 'T V', '\uff34\uff36', 'T\u00adV', 'T\u00a0V', 'TV\ufe0f'].map(n => [[c(ip, n), c('192.168.1.21', 'tv')], n + ' (' + ip + ')']),
          [[c(ip, '1\u200c92.168.1.31')], '1\u200c92.168.1.31 (' + ip + ')'], [[c(ip, '\uff11.2.3.4')], '\uff11.2.3.4 (' + ip + ')'],
          [[c(ip, '\u06af\u0648\u0634\u06cc\u200c\u0647\u0627'), c('192.168.1.21', 'TV')], '\u06af\u0648\u0634\u06cc\u200c\u0647\u0627'],
        ]) { at('home'); S.clients = all; assert.equal(label(ip), want) }
        // The log keeps addresses: a line from before may be another device's.
        for (const [all, want] of [[[c(ip, 'TV')], /Asked by192\.168\.1\.20, TV has this address now/], [[c(ip, '')], /Asked by192\.168\.1\.20Last/], [[], /Asked by192\.168\.1\.20Last/]]) {
          at('activity'); S.clients = all; assert.match(text(why({id: 'x', r: {n: 'x.example', ip, o: 'b', t: NOW, x: 1, ms: 1}, data: null})), want) }
        """)

    # Devices whose names the blocker found. FD(n, o) is one of them, put2() makes them the only ones.
    FOUND = r"""
        const FD = (n, o = {}) => ({ip: '192.168.1.' + n, mac: 'a8:bb:cc:dd:ee:' + n, name: '', type: '', blocked: 0, allowed: n, banned: false, seen: true, key: 'mac', ...o});
        const put2 = (...all) => { quiet(); while (dialog()) dialog().close(); at('devices'); st.dopen = st.dq = ''; S.clients = all; GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({clients: all}) };
        const card2 = n => inside(devicesPage(), '.dv').find(x => x.dataset.id === 'v192.168.1.' + n);
        // What is in the circle of a device: the icon of a kind, or a number.
        const drawn = e => { const p = inside(e, 'path')[0]; return p ? p.at.d : text(e) }, circle = n => drawn(inside(card2(n), '.dic')[0]);
    """

    def test_a_found_name_stands_in_until_the_owner_gives_one(self):
        self.run_page(self.FOUND + r"""
        const evil = '<img src=x onerror=alert(1)>', CLAIM = /Name found by itself\./;
        put2(FD(20, {name: 'Radio', type: 'speaker', found: 'box-7', foundType: 'tv'}), FD(21, {found: evil, foundType: 'tv'}), FD(22), FD(23, {name: 'Mine', foundType: 'phone'}), FD(24, {type: 'watch', found: 'Bedroom'}));
        assert.deepEqual([20, 21, 22, 23, 24].map(n => label('192.168.1.' + n)), ['Radio', evil, '192.168.1.22', 'Mine', 'Bedroom']);
        // Name and kind each by itself, and the claim is marked in words.
        assert.deepEqual([20, 21, 22, 23, 24].map(circle), [IC.speaker, IC.tv, '22', IC.phone, IC.watch]);
        assert.deepEqual([20, 21, 22, 23, 24].map(n => CLAIM.test(text(card2(n)))), [false, true, false, false, true]);
        assert.equal(inside(devicesPage(), 'img').length, 0); assert.ok(button(devicesPage(), 'Pause the internet of ' + evil));
        // Sorted and searched by what is shown, not by what is hidden behind the owner's name.
        st.sort = 'n'; assert.deepEqual(inside(devicesPage(), 'h2').map(text), [evil, 'Bedroom', 'Mine', 'Radio', '192.168.1.22']); st.sort = 'q';
        for (const [q, n] of [['bedr', 1], ['radio', 1], ['box-7', 0], ['1.24', 1]]) { st.dq = q; assert.equal(inside(devicesPage(), '.dv').length, n, q) } st.dq = '';
        HI.today.devicesOn = false; assert.match(text(who()), /Bedroom/); assert.ok(inside(who(), '.dic').map(drawn).includes(IC.tv));
        put2(FD(24, {found: 'Mum'})); reply = () => [200, 'banned']; await pauseDevice(devices().list[0], true); assert.match(said(), /^Mum \(192\.168\.1\.24\) has no internet now\./);
        put2(FD(24, {name: 'Mum', found: 'x'})); await pauseDevice(devices().list[0], true); assert.match(said(), /^Mum has no internet now\./);
        put2(FD(21, {found: 'Bedroom', banned: true})); assert.match(text(card2(21)), /Name found by itself\.Internet paused/);
        """)

    def test_a_found_kind_without_a_name(self):
        self.run_page(self.FOUND + r"""
        put2(FD(20, {foundType: 'smart'})); assert.equal(label('192.168.1.20'), '192.168.1.20'); assert.equal(circle(20), IC.smart); assert.ok(IC.smart);
        assert.match(text(card2(20)), /Probably a smart device\./); assert.doesNotMatch(text(card2(20)), /Name found/);
        // The owner can choose that kind too, and it is no claim then.
        assert.deepEqual(KINDS.slice(-2).map(k => k[0]), ['smart', 'other']); put2(FD(20, {type: 'smart'})); assert.equal(circle(20), IC.smart); assert.doesNotMatch(text(card2(20)), /found|Probably/);
        assert.match((put2(FD(20, {foundType: 'tv'})), text(card2(20))), /Probably a TV\./);
        // Each kind as a guess, in the list and in words when it is opened. There also for a device that has a name.
          for (const [k, w] of [['phone', 'a phone'], ['tablet', 'a tablet'], ['laptop', 'a computer'], ['tv', 'a TV'], ['speaker', 'a speaker'], ['console', 'a game console'], ['camera', 'a camera'], ['printer', 'a printer'], ['watch', 'a watch'], ['smart', 'a smart device']]) {
            const n = () => text(card2(20)).split('Probably ' + w + '.').length - 1;
            put2(FD(20, {foundType: k})); assert.equal(n(), 1, k); st.dopen = '192.168.1.20'; assert.match(text(card2(20)), new RegExp('Kind of deviceProbably ' + w + '\\.'));
            for (const o of [{name: 'Mine'}, {found: 'Tab'}]) { put2(FD(20, {...o, foundType: k})); assert.equal(n(), 0, k); st.dopen = '192.168.1.20'; assert.equal(n(), 1, k) }
            put2(FD(20, {type: 'tv', foundType: k})); st.dopen = '192.168.1.20'; assert.doesNotMatch(text(card2(20)), /Probably/);
          }
          assert.equal(KINDS.length, 12); put2(FD(20, {foundType: 'other'})); st.dopen = '192.168.1.20'; assert.doesNotMatch(text(card2(20)), /Probably|something/i);
        // A kind that this page doesn't know, from newer firmware: a number, no word, no error. Also not one of the page's other icons.
        for (const k of ['robot', 'lock', 'constructor', '__proto__']) for (const o of [{foundType: k}, {type: k}, {type: k, foundType: 'tv'}]) {
          put2(FD(20, o)); st.dopen = '192.168.1.20'; assert.equal(circle(20), '20', JSON.stringify(o)); assert.doesNotMatch(text(card2(20)), /found|Probably/i); assert.doesNotThrow(() => who());
          press(card2(20), 'Name 192.168.1.20'); assert.equal(dialog().querySelector('option[selected]').value, o.type || ''); assert.doesNotMatch(text(dialog()), /undefined/);
        }
        """)

    def test_a_found_name_like_another_has_its_address_with_it(self):
        self.run_page(self.FOUND + r"""
        const A = ' (192.168.1.20)', B1 = ' (192.168.1.21)';
        for (const [a, b, want] of [
          // Any device can call itself like one that the owner named. The owner's name stays as it was given.
          [{found: 'Dad’s phone'}, {name: 'Dad’s phone'}, ['Dad’s phone' + A, 'Dad’s phone']], [{found: 'dads-phone'}, {name: 'Dad’s phone'}, ['dads-phone' + A, 'Dad’s phone']],
          [{found: 'Living-room-TV'}, {name: 'Living room TV'}, ['Living-room-TV' + A, 'Living room TV']], [{found: 'T\u200bV.'}, {name: 'TV'}, ['T\u200bV.' + A, 'TV']],
          // Two of the same make, also if one of them has a name by now.
          [{found: 'Tab-9'}, {found: 'tab 9'}, ['Tab-9' + A, 'tab 9' + B1]], [{found: 'Tab-9'}, {name: 'Kids', found: 'Tab-9'}, ['Tab-9' + A, 'Kids']],
          [{found: 'Tab-9'}, {found: 'Tab-8'}, ['Tab-9', 'Tab-8']], [{found: '192.168.1.21'}, {}, ['192.168.1.21' + A, '192.168.1.21']], [{found: 'ip-192-168-1-21'}, {}, ['ip-192-168-1-21' + A, '192.168.1.21']],
          [{found: 'aa-bb-cc-dd-ee-01'}, {}, ['aa-bb-cc-dd-ee-01' + A, '192.168.1.21']],
          // However an address is written. The firmware turns - and _ of a DHCP name into spaces.
          ...['ip 192 168 1 21', 'ip_192_168_1_21', '192–168–1–21', '192·168·1·21', '192。168。1。21', '192 . 168 . 1 . 21', '٠١٢.١٦٨.١.٢', 'fe80::1', 'fe80 1', '2001:db8::7', '2001-db8--7', 'fd00 1 2 3 4 5 6 7', 'aa bb cc dd ee 01', 'aa_bb_cc_dd_ee_01', '192-168-1-21', '192_168_1_21', 'Tab 192 168 1 21', 'x10.0.0.1', 'fe80--1', '::1', '2001 db8--7', '2001:db8:0:0:0:0:0:7', 'fd00 a1b2 2 c3d4 5 e5f6 6 abcd'].map(n => [{found: n}, {}, [n + A, '192.168.1.21']]),
          ...['Pixel 9.1', 'Galaxy S24', 'Tab 9 2', 'Cafe-Radio 2', 'iPad 12.9', 'Galaxy Tab A 10 1', 'Galaxy-Tab-A-10-1', 'Galaxy Tab A 8.0 2019', 'iPad de Fab Dupont', 'Cafe80', 'Radio 2 a b c', 'Tab 2 3 4 10a'].flatMap(n => [[{found: n}, {}, [n, '192.168.1.21']], [{name: n}, {}, [n, '192.168.1.21']]]),
          // A name of the owner's as it always was.
          ...['Room 1 2 3 4', 'Shelf 1-2-3-4', 'fe80'].map(n => [{name: n}, {}, [n, '192.168.1.21']]), [{name: '192.168.1.21'}, {}, ['192.168.1.21' + A, '192.168.1.21']],
          // Words that this page uses itself.
          ...['Everyone', 'every one', 'Everyone else', 'All devices', 'This device', 'Dad’s phone this device', 'Laptop (this one)', 'unknown device'].map(n => [{found: n}, {}, [n + A, '192.168.1.21']]), [{name: 'Everyone'}, {}, ['Everyone', '192.168.1.21']],
          // Between names of the owner nothing changes.
          [{name: 'TV'}, {name: 'T-V'}, ['TV', 'T-V']], [{name: 'TV'}, {name: 'tv'}, ['TV' + A, 'tv' + B1]],
        ]) { put2(FD(20, a), FD(21, b)); assert.deepEqual(['192.168.1.20', '192.168.1.21'].map(label), want) }
        // The log goes by addresses: what has it now only says what it is called.
        const by = o => { put2(FD(20, o)); st.v = 'activity'; return text(why({id: 'x', r: {n: 'x.example', ip: '192.168.1.20', o: 'b', t: NOW, x: 1, ms: 1}, data: null})) };
        assert.match(by({found: 'Mum'}), /Asked by192\.168\.1\.20, a device that calls itself Mum has this address now/); assert.match(by({name: 'Mum', found: 'x'}), /Asked by192\.168\.1\.20, Mum has this address now/);
        """)

    def test_keeping_or_changing_a_found_name(self):
        self.run_page(self.FOUND + r"""
        const open2 = (o, ...rest) => { put2(FD(20, o), ...rest); st.dopen = '192.168.1.20'; return card2(20) };
        const save2 = async (name, type) => { if (type != null) dialog().querySelector('select').onchange({target: {value: type}}); const d = dialog(); if (name != null) d.querySelector('#dn').value = name; const F = d.querySelector('form'); await F.onsubmit({preventDefault() {}, currentTarget: F, submitter: d.querySelector('.main')}); await flush() };
        const at1 = () => [dialog().querySelector('#dn').value, dialog().querySelector('option[selected]').value], mac = FD(20).mac, KEEP1 = 'Keep or change the name Tab-9';
        // One press on Save keeps the name. The kind stays a guess, so that a better one can take its place.
        let c = open2({found: 'Tab-9', foundType: 'tablet'}); assert.match(text(c), /NameTab-9The device chose this name itself, so it may be wrong\.Keep or change/); assert.match(text(c), /Address192\.168\.1\.20/);
        press(c, KEEP1); assert.match(text(dialog()), /Name this device.*chose this name itself\. Save to keep it, or write your own\./); assert.doesNotMatch(text(dialog()), /Look twice/); assert.deepEqual(at1(), ['Tab-9', '']); assert.match(text(dialog()), /Probably a tablet\.As foundPhone/);
        await save2(); assert.deepEqual(SENT, [['/api/devices/set', {mac, name: 'Tab-9'}]]); assert.ok(!dialog());
        // One that may be meant to deceive says where it comes from.
        press(open2({found: 'Tab-9'}, FD(21, {name: 'tab 9'})), 'Keep or change the name Tab-9 (192.168.1.20)'); assert.match(text(dialog()), /Look twice: it could mean another device\. This one has the address 192\.168\.1\.20\./);
        // Only a kind was found.
        press(open2({foundType: 'smart'}), 'Name 192.168.1.20'); assert.deepEqual(at1(), ['', '']); assert.match(text(dialog()), /Probably a smart device\./); assert.doesNotMatch(text(dialog()), /chose this name/);
        await save2('Heating'); assert.deepEqual(SENT, [['/api/devices/set', {mac, name: 'Heating'}]]);
        // Chosen by the owner: stored, also the way back to what was found.
        press(open2({foundType: 'smart'}), 'Name 192.168.1.20'); await save2('Heating', 'smart'); assert.deepEqual(SENT, [['/api/devices/set', {mac, name: 'Heating', type: 'smart'}]]);
        press(open2({name: 'Mine', type: 'tv', foundType: 'speaker'}), 'Rename Mine'); assert.deepEqual(at1(), ['Mine', 'tv']); assert.match(text(dialog()), /Found by itself: speakerAs foundPhone/); assert.doesNotMatch(text(dialog()), /Not set|Probably/); await save2(null, ''); assert.deepEqual(SENT, [['/api/devices/set', {mac, name: 'Mine', type: ''}]]);
        // Without a name the blocker drops a kind that isn't sent with it.
        press(open2({name: 'Mine', type: 'tv'}), 'Rename Mine'); await save2(''); assert.deepEqual(SENT, [['/api/devices/set', {mac, name: '', type: 'tv'}]]);
        press(open2({name: 'Mine', found: 'Tab-9', foundType: 'tv'}), 'Rename Mine'); assert.deepEqual(at1(), ['Mine', '']); assert.match(text(dialog()), /Leave it empty to use the name that was found: Tab-9/); assert.match(text(dialog()), /As found/);
        // Emptied: the found one is back, and that is said.
        reply = () => { GET['/api/stats'] = () => aStats({clients: [FD(20, {found: 'Tab-9'})]}); return [200, 'ok'] };
        await save2(''); assert.deepEqual(SENT, [['/api/devices/set', {mac, name: ''}]]); assert.match(said(), /It has no name from you, so the found one is shown: Tab-9/);
        // Nothing found: as before.
        press(open2({name: 'Mine'}), 'Rename Mine'); assert.match(text(dialog()), /Leave it empty to remove the name\./); reply = () => { GET['/api/stats'] = () => aStats({clients: [FD(20)]}); return [200, 'ok'] }; await save2(''); assert.equal(said(), '');
        press(open2({}), 'Name 192.168.1.20'); assert.match(text(dialog()), /Not set/); assert.doesNotMatch(text(dialog()), /found/i);
        // Named elsewhere while the dialog was open: that isn't replaced, by a found name least of all. What holds now is shown.
        for (const now of [{name: 'Mum laptop', type: 'laptop'}, {name: 'Mum laptop'}, {type: 'laptop'}]) for (const word of [null, 'Typed']) for (const ip of ['192.168.1.20', '192.168.1.77']) {
          press(open2({found: 'Tab-9', foundType: 'smart'}), KEEP1); GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({clients: [FD(20, {found: 'Tab-9', foundType: 'smart', ...now, ip})]}); await save2(word);
          assert.deepEqual(SENT, []); assert.equal(document.querySelectorAll('dialog').filter(d => d.open).length, 1); assert.deepEqual(at1(), [now.name || 'Tab-9', now.type || '']); assert.match(said(), /name or kind of this device was changed elsewhere\. Nothing was saved\. This is how it is now\./);
          await save2(); assert.equal(SENT.length, 1); assert.equal(SENT[0][1].name, now.name || 'Tab-9'); assert.ok(!dialog());
        }
        // Gone from the list, and another one behind the same repeater isn't it, also if the blocker no longer sees that they share.
        for (const was of ['ip', 'mac']) for (const key of ['ip', 'mac']) if (was + key !== 'macmac') {
          press(open2({key: was, found: 'Tab-9'}), KEEP1); GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({clients: [FD(30, {mac, key, name: 'Mum laptop'})]}); await save2('Heating');
          assert.deepEqual(SENT, []); assert.ok(!dialog(), was + key); assert.match(said(), /blocker doesn’t know this device right now\. Nothing was saved\./);
        }
        // The state can't be read: nothing is sent.
        press(open2({found: 'Tab-9'}), KEEP1); GET['/api/stats'] = GET['/api/stats?view=live'] = () => 503; await save2(); assert.deepEqual(SENT, []); assert.ok(dialog());
        // The address went to another device in the middle of it: no word about a name that was never removed.
        press(open2({name: 'Mine', found: 'Tab-9'}), 'Rename Mine'); reply = () => { GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({clients: [FD(20, {mac: 'a8:bb:cc:dd:ee:99', key: 'ip', found: 'Other'})]}); return [400, 'several devices share this hardware address'] };
        await save2(''); assert.match(said(), /Another device may have this address now/); assert.doesNotMatch(said(), /no name from you/); reply = () => [200, 'ok'];
        // The owner's names can't be read: a found one is still no more than that.
        put2(FD(20, {found: 'Tab-9'})); S.devicesIncomplete = true; st.dopen = '192.168.1.20'; c = card2(20); assert.match(text(c), /NameTab-9The device chose/); assert.ok(!button(c, KEEP1));
        press(devicesPage(), 'Start again'); assert.match(text(dialog()), /Names you gave that are still shown here stay\. The others are lost/);
        """)

    def test_a_request_from_a_device_with_a_found_name(self):
        self.run_page(self.HELP + r"""
        const ask1 = async (o, s) => { await helps([aRequest({ip: '192.168.1.20', mac: 'a8:bb:cc:dd:ee:20'})], {clients: [{ip: '192.168.1.20', mac: 'a8:bb:cc:dd:ee:20', key: 'mac', blocked: 0, allowed: 1, seen: true, ...o}], ...s}); return text(items()[0]) };
        // Who asks can call itself anything, so it isn't said like a name of the owner's.
        for (const [o, s] of [[{found: 'Mum'}], [{found: 'Mum', profile: 1}], [{found: 'Mum'}, {devicesIncomplete: true}]]) assert.match(await ask1(o, s), /Asked by Mum, a name the device chose itself, 2 minutes ago/);
        assert.match(await ask1({name: 'Mum', found: 'x'}), /Asked by Mum, 2 minutes ago/); assert.match(await ask1({foundType: 'tv'}), /Asked by 192\.168\.1\.20, a device without a name, 2 minutes ago/);
        // Without a hardware address it may be another device's request: no name, and a found one doesn't make it known.
        await helps([aRequest({ip: '192.168.1.20', mac: ''})], {clients: [{ip: '192.168.1.20', mac: 'a8:bb:cc:dd:ee:20', key: 'mac', blocked: 0, allowed: 1, seen: true, found: 'Mum'}]}); assert.match(text(items()[0]), /Asked by 192\.168\.1\.20, a device without a name, 2 minutes ago/);
        // A name of its own doesn't make it one of those that the owner knows.
        await helps([aRequest(), aRequest({id: 2})]); press(document.querySelector('#app'), 'Clear the requests'); assert.match(text(dialog()), /Devices that you named or gave a profile are the ones you know/); assert.ok(button(dialog(), 'Only devices you don’t know'));
        """)

    def test_a_profile_form_marks_found_names(self):
        self.run_page(self.FAMILY + r"""
        const C2 = [...C, {ip: '192.168.1.40', mac: 'a8:bb:cc:dd:ee:40', key: 'mac', found: 'Dads-phone', blocked: 0, allowed: 1, seen: true}];
        home1({}, {clients: C2}, aProfile()); press(document.querySelector('#app'), 'Edit the profile Kids');
        const rows1 = inside(dialog(), 'label').map(text); assert.ok(rows1.includes('Dads-phoneName found by itself'), rows1.join('|')); assert.ok(rows1.includes('Laptop this device')); dialog().close();
        // Where it is now comes first, or it would be pulled out of there unseen.
        const pf = (id, name, devices1) => aProfile({id, name, devices: devices1}); home1({}, {clients: [...C, {...C2.at(-1), profile: 2}]}, pf(1, 'Kids', []), pf(2, 'Teens', ['a8:bb:cc:dd:ee:40']));
        press(document.querySelector('#app'), 'Edit the profile Kids'); assert.ok(inside(dialog(), 'label').map(text).includes('Dads-phoneNow in “Teens”. Name found by itself'));
        """)

    def test_the_switch_for_finding_names(self):
        self.run_page(self.BOX + r"""
        assert.ok(COPIED.test('find_names')); const N = 'Find names of devices', row2 = () => inside(cardOf('Privacy'), 'li').find(x => text(x).startsWith(N));
        // Older firmware doesn't know it.
        show1(); assert.ok(!row2());
        for (const qlog of ['full', 'off']) { show1({find_names: true, qlog}); assert.match(text(row2()), /what they call themselves, and a guess of what they are.*Nothing of this goes to the internet.*Switching this off forgets/) }
        GET['/api/config'] = () => aConfig({find_names: false}); tap(N); await flush(); assert.ok(!dialog()); assert.deepEqual(SENT, [['/api/config', {find_names: 0}]]); assert.match(said(), /Switched off\. What it found is gone\. Once it is on again, names come back little by little\./); assert.doesNotMatch(said(), /Undo/); assert.equal(CF.find_names, false);
        show1({find_names: false}); GET['/api/config'] = () => aConfig({find_names: true}); tap(N); await flush(); assert.deepEqual(SENT, [['/api/config', {find_names: 1}]]); assert.match(said(), /Names appear little by little/); assert.doesNotMatch(said(), /Undo/);
        // The others keep their Undo, which switches them on again.
        show1({cname: true, rebind: false}); GET['/api/config'] = () => aConfig({cname: false}); tap('Block disguised trackers'); await flush(); assert.match(said(), /^Switched offUndo$/); await press(document.querySelector('.toast') && document.querySelectorAll('.toast').find(e => text(e)), 'Undo'); await flush(); assert.deepEqual(SENT.map(x => x[1]), [{cname: 0}, {cname: 1}]); assert.doesNotMatch(said(), /Undo/);
        """)

    def test_old_answers_while_no_provider_answers(self):
        self.run_page(self.BOX + r"""
        assert.ok(COPIED.test('stale')); const N = 'If no provider answers', row2 = () => inside(cardOf('DNS provider'), 'li').find(x => text(x).startsWith(N));
        // Older firmware doesn't know it.
        show1(); assert.ok(!row2());
        show1({stale: true}); assert.match(text(row2()), /last known answer, up to a day after it ran out/); GET['/api/config'] = () => aConfig({stale: false}); tap(N); await flush(); assert.deepEqual(SENT, [['/api/config', {stale: 0}]]); assert.match(said(), /Switched off.*Undo/); assert.equal(CF.stale, false);
        show1({stale: false}); GET['/api/config'] = () => aConfig({stale: true}); tap(N); await flush(); assert.deepEqual(SENT, [['/api/config', {stale: 1}]]); assert.match(said(), /Old answers help out/);
        // The list says what it was, and doesn't mix it with the fresh answers for the same name.
        const line = (seq, o) => ({seq, at: NOW, name: 'shop.example', client: '', outcome: 'cached', ms: 1, ...o}), g = group([line(3, {outcome: 'forwarded'}), line(2, {by: 'stale'}), line(1, {})]);
        assert.deepEqual(g.map(x => [x.o, x.x]), [['s', 2], ['o', 1]]); assert.equal(OUT.o[2], 'Old answer'); assert.equal(group([line(1, {outcome: 'rewritten', by: 'stale'})])[0].o, 'o');
        const w1 = y => { at('activity'); WY = {id: 'x', r: {n: 'shop.example', ip: '192.168.1.20', o: 'o', t: NOW, ms: 1, x: 1, by: 'stale'}, data: y}; return [text(why(WY)), inside(whyActs(WY), 'button').map(text)] };
        let t = w1({outcome: 'forwarded', by: 'none'}); assert.match(t[0], /No DNS provider answered then, so the blocker gave the last answer it knew\./); assert.doesNotMatch(t[0], /would|Now:|Not on any list/); assert.deepEqual(t[1], ['Block this name']);
        t = w1({outcome: 'blocked', by: 'block', rule: 'shop.example'}); assert.match(t[0], /last answer it knew\. Now: You block shop\.example\. It would be blocked now\./);
        // The warning promises it only while it is on, whatever there was before.
        S = aStats(); S.dns.stale = 3; assert.doesNotMatch(ISS.upstream_down[1](), /last known/); S.oldAnswers = true; S.dns.stale = 0; assert.match(ISS.upstream_down[1](), /names it looked up before get their last known answer/);
        """)

    def test_a_device_without_an_address_goes_by_its_hardware_address(self):
        self.run_page(r"""
        // Shared behind a repeater ("key": "ip"), but its address is not known: "" would name no device.
        const mac = 'aa:bb:cc:dd:ee:01'; at('devices'); S.clients = [{ip: '', mac, name: '', type: '', blocked: 0, allowed: 1, banned: false, seen: false, key: 'ip'}];
        assert.deepEqual(target({ip: idOf(S.clients[0]), mac}), {mac}); S.clients[0].ip = '192.168.1.20'; assert.deepEqual(target({ip: '192.168.1.20', mac}), {ip: '192.168.1.20'});
        """)

    def test_naming_a_device(self):
        self.run_page(r"""
        const mac = '3a:bb:cc:dd:ee:01', c = {ip: '192.168.1.20', mac, blocked: 0, allowed: 5, banned: false, seen: true, key: 'mac', name: '', type: ''};
        const open = o => { quiet(); if (dialog()) dialog().close(); at('devices'); const now = S.clients = [{...c, ...o}]; GET['/api/stats'] = () => aStats({clients: now}); st.dopen = idOf(S.clients[0]); return devicesPage() };
        const save = async (name, type) => { const d = dialog(), i = d.querySelector('#dn'); if (name != null) i.value = name;
          if (type != null) d.querySelector('select').onchange({target: {value: type}});
          const F = d.querySelector('form'); await F.onsubmit({preventDefault() {}, currentTarget: F, submitter: d.querySelector('.main')}); await flush() };
        // What is set goes to the hardware address, or to the address where only that is known.
        for (const [o, who] of [[{}, {mac}], [{key: 'ip'}, {ip: c.ip}], [{key: 'ip', mac: ''}, {ip: c.ip}], [{ip: '', seen: false, name: 'x'}, {mac}]]) {
          press(open(o), o.name ? 'Rename x' : 'Name ' + c.ip); await save('  Dana’s phone ', 'phone');
          assert.deepEqual(SENT, [['/api/devices/set', {...who, name: 'Dana’s phone', type: 'phone'}]]); assert.ok(!dialog());
        }
        // What was there is in the form. Empty takes the name away, and the type stays as chosen.
        press(open({name: 'Old', type: 'tv'}), 'Rename Old'); assert.equal(dialog().querySelector('#dn').value, 'Old'); assert.equal(dialog().querySelector('option[selected]').value, 'tv');
        await save('', ''); assert.deepEqual(SENT, [['/api/devices/set', {mac, name: '', type: ''}]]);
        // 32 characters, however many bytes or halves they have.
        press(open(), 'Name ' + c.ip); await save('😀'.repeat(33)); assert.deepEqual(SENT, []); assert.match(text(dialog()), /up to 32 characters/i);
        await save('😀'.repeat(32)); assert.equal(SENT.length, 1);
        // By an address that is another device's by now: nothing is sent.
        press(open({key: 'ip'}), 'Name ' + c.ip); GET['/api/stats'] = () => aStats({clients: [{...c, key: 'ip', mac: '3a:bb:cc:dd:ee:09'}]}); await save('TV'); assert.deepEqual(SENT, []); assert.match(said(), /Another device may have this address now/);
        press(open({key: 'ip'}), 'Name ' + c.ip); GET['/api/stats'] = () => new TypeError('x'); await save('TV'); assert.deepEqual(SENT, []); assert.ok(dialog()); assert.match(said(), /didn’t answer/); delete GET['/api/stats']; await fresh('live');
        // Refused: the dialog stays with what was typed, and says why.
        press(open(), 'Name ' + c.ip); reply = () => [409, 'device list full (96): remove a name first']; await save('TV'); assert.ok(dialog()); assert.match(text(dialog()), /Device list full/);
        // Found out meanwhile that several devices share the hardware address: by IP address then.
        // At once if the list says so before it is sent, or once more if only the answer does.
        const shared1 = () => { GET['/api/stats'] = () => aStats({clients: [{...c, key: 'ip'}]}) };
        for (const early of [true, false]) {
          press(open(), 'Name ' + c.ip); if (early) shared1(); reply = (p, x) => x.mac ? (shared1(), [400, 'several devices share this hardware address (a repeater?): use the IP address']) : [200, 'ok'];
          await save('TV'); assert.deepEqual(SENT.map(x => x[1].ip || x[1].mac), early ? [c.ip] : [mac, c.ip]); assert.ok(!dialog()); reply = () => [200, 'ok'];
        }
        // The address went to another device while the dialog was open: that one must not get the name.
        press(open(), 'Name ' + c.ip); const taken = {...c, mac: 'a8:bb:cc:dd:ee:99'}; S.clients = [taken]; GET['/api/stats'] = () => aStats({clients: [taken]});
        await save('TV'); assert.deepEqual(SENT, []); assert.ok(!dialog()); assert.match(said(), /Nothing was changed/);
        """)

    def test_what_a_name_and_a_pause_count_for(self):
        self.run_page(r"""
        const c = {ip: '192.168.1.20', mac: 'a8:bb:cc:dd:ee:01', blocked: 0, allowed: 5, banned: false, seen: true, key: 'mac', name: '', type: ''};
        const say = o => { at('devices'); S.clients = [{...c, ...o}]; st.dopen = idOf(S.clients[0]); return text(devicesPage()) };
        const priv = /private address/, shared = /Several devices share it/, unknown = /Not known/;
        for (const [o, p, s, u] of [[{}, 0, 0, 0], [{mac: 'a9:bb:cc:dd:ee:01'}, 0, 0, 0], [{mac: 'a2:bb:cc:dd:ee:01'}, 1, 0, 0], [{mac: '36:bb:cc:dd:ee:01'}, 1, 0, 0], [{mac: 'fa:bb:cc:dd:ee:01'}, 1, 0, 0],
          [{mac: '0e:bb:cc:dd:ee:01'}, 1, 0, 0], [{key: 'ip'}, 0, 1, 0], [{key: 'ip', mac: 'a2:bb:cc:dd:ee:01'}, 0, 1, 0], [{key: 'ip', mac: ''}, 0, 0, 1]]) {
          const t = say(o); assert.deepEqual([priv, shared, unknown].map(x => +x.test(t)), [p, s, u], JSON.stringify(o));
        }
        // The address is there too when a name stands above it.
        assert.match(say({name: 'TV'}), /Address192\.168\.1\.20/); assert.doesNotMatch(say({}), /Address192/);
        """)

    def test_damaged_device_names(self):
        self.run_page(r"""
        at('devices'); assert.doesNotMatch(text([notices(), devicesPage()]), /couldn’t be read/); assert.ok(!issues().includes('devices_incomplete'));
        // The short answer says it too, and Home leads there.
        S = merge(S, {...aStats(), rules: undefined, devicesIncomplete: true}); assert.ok(issues().includes('devices_incomplete'));
        st.v = 'home'; assert.match(text(notices()), /device names couldn’t be read/i); st.v = 'devices';
        const p = devicesPage(); assert.match(text(p), /Restart the blocker first/);
        // No name can be changed then, but a device can be paused.
        st.dopen = '192.168.1.20'; const row1 = devicesPage(); assert.match(text(row1), /NameNot known/); assert.ok(!button(row1, 'Name 192.168.1.20')); assert.ok(button(row1, 'Pause the internet of 192.168.1.20')); st.dopen = '';
        press(p, 'Start again'); assert.deepEqual(SENT, []); assert.match(text(dialog()), /others are lost/);
        const words = 'started again with the device names that could be read; the rest is lost'; reply = () => [200, words];
        await press(dialog(), 'Start again'); await flush(); assert.deepEqual(SENT, [['/api/devices/reset', {}]]); assert.match(said(), /Started again with the device names/);
        """)

    CHECK = r"""
    // One check against a blocker and a network that a case describes. `seen(ms)` is what arrived by then,
    // `reach(i, ms)` how name i fares: true = an answer, false = an error, null = nothing yet.
    const names = [1, 2, 3, 4, 5, 6].map(n => 'abc-' + n + '.check.u.example');
    const run = async (o, click) => {
      const t0 = NOW, polls = [], waiting = new Set(), opts = [], normal = globalThis.fetch;
      reply = path => path === '/api/check/start' ? o.start || [200, JSON.stringify({id: 'abc', names, waitMs: 6000})] : [200, 'ok'];
      const settle = () => { for (const w of [...waiting]) { const r = w.o.signal.aborted ? false : (o.reach || (() => false))(w.i, NOW - t0); if (r !== null) { waiting.delete(w); r ? w.ok({}) : w.no(new TypeError('x')) } } };
      globalThis.fetch = (path, init) => {
        const i = names.indexOf(path.replace(/^http:\/\/|\/$/g, ''));
        if (i >= 0) { opts.push([path, init]); return new Promise((ok, no) => waiting.add({i, ok, no, o: init})) }
        if (!path.startsWith('/api/check?')) return normal(path);
        polls.push(NOW - t0); assert.equal(path, '/api/check?id=abc');
        const a = o.answer ? o.answer(NOW - t0) : {};
        if (typeof a === 'number') return Promise.resolve({ok: false, status: a, text: async () => 'no'});
        if (a instanceof Error) return Promise.reject(a);
        const seen = a.seen ?? 6, same = a.same ?? seen;
        return Promise.resolve({ok: true, status: 200, json: async () => ({id: 'abc', asked: 6, seen, same, other: seen - same, tcp: 0, names: [], via: [], leftMs: 1, blocking: true, banned: false, ...a})});
      };
      DONE.clear(); let over = 0; const p = (click || checkMe)().then(() => over = 1);
      for (let i = 0; i < 20 && !over; i++) { await flush(); settle(); await flush(); if (over) break; NOW += 1000; for (const t of [...DONE]) if (t.ms === 1000) { DONE.delete(t); t.fn() } }
      await p; settle(); globalThis.fetch = normal; return {polls, opts, waiting: waiting.size};
    };
    """

    def test_every_answer_of_the_check(self):
        self.run_page(self.CHECK + r"""
        const six = {seen: 6}, yes = () => true, never = () => null, r = '192.168.1.1';
        for (const [name, o, title, words, kind] of [
          ['all', {answer: () => six}, 'Lookups reach the blocker', /^All 6 test lookups from this browser arrived\.$/, 'ok'],
          ['through a router', {answer: () => ({seen: 6, same: 0, via: [r]})}, 'Lookups reach the blocker', /came through 192\.168\.1\.1, probably your router.*can’t tell your devices apart/, 'ok'],
          ['a fetch never ends', {answer: () => six, reach: i => i ? false : null}, 'Couldn’t tell for sure', /isn’t clear whether another DNS server answers too/, ''],
          ['also elsewhere', {answer: () => six, reach: i => i === 3}, 'Another DNS server probably answers too', /probably also uses.*own web server/, 'bad'],
          ['also elsewhere, one hangs', {answer: () => six, reach: i => i === 3 || (i ? false : null)}, 'Another DNS server probably answers too', /ads can get through/, 'bad'],
          ['some', {answer: () => ({seen: 4})}, 'Only some lookups reach the blocker', /^4 of 6 arrived\. Often a second/, 'bad'],
          ['one missing', {answer: () => ({seen: 5})}, 'Only some lookups reach the blocker', /^5 of 6 arrived/, 'bad'],
          ['some, others answer', {answer: () => ({seen: 4}), reach: yes}, 'Only some lookups reach the blocker', /^4 of 6/, 'bad'],
          ['none', {answer: () => ({seen: 0}), reach: yes}, 'No lookups arrived', /probably uses another DNS server/, 'bad'],
          // The blocker's own trouble comes before anything about this browser or its network.
          ['no DNS', {answer: () => ({seen: 0}), reach: yes, stats: {dnsRunning: false}}, 'The blocker isn’t answering lookups', /^Devices that use it have no internet right now/, 'bad'],
          ['no DNS, nor storage', {answer: () => ({seen: 0}), stats: {dnsRunning: false, storage: 'unreadable'}}, 'The blocker isn’t answering lookups', /no internet/, 'bad'],
          ['no storage', {answer: () => six, stats: {storage: 'unreadable', blocklist: {entries: 0}}}, 'The blocker can’t read its storage', /^Nothing is blocked.*Unplug the blocker.* 6 of 6 test lookups arrived\.$/, 'bad'],
          ['no storage, none arrived', {answer: () => ({seen: 0, blocking: false}), reach: yes, stats: {storage: 'broken'}}, 'The blocker can’t read its storage', /probably defective\. 0 of 6 test lookups arrived\.$/, 'bad'],
          ['none, and paused', {answer: () => ({seen: 0, blocking: false, banned: true})}, 'No lookups arrived', /iCloud Private Relay/, 'bad'],
          // What arrives isn't blocked by that. The first that applies has the title.
          ['this device paused', {answer: () => ({...six, banned: true, blocking: false})}, 'Lookups arrive, but this device has no internet right now', /^It is paused until you resume it under Devices\. 6 of 6 test lookups arrived\.$/, 'bad'],
          ['its router paused', {answer: () => ({seen: 5, same: 0, via: [r]}), stats: {clients: [{ip: r, banned: true, seen: true, name: 'Router'}]}}, 'Lookups arrive, but Router has no internet right now', /^They come through it\. It is paused until you resume it under Devices\. 5 of 6 test lookups arrived\.$/, 'bad'],
          ['this device paused, but its router asks', {answer: () => ({...six, same: 0, via: [r], banned: true})}, 'Lookups reach the blocker', /came through/, 'ok'],
          // Profiles: why, and until when.
          ['bedtime', {answer: () => ({...six, blocking: false}), shut: {state: 'bedtime', bedtime: {untilText: '07:00'}}}, 'Lookups arrive, but this device has no internet right now', /^Its profile is “Kids”\. Bedtime until 7:00 AM\. 6 of 6 test lookups arrived\.$/, 'bad'],
          ['paused, then bedtime', {answer: () => six, shut: {state: 'paused', pause: {untilText: '22:00', then: {untilText: '07:00'}}}}, 'Lookups arrive, but this device has no internet right now', /^Its profile is “Kids”\. Paused until 10:00 PM, then bedtime until 7:00 AM\./, 'bad'],
          ['paused for good', {answer: () => six, shut: {state: 'paused', pause: {}}}, 'Lookups arrive, but this device has no internet right now', /Paused until you resume it\./, 'bad'],
          ['bedtime, own address not known yet', {answer: () => six, shut: {state: 'bedtime', bedtime: {}}, noHist: 1}, 'Lookups arrive, but this device has no internet right now', /Bedtime\./, 'bad'],
          ['a profile with internet', {answer: () => six, shut: {state: 'open'}}, 'Lookups reach the blocker', /All 6 test lookups from this browser arrived\.$/, 'ok'],
          ['bedtime, but the router asks', {answer: () => ({...six, same: 0, via: [r]}), shut: {state: 'bedtime', bedtime: {}}}, 'Lookups reach the blocker', /came through/, 'ok'],
          ['the router in a bedtime', {answer: () => ({...six, same: 0, via: ['192.168.1.31']}), you: '192.168.1.9', shut: {state: 'bedtime', bedtime: {untilText: '07:00'}}}, 'Lookups arrive, but 192.168.1.31 has no internet right now', /^They come through it\. Its profile is “Kids”\. Bedtime until 7:00 AM\./, 'bad'],
          ['profiles not readable', {answer: () => six, shut: 503}, 'Lookups reach the blocker', /arrived\. Limits of a profile may still apply\.$/, 'ok'],
          ['a profile that is not in the list', {answer: () => six, shut: {state: 'open', id: 9}}, 'Lookups reach the blocker', /arrived\. Limits of a profile may still apply\.$/, 'ok'],
          ['saved profiles damaged', {answer: () => six, stats: {family: {profiles: 0, incomplete: true}}}, 'Lookups reach the blocker', /arrived\. Limits of a profile may still apply\.$/, 'ok'],
          ['the same, and unclear', {answer: () => six, stats: {family: {profiles: 0, incomplete: true}}, reach: i => i ? false : null}, 'Couldn’t tell for sure', /Try again\. Limits of a profile may still apply\.$/, ''],
          ['of a router', {answer: () => ({...six, same: 0, via: ['192.168.1.31']}), you: '192.168.1.9', shut: 503}, 'Lookups reach the blocker', /tell your devices apart then\. Limits of a profile may still apply\.$/, 'ok'],
          ['of one that is only named', {answer: () => ({...six, via: [r]}), stats: {clients: [{ip: r, profile: 4, seen: true}], family: {profiles: 1}}}, 'Lookups reach the blocker', /All 6 test lookups from this browser arrived\.$/, 'ok'],
          ['of a device that did not ask', {answer: () => ({...six, same: 0, via: [r]}), shut: 503}, 'Lookups reach the blocker', /tell your devices apart then\.$/, 'ok'],
          ['bedtime, none arrived', {answer: () => ({seen: 0}), shut: {state: 'bedtime', bedtime: {}}}, 'No lookups arrived', /secure DNS/, 'bad'],
          ['a paused one asked as well', {answer: () => ({...six, via: [r]}), stats: {clients: [{ip: r, banned: true, seen: true}]}}, 'Lookups reach the blocker', /All 6/, 'ok'],
          ['blocking off', {answer: () => ({seen: 3, blocking: false}), stats: {blocklist: {entries: 0}}}, 'Lookups arrive, but blocking is off', /until you turn it on again\. 3 of 6 test lookups arrived\.$/, 'bad'],
          ['blocking off, also elsewhere', {answer: () => ({...six, blocking: false}), reach: yes}, 'Lookups arrive, but blocking is off', /6 of 6 test lookups arrived\. This browser probably uses another DNS server too\.$/, 'bad'],
          ['blocking off, some elsewhere', {answer: () => ({seen: 4, blocking: false}), reach: yes}, 'Lookups arrive, but blocking is off', /4 of 6 test lookups arrived\.$/, 'bad'],
          ['no list', {answer: () => six, stats: {blocklist: {entries: 0}}}, 'Lookups arrive, but there is no blocklist', /except by your own rules.*6 of 6/, 'bad'],
          ['over', {answer: () => 404}, 'The check ended early', /^Try again\.$/, ''],
          ['another address', {answer: () => 409}, 'The check ended early', /^Try again\.$/, ''],
          ['no answer', {answer: () => new TypeError('x'), reach: yes}, 'Couldn’t check', /didn’t answer/, ''],
          ['an error', {answer: () => 503}, 'Couldn’t check', /didn’t answer/, ''],
          ['no start', {start: [0, '']}, 'Couldn’t check', /didn’t answer/, ''],
          ['odd start', {start: [200, '<html>']}, 'Couldn’t check', /didn’t answer/, ''],
          ['no password yet', {start: [403, 'x']}, 'Couldn’t check', /Set a dashboard password first/, ''],
          ['not in this build', {start: [503, 'x']}, 'Couldn’t check', /isn’t available on this device/, ''],
        ]) {
          at('home'); GET['/api/stats'] = () => { const s = aStats(o.stats); s.blocklist.entries ??= 5; if (o.shut) { s.family = {profiles: 1}; s.clients.find(c => c.ip === '192.168.1.31').profile = 1 } return s };
          // Not from the list that the page had before.
          PR = someProfiles({}, aProfile({state: 'paused', pause: {}})); GET['/api/profiles'] = () => typeof o.shut === 'number' ? o.shut : someProfiles({}, aProfile(o.shut)); HI = o.noHist ? null : aHist([], o.you && {you: o.you});
          await run(o); assert.ok(TR, name); assert.equal(TR.t, title, name); assert.match(TR.x, words, name);
          assert.equal(TR.ok ? 'ok' : TR.bad ? 'bad' : '', kind, name); assert.ok(!TR.on, name);
          // Only when everything points that way does it say that lookups reach the blocker.
          assert.equal(/^Lookups reach/.test(TR.t), !!TR.ok, name);
        }
        """)

    def test_when_the_check_decides(self):
        self.run_page(self.CHECK + r"""
        at('home');
        // The usual case: at the first answer. Six names, once each, nothing about this browser in them.
        let x = await run({}); assert.deepEqual(x.polls, [1000]); assert.equal(x.opts.length, 6); assert.deepEqual(x.opts.map(o => o[0]), names.map(n => `http://${n}/`));
        for (const [, o] of x.opts) assert.deepEqual([o.mode, o.credentials, o.referrerPolicy, o.cache, o.signal.aborted], ['no-cors', 'omit', 'no-referrer', 'no-store', true]);
        assert.deepEqual(SENT, [['/api/check/start', undefined]]);
        // Not before waitMs while something is missing, then at once.
        assert.equal((await run({answer: () => ({seen: 5})})).polls.at(-1), 6000);
        // All there but a fetch still open: 2 s more at least, and never longer than 8 s in all.
        for (const [from, end] of [[1000, 6000], [4000, 6000], [5000, 7000], [6000, 8000]]) {
          x = await run({answer: t => ({seen: t >= from ? 6 : 5}), reach: () => null}); assert.equal(x.polls.at(-1), end, from + ''); assert.equal(TR.t, 'Couldn’t tell for sure'); assert.equal(x.waiting, 0);
        }
        // A second DNS server that is asked late, or answers late, is still found.
        await run({reach: (i, t) => t >= 5000 ? true : null}); assert.equal(TR.t, 'Another DNS server probably answers too');
        await run({answer: t => ({seen: t >= 5000 ? 6 : 0})}); assert.ok(TR.ok);
        // Lost answers on the way don't count, the last one does.
        await run({answer: t => t < 3000 ? new TypeError('x') : {seen: 6}}); assert.ok(TR.ok);
        await run({answer: t => t < 6000 ? {seen: 4} : new TypeError('x')}); assert.equal(TR.t, 'Couldn’t check');
        """)

    def test_a_check_gives_way_to_whatever_else_is_done(self):
        self.run_page(self.CHECK + r"""
        const ip = '192.168.1.20', A = 'aa:bb:cc:dd:ee:0a', c = {ip, mac: A, blocked: 0, allowed: 9, banned: true, seen: true, key: 'ip', name: 'Anna', type: ''};
        // Runs a check and does `act` after its second question. What was asked for by then is given up.
        const during = async act => { let done = 0, got, then; const x = await run({answer: t => { if (t >= 2000 && !done) { done = 1; const e = TR.end; got = act(); then = [e.signal.aborted, TR, hold] } return {seen: 0} }}); await got; await flush(); assert.deepEqual(then, [true, null, 0]); assert.ok(x.opts.every(o => o[1].signal.aborted)); assert.ok(x.polls.length <= 2, x.polls + ''); assert.equal(TR, null); assert.equal(hold, 0) };
        // A pause ends it, and is decided by what the blocker says now: the address is somebody else's.
        at('activity'); S.clients = [c]; const w = WY = {id: 'a', r: {n: 'x.example', ip, o: 'b', t: NOW}, data: {outcome: 'banned', by: 'ban'}}, p = whyActs(w);
        GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({clients: [{...c, mac: 'aa:bb:cc:dd:ee:0b', name: 'Ben'}]}); GET['/api/why'] = () => ({name: 'x.example', outcome: 'banned', by: 'ban'});
        await during(() => press(p, 'Resume Anna')); assert.deepEqual(SENT.map(x => x[0]), ['/api/check/start']); assert.match(said(), /Another device may have this address now/);
        // Closing the dialog and leaving the first steps end it too, and the page goes on at once.
        at('home'); draw(); press(document.body, 'Check this device'); await during(() => { GOT.length = 0; LAST.log = 0; dialog().close(); return refresh() }); assert.ok(GOT.some(p => p.startsWith('/api/log')));
        at('home'); openSetup(); await during(() => press(document.body, 'Skip for now')); assert.equal(st.ph, 'in');
        // Opened from Settings, it ends on Home, and the address says so.
        const were = [], push1 = history.pushState; history.pushState = (a, b, u) => were.push(u); at('settings'); location.hash = '#settings'; openSetup(); await press(document.body, 'Skip for now'); await flush();
        assert.deepEqual([st.v, were], ['home', ['#home']]); history.pushState = push1; location.hash = '';
        // Starting it again ends the one before, which must not let others in.
        at('home'); let second; await run({answer: t => { if (t === 2000) { second = checkMe(); assert.equal(hold, 2) } return {seen: 0} }}); assert.equal(hold, 2); endCheck();
        // It waits for a request that is under way: one at a time.
        at('home'); let go; GET['/api/stats'] = () => new Promise(r => go = () => r(aStats())); LAST.full = 0; refresh(); await flush(); const q = checkMe(); await flush(); assert.deepEqual(SENT, []); go(); await flush(); assert.deepEqual(SENT.map(x => x[0]), ['/api/check/start']); endCheck();
        // Closed before that: it never starts.
        at('home'); GET['/api/stats'] = () => new Promise(r => go = () => r(aStats())); LAST.full = 0; refresh(); await flush(); const q2 = checkMe(); await flush(); endCheck(); go(); await q2; assert.deepEqual(SENT, []); delete GET['/api/stats'];
        """)

    def test_nothing_is_sent_by_an_old_list_of_devices(self):
        self.run_page(r"""
        const ip = '192.168.1.20', c = {ip, mac: 'aa:bb:cc:dd:ee:0a', blocked: 0, allowed: 9, banned: true, seen: true, key: 'ip', name: 'Anna', type: ''};
        const resume = async live => { at('activity'); quiet(); S.clients = [c]; const w = WY = {id: 'a', r: {n: 'x.example', ip, o: 'b', t: NOW}, data: {outcome: 'banned', by: 'ban'}}; GET['/api/stats'] = GET['/api/stats?view=live'] = live; GET['/api/why'] = () => ({by: 'ban', outcome: 'banned'}); await press(whyActs(w), 'Resume Anna') };
        const fine = () => aStats({clients: [c]});
        await resume(fine); assert.equal(SENT[0][0], '/api/clients/ban');
        // No answer, or an upload has the line.
        await resume(() => new TypeError('x')); assert.deepEqual(SENT, []); assert.match(said(), /didn’t answer/);
        hold = 1; await resume(fine); assert.deepEqual(SENT, []); assert.match(said(), /Wait until the file is sent/); hold = 0;
        // The same after the blocker said that several devices share the hardware address, and for the list.
        at('devices'); S.clients = [{...c, key: 'mac', banned: false}]; GET['/api/stats?view=live'] = GET['/api/stats'] = () => new TypeError('x'); reply = () => [400, 'several devices share this hardware address (a repeater?): use the IP address'];
        quiet(); await pauseDevice({ip, mac: c.mac}, true); assert.equal(SENT.length, 1); assert.match(said(), /didn’t answer/); assert.doesNotMatch(said(), /Several/); at('blocking'); await updateList(); assert.deepEqual(SENT, []);
        """)

    def test_where_the_check_is(self):
        self.run_page(self.CHECK + r"""
        at('home'); draw(); await press(document.body, 'Check this device'); const d = dialog();
        // What it asks others for is said before the first check.
        assert.match(text(d), /asks the project’s website for a few random names/); assert.deepEqual(SENT, []);
        await run({}, () => press(d, 'Check this device')); assert.match(text(d.querySelector('[role=status]')), /Lookups reach the blocker/); assert.ok(button(d, 'Check again')); d.close();
        // Opened again it starts empty; closed during a check, that one is forgotten.
        press(document.body, 'Check this device'); assert.equal(TR, null); dialog().close();
        const starts = () => SENT.filter(x => x[0] === '/api/check/start').length, polls = await (async () => {
          // Another one starts meanwhile: the first is over without a word, and stops asking.
          const mine = {on: 1, t: 'the next one', x: ''}, r = await run({answer: t => { if (t >= 2000) TR = mine; return {seen: 0} }}); assert.equal(TR, mine); return r.polls })();
        assert.deepEqual(polls, [1000, 2000]); assert.equal(starts(), 2);
        // Nor is a result left for the next person.
        TR = {ok: 1, t: 'x', x: 'y'}; forget(); assert.equal(TR, null);
        // The blocker does one thing at a time: nothing else is asked until it is over, then what is due.
        at('home'); GOT.length = 0; let during = 1; await run({answer: t => { LAST.full = 0; refresh(); during &&= !GOT.some(p => !p.startsWith('/api/check')); return {seen: t < 3000 ? 0 : 6} }}); await flush(); assert.ok(during); assert.equal(hold, 0); assert.ok(GOT.includes('/api/stats'));
        at('home'); await run({answer: () => new TypeError('x')}); assert.equal(hold, 0);
        // Leaving the page meanwhile loses nothing: no question. An upload would be lost.
        const leave = () => { let asked = 0; listeners.beforeunload({preventDefault: () => asked = 1}); return asked }; hold = 2; assert.equal(leave(), 0); hold = 3; assert.equal(leave(), 1); hold = 0;
        const six = {seen: 6}, yes = () => true, r = '192.168.1.1';
        // With two blockers some may go to the other one, as the owner wants it: nothing is to be removed.
        for (const [role, who] of [['main', 'your second blocker'], ['follower', 'the main blocker']])
          for (const [name, o, title, words, kind] of [
            ['all', {answer: () => six}, 'Lookups reach the blocker', /^All 6 test lookups from this browser arrived\.$/, 'ok'],
            ['some', {answer: () => ({seen: 4}), reach: yes}, 'Lookups reach the blocker', `4 of 6 test lookups from this browser arrived. Some lookups may have gone to ${who}. That is fine.`, 'ok'],
            ['also elsewhere', {answer: () => six, reach: i => i === 3}, 'Lookups reach the blocker', `All 6 test lookups from this browser arrived. Some lookups may have gone to ${who}. That is fine.`, 'ok'],
            ['a fetch never ends', {answer: () => six, reach: i => i ? false : null}, 'Lookups reach the blocker', `All 6 test lookups from this browser arrived. Some lookups may have gone to ${who}. That is fine.`, 'ok'],
            ['some, through a router', {answer: () => ({seen: 2, same: 0, via: [r]})}, 'Lookups reach the blocker', /came through 192\.168\.1\.1.*That is fine\.$/, 'ok'],
            ['none', {answer: () => ({seen: 0}), reach: yes}, 'No lookups arrived here', new RegExp(`^They may all have gone to ${who}\\. Check there too\\. If none arrive there either`), ''],
            ['blocking off, also elsewhere', {answer: () => ({...six, blocking: false}), reach: yes}, 'Lookups arrive, but blocking is off', /6 of 6 test lookups arrived\.$/, 'bad'],
            ['no DNS', {answer: () => ({seen: 0}), stats: {dnsRunning: false}}, 'The blocker isn’t answering lookups', /no internet/, 'bad'],
          ]) {
            const id = role + ', ' + name; at('home'); HI = aHist([]); FO = null; GET['/api/follow'] = () => ({role, main: {seen: {ago: 1790, ip: '192.168.1.6', host: 'x'}}}); GET['/api/stats'] = () => { const s = aStats({...o.stats, follow: role}); s.blocklist.entries ??= 5; return s };
            await run(o); assert.equal(TR.t, title, id); typeof words === 'string' ? assert.equal(TR.x, words, id) : assert.match(TR.x, words, id); assert.equal(TR.ok ? 'ok' : TR.bad ? 'bad' : '', kind, id); assert.doesNotMatch(TR.x, /remove|second DNS/i, id);
          }
        // A key alone is no second blocker: no OK, and no plain advice to remove anything either.
        for (const [way, answer] of [['none yet', {role: 'main', main: {seen: null}}], ['long ago', {role: 'main', main: {seen: {ago: 1810}}}], ['refused', 503], ['silent', new TypeError('x')]])
          for (const [name, o, title, words, kind] of [
            ['all', {answer: () => six}, 'Lookups reach the blocker', /^All 6 test lookups from this browser arrived\.$/, 'ok'],
            ['some', {answer: () => ({seen: 4}), reach: yes}, 'Another DNS server may answer too', /^4 of 6 test lookups arrived\. Some went to another DNS server\. If that is your second blocker, all is well\. If you have no other ad blocker, remove the other server/, ''],
            ['also elsewhere', {answer: () => six, reach: i => i === 3}, 'Another DNS server may answer too', /^6 of 6 .*another DNS server as well\. If that is your second blocker/, ''],
            ['a fetch never ends', {answer: () => six, reach: i => i ? false : null}, 'Couldn’t tell for sure', /isn’t clear/, ''],
            ['none', {answer: () => ({seen: 0}), reach: yes}, 'No lookups arrived here', /^If you have a second blocker, they may all have gone there: check there too\. If not, this browser uses another/, ''],
          ]) {
            // What the page knew before doesn't count when it can't be read now.
            const id = way + ', ' + name; at('home'); HI = aHist([]); FO = {role: 'main', main: {seen: {ago: 5}}, at: NOW}; GET['/api/follow'] = () => answer; GET['/api/stats'] = () => { const s = aStats({follow: 'main'}); s.blocklist.entries ??= 5; return s };
            await run(o); assert.equal(TR.t, title, id); assert.match(TR.x, words, id); assert.equal(TR.ok ? 'ok' : TR.bad ? 'bad' : '', kind, id);
          }
        // Its age goes on counting while the page is open.
        S.follow = 'main'; FO = {main: {seen: {ago: 1700}}, at: NOW}; assert.ok(twin()); FO.at = NOW - 200000; assert.equal(twin(), '');
        // Older firmware: no button any more. A session that ended leads to the login.
        at('home'); await run({start: [404, 'not found']}); assert.equal(TR, null); draw(); assert.ok(!button(document.querySelector('#app'), 'Check this device')); st.nochk = 0;
        at('home'); await run({start: [401, '']}); assert.equal(st.ph, 'login'); assert.equal(TR, null);
        at('home'); await run({answer: () => 401}); assert.equal(st.ph, 'login'); assert.equal(TR, null);
        """)

    def test_the_first_steps_end_with_the_check(self):
        self.run_page(self.CHECK + r"""
        const today = ips => () => aHist([], {today: {since: 1, names: true, devicesOn: true, top: [], devices: ips.map(ip => ({ip, n: 3, b: 1}))}});
        const open = () => { at('home'); st.ph = 'check'; CK = {open: 1, a: 1}; TR = null; draw() }, page = () => text(document.body), go = (o, words = 'Check this device') => run(o, () => press(document.body, words));
        GET['/api/stats'] = () => aStats({clients: []}); GET['/api/history'] = today(['192.168.1.31']);
        open(); await go({answer: () => ({seen: 0})}); assert.match(page(), /No lookups arrived/); assert.match(page(), /No other device has asked the blocker yet/); assert.match(page(), /1 of 2 done/);
        // The steps go by the same verdict, and don't undo what two blockers need.
        for (const [role, second, some, seen] of [['none', /Leave the second DNS empty/, /Only some lookups/], ['main', /As the second DNS, enter only the address of your second blocker/, /That is fine/, {ago: 60}], ['main', /Leave the second DNS empty.*Only if you have a second blocker, enter its address there/, /If you have no other ad blocker/, null], ['follower', /As the second DNS, enter only the address of the main blocker/, /That is fine/]]) {
          GET['/api/stats'] = () => aStats({clients: [], follow: role, blocklist: {...aStats().blocklist, entries: 5}}); GET['/api/follow'] = () => ({role, main: {seen}}); open(); S.follow = role; FO = {role, main: {seen}, at: NOW}; CK.open = 0; draw(); assert.match(page(), second); if (/^As/.test(second.source)) assert.doesNotMatch(page(), /Leave the second/);
          open(); S.follow = role; draw(); await go({answer: () => ({seen: 3})}); assert.match(page(), some); assert.equal(!!CK.b, /fine/.test(some.source), role);
        }
        GET['/api/stats'] = () => aStats({clients: []});
        // Others do, this browser doesn't: the router is fine, this device isn't.
        GET['/api/history'] = today(['192.168.1.20', '192.168.1.21']); await go({answer: () => ({seen: 0})}, 'Check again'); assert.match(page(), /2 other devices already ask the blocker/); assert.doesNotMatch(page(), /All set/);
        await go({}, 'Check again'); assert.match(page(), /All set/); assert.match(page(), /Lookups reach the blocker/);
        // No answer about the others: nothing is said about them.
        GET['/api/history'] = () => new TypeError('x'); open(); await go({}); assert.doesNotMatch(page(), /other device/);
        // Without the check in the firmware the others are all there is to go by.
        GET['/api/history'] = today(['192.168.1.20']); open(); await go({start: [404, 'not found']}); assert.match(page(), /Another device already asks/); assert.match(page(), /All set/); st.nochk = 0;
        // Good, then none: that step is open again. Without a result everything stays as it was.
        GET['/api/history'] = today([]); open(); await go({}); assert.match(page(), /All set/); await go({answer: () => 404}, 'Check again'); assert.match(page(), /All set/); await go({start: [0, '']}, 'Check again'); assert.match(page(), /All set/);
        for (const o of [{answer: () => ({seen: 0})}, {answer: () => ({seen: 5})}, {reach: () => null}]) { await go({}, 'Check again'); assert.match(page(), /All set/); await go(o, 'Check again'); assert.match(page(), /1 of 2 done/); assert.ok(button(document.body, 'Skip for now')) }
        // Only this browser uses it (its own DNS setting): the router is still to be told, until another device asks.
        open(); CK.a = 0; await go({}); assert.match(page(), /This device uses the blocker/); assert.match(page(), /One step is left: tell your router/); assert.doesNotMatch(page(), /All set/); await press(document.body, 'Skip for now'); assert.equal(keep('setup'), 'later');
        GET['/api/history'] = today(['192.168.1.20']); open(); CK.a = 0; await go({}); assert.match(page(), /All set/); await press(document.body, 'Open the dashboard'); assert.equal(keep('setup'), 'done');
        // Through another address: that one asks for this browser, so it doesn't count as another device.
        const via = {answer: () => ({seen: 6, same: 0, via: ['192.168.1.1']})}; GET['/api/history'] = today(['192.168.1.1']); open(); CK.a = 0; await go(via);
        assert.match(page(), /This device uses the blocker/); assert.match(page(), /came through 192\.168\.1\.1\. If that is your router, the first step is done/); assert.match(page(), /No other device has asked/); assert.doesNotMatch(page(), /All set|One step is left/);
        GET['/api/history'] = today(['192.168.1.1', '192.168.1.20']); await go(via, 'Check again'); assert.match(page(), /All set/);
        // The router counts as this browser's own way also if only a part came through it, or the check didn't pass.
        GET['/api/history'] = today(['192.168.1.1']);
        for (const o of [{seen: 6, same: 3}, {seen: 4, same: 0}, {seen: 6, same: 0, blocking: false}]) { open(); CK.a = 0; await go({answer: () => ({...o, via: ['192.168.1.1']})}); assert.match(page(), /No other device has asked/); assert.equal(CK.a, 0); assert.doesNotMatch(page(), /All set|came through 192\.168\.1\.1\. If/); await go({answer: () => 404}, 'Check again'); assert.equal(CK.a, 0) }
        // Only one other: it may be the router all the same.
        GET['/api/history'] = today(['192.168.1.20']); open(); await go({}); assert.match(page(), /Another device already asks the blocker\. If that is only your router, do the first step as well/);
        // DNS isn't running: that, and nothing about this browser.
        GET['/api/stats'] = () => aStats({clients: [], dnsRunning: false}); open(); await go({answer: () => ({seen: 0})}); assert.match(page(), /isn’t answering lookups\./); assert.doesNotMatch(page(), /probably uses another DNS server|All set/); GET['/api/stats'] = () => aStats({clients: []});
        // No internet for this device: the same words, and not "all set".
        GET['/api/stats'] = () => aStats({family: {profiles: 1}, clients: [{ip: '192.168.1.31', mac: '', blocked: 0, allowed: 1, profile: 1}]}); GET['/api/profiles'] = () => someProfiles({}, aProfile({state: 'bedtime', bedtime: {untilText: '07:00'}}));
        open(); await go({}); assert.match(page(), /this device has no internet right now\. Its profile is “Kids”\. Bedtime until 7:00 AM\./); assert.doesNotMatch(page(), /All set|This device uses the blocker/); GET['/api/stats'] = () => aStats({clients: []});
        // Paused is not "all set".
        open(); await go({answer: () => ({blocking: false})}); assert.doesNotMatch(page(), /All set/);
        """)

    def test_which_settings_restart_the_blocker(self):
        self.run_page(r"""
        for (const [k, v, restarts] of [['tz', 'GMT0BST', 0], ['log', 3, 0], ['cpu_mhz', 160, 1], ['rb_mode', 'daily', 0], ['blk_ttl', 60, 1], ['up_pri', 'quad9', 1],
          ['up_plain', false, 1], ['up_doh', false, 1], ['pad', true, 1], ['ad', true, 1], ['ff_canary', false, 1], ['icloud', false, 1], ['priv_rev', false, 1]]) {
          at('settings'); ED = {}; edit(k, v); const b = h('button', {}, 'Save');
          reply = () => [200, 'saved']; const p = saveEdits(b); await flush();
          assert.equal(!!dialog(), !!restarts, k);
          if (restarts) { assert.deepEqual(SENT, [], k); await press(dialog(), 'Save and restart'); await flush() }
          await p;
          assert.deepEqual(SENT, [['/api/config', {[k]: typeof v === 'boolean' ? (v ? '1' : '0') : v}]], k);
          if (dialog()) dialog().close();
        }
        """)

    def test_cpu_speed_setting_and_actual_speed(self):
        self.run_page(r"""
        at('settings'); S.cpuMhz = 240; CF.cpu_mhz = 160; CF.led_pin = 48; draw();
        const c = detailsCard(), selects = inside(c, 'select'), s = selects.find(x => x.at['aria-label'] === 'CPU speed');
        assert.equal(selects[selects.indexOf(s) - 1].at['aria-label'], 'Pin of the status light');
        assert.deepEqual(inside(s, 'option').map(o => [o.at.value, text(o)]), [['240', '240 MHz'], ['160', '160 MHz']]);
        assert.match(text(c), /Temperature.*CPU speed240 MHz/);
        assert.doesNotMatch(text(healthCard()), /CPU speed/);
        assert.doesNotMatch(text(settings()), /Power saving/);
        assert.deepEqual(facts().find(x => x && x[0] === 'CPU speed'), ['CPU speed', '240 MHz']);
        delete S.cpuMhz; delete CF.cpu_mhz;
        assert.doesNotMatch(text(detailsCard()), /CPU speed/);
        S.cpuMhz = 240; CF.cpu_mhz = 160;
        s.onchange({target: {value: '240'}});
        assert.equal(ED.cpu_mhz, '240');
        reply = () => [200, 'saved; restarting to apply CPU speed'];
        saveEdits(h('button', {}, 'Save')); await flush();
        assert.deepEqual(SENT, []);
        await press(dialog(), 'Save and restart'); await flush();
        assert.deepEqual(SENT, [['/api/config', {cpu_mhz: '240'}]]);
        """)

    def test_errors_stay_until_they_are_closed(self):
        self.run_page(r"""
        // What a message has started, and whether it still runs after the pointer or the focus went over it.
        const timers = (...a) => { at('home'); quiet(); DONE.clear(); toast(...a); const e = document.querySelectorAll('.tst').at(-1), n = () => [...DONE].map(t => t.ms);
          const first = n(); e.onpointerenter(); const over = n(); e.onpointerleave(); return [first, over, n()] };
        assert.deepEqual(timers('Saved'), [[6000], [], [6000]]);
        assert.deepEqual(timers('Gone', () => 0), [[8000], [], [8000]]);
        assert.deepEqual(timers('Copied', null, 0, 1), [[3000], [], [3000]]);
        for (const small of [0, 1]) assert.deepEqual(timers('It failed', null, 1, small), [[], [], []]);
        // Only closing it, or a later message, takes it away.
        const e = document.querySelectorAll('.tst').at(-1); inside(e, 'button').at(-1).onclick(); assert.deepEqual([...DONE].map(t => t.ms), [260]);
        """)

    def test_while_an_update_is_checked_nothing_restarts(self):
        self.run_page(r"""
        const WAIT = 'the new firmware is still being checked, so nothing was changed; try again in a few minutes';
        const app = () => document.querySelector('#app'), plainly = /The new update is still being checked, so nothing was changed; try again in a few minutes\./;
        // "Names at home", 20 seconds after an update: said in plain words, and the change is still there to be saved.
        at('settings'); ED = {}; quiet(); edit('priv_rev', false); reply = () => [409, WAIT];
        let p = saveEdits(h('button', {}, 'Save')); await flush(); await press(dialog(), 'Save and restart'); await flush(); await p;
        assert.match(said(), plainly); assert.deepEqual(ED, {priv_rev: false}); assert.equal(st.ph, 'in'); assert.ok(!dialog());
        draw(); assert.match(text(app()), /You have unsaved changes\./);
        reply = () => [200, 'saved; restarting to apply DNS settings'];
        p = saveEdits(h('button', {}, 'Save')); await flush(); await press(dialog(), 'Save and restart'); await flush(); await p; assert.equal(st.ph, 'rst');
        // The other questions stay open, with the reason.
        for (const [open, yes] of [[() => restart('rs'), 'Restart'], [() => changeWifi('w'), 'Forget this Wi-Fi'], [FIX.storage_unreadable, 'Restart and erase']]) {
          if (dialog()) dialog().close(); at('settings'); ED = {}; quiet(); draw(); reply = () => [409, WAIT];
          open(); await press(dialog(), yes); await flush(); assert.match(said(), plainly); assert.ok(dialog(), yes); assert.equal(st.ph, 'in');
        }
        dialog().close();
        // What Home says meanwhile, and after a restart that came too early.
        const home = o => { at('home'); tabKeep('upd', JSON.stringify({from: '1.1.0', to: S.version, ...o.u})); HL = {issues: [], ...o.h}; return text(updateNote()) };
        assert.match(home({h: {otaPending: true}}), /goes back to 1\.1\.0 by itself if something is wrong\. Don’t unplug it now\. Changes that need a restart have to wait/);
        assert.match(home({u: {to: '9.9.9'}, h: {otaRolledBack: true}}), /9\.9\.9 didn’t pass its check, or the blocker restarted or lost power before/);
        """)

    def test_the_same_name_again_does_not_restart(self):
        self.run_page(r"""
        for (const [v, sent] of [['s3adblock', 0], ['s3adblock.local', 0], ['box', 1], ['-box', 0]]) {
          at('settings'); rename('n'); const D = dialog(), F = inside(D, 'form')[0]; F.elements.hn.value = v;
          await F.onsubmit({preventDefault() {}, currentTarget: F, submitter: button(D, 'Save and restart')});
          assert.deepEqual(SENT, sent ? [['/api/config', {hostname: v}]] : [], v); D.close(); D.remove();
        }
        """)

    def test_the_author_link(self):
        self.run_page(r"""
        at('settings'); draw(); const all = () => document.querySelectorAll('a').filter(a => /denzilrodrigues/.test(a.at.href));
        assert.equal(all().length, 1); const a = all()[0];
        assert.deepEqual([text(a.parentElement), text(a), a.at.href, a.at.target, a.at.rel],
          ['Built by Denzil Rodrigues. Blocklists: HaGeZi (GPL-3.0) and StevenBlack (MIT)', 'Denzil Rodrigues', 'https://denzilrodrigues.dev/?ref=gh-esp32-s3-adblock', '_blank', 'noopener noreferrer']);
        for (const v of ['home', 'activity', 'devices', 'blocking']) { at(v); draw(); assert.equal(all().length, 0, v) }
        """)

    def test_the_address_dialog(self):
        self.run_page(r"""
        const field = (d, k) => inside(d, 'input').find(i => i.id === k), F = d => inside(d, 'form')[0];
        const save1 = d => F(d).onsubmit({preventDefault() {}, currentTarget: F(d), submitter: button(d, 'Save and restart')});
        at('settings'); address('ad'); let d = dialog();
        press(d, 'Always the same');
        field(d, 'ia').value = '192.168.1.99';
        press(d, 'The router'); assert.ok(!field(d, 'ia')); press(d, 'Always the same');
        assert.equal(field(d, 'ia').value, '192.168.1.99');  // still there
        assert.match(text(d), /Locked out\? Hold BOOT .*10 seconds.*Wi-Fi and password again; at the end, press BOOT once.*fixed address goes too/);
        field(d, 'ig').value = '192.168.1.300'; await save1(d); assert.deepEqual(SENT, []);
        field(d, 'ig').value = '192.168.1.1';
        for (const [t, k] of [['Router address: enter numbers like 192.168.1.1.', 'ig'], ['Subnet mask: enter numbers like 255.255.255.0.', 'is'], ['static IP: no router answers at 192.168.1.1', 'ig'], ['static IP: the gateway must be in the same subnet', 'ig'],
          ['static IP: the subnet mask is not valid', 'is'], ['static IP: use a private address', 'ia']]) {
          reply = () => [400, t]; await save1(d); assert.equal(document.activeElement.id, k, t);
        }
        SENT = []; reply = () => [200, 'saved; restarting. Log in at http://192.168.1.99 within 10 minutes to keep the new address']; await save1(d);
        assert.deepEqual(SENT, [['/api/config', {ip_mode: 'static', ip_addr: '192.168.1.99', ip_gw: '192.168.1.1', ip_mask: '255.255.255.0'}]]);
        assert.ok(!dialog()); assert.deepEqual([st.ph, RB.trial, RB.to], ['rst', true, 'http://192.168.1.99']);
        at('settings'); address('ad'); await save1(dialog()); assert.deepEqual(SENT, []);  // nothing changed
        """)

    def test_whats_new_shows_what_this_blocker_does_not_have_yet(self):
        self.run_page(r"""
        const v = (version, ...t) => ({version, date: '2027-02-01', text: t}), url = 'https://u.example/changes.json';
        const all = [v('1.10.0', 'ten'), v('1.3.0', 'three **bold** <b>x</b>', ['one **b**', 'two'], {h: 'Fixed'}), v('1.2.0', 'mine'), v('1.1.0', 'ancient')];
        const open = async (state, answer) => { at('settings'); UP = {state, version: '1.10.0', release: 'https://x.example/r'};
          GET[url] = () => answer; await whatsNew(); return dialog() };
        for (const state of ['new', 'cable']) { const t = text(await open(state, {versions: all}));
          assert.match(t, /Version 1\.10\.0.*ten.*Version 1\.3\.0.*three bold <b>x<\/b>.*one b.*two.*Fixed/s); assert.doesNotMatch(t, /mine|ancient|\*\*|right now/) }
        let t = text(await open('latest', {versions: all})); assert.match(t, /Version 1\.2\.0.*mine/s); assert.doesNotMatch(t, /ten|three|ancient/);
        // No notes for this one, no file, or one that isn't what it should be: the way to GitHub stays.
        for (const bad of [404, {versions: []}, {}, {versions: [{}]}, {versions: 7}, {versions: [v('1.3.0', 5)]}, {versions: [v('1.3.0', null)]},
          {versions: [{version: '1.3.0', date: 'x', text: ['a']}]}, {versions: [{version: '1.3.0', date: '2027-02-01'}]}, {versions: [v('1.3.0', [{}])]}]) {
          const d = await open('new', bad); assert.match(text(d), /can’t be shown here right now.*GitHub.*Close/s, JSON.stringify(bad));
          assert.equal($('a', d).getAttribute('href'), 'https://x.example/r');
        }
        // The same button whether there is an update or not, readable on the filled card.
        for (const state of ['new', 'latest', 'cable']) { at('settings'); UP = {state, version: '1.10.0', release: 'https://x.example/r'};
          const b = $('[data-k=wn]', updateCard()); assert.equal(text(b), 'What’s new'); assert.match(b.getAttribute('class'), /gh1/) }
        const d = await open('latest', {versions: all}); assert.equal($('a', d).getAttribute('rel'), 'noopener noreferrer');
        assert.equal($('.wn', d).getAttribute('tabindex'), '0'); assert.equal(text($('b', await open('new', {versions: all}))), 'bold');
        // The session ended or another page was opened while it was loading: no sheet over it.
        for (const answer of [{versions: all}, 404]) for (const leave of [() => { S = null }, () => { st.v = 'home' }]) {
          at('settings'); UP = {state: 'new', version: '1.3.0', release: 'https://x.example/r'}; const before = $$('dialog').length;
          let go; GET[url] = () => new Promise(r => go = () => r(answer)); const w = whatsNew(); await flush(); leave(); go(); await w;
          assert.equal($$('dialog').length, before);
        }
        // Without an answer about updates there is nothing to point to.
        at('settings'); UP = {state: 'failed'}; assert.doesNotMatch(text(updateCard()), /What’s new/);
        """)

    def test_which_updates_are_offered(self):
        self.run_page(r"""
        const good = {version: '1.3.0', firmware: 'f.bin', size: 1500000, sha256: 'a'.repeat(64), release: 'https://x.example/'};
        for (const [o, state] of [[{}, 'new'], [{version: '1.2.0'}, 'latest'], [{version: '1.1.9'}, 'latest'], [{version: '1.10.0'}, 'new'],
          [{minUpdateFrom: '1.2.0'}, 'new'], [{minUpdateFrom: '1.0.0'}, 'new'], [{minUpdateFrom: '1.2.1'}, 'cable'], [{schema: 2}, 'cable'],
          [{schema: 1}, 'new'], [{sha256: ''}, 'failed'], [{sha256: undefined}, 'failed'], [{size: 0}, 'failed'], [{size: 5e6}, 'failed'],
          [{firmware: ''}, 'failed'], [{version: 'x'}, 'failed']]) {
          at('settings'); GET['https://u.example/update.json'] = () => ({...good, ...o});
          await checkUpdate(); assert.equal(UP.state, state, JSON.stringify(o));
        }
        GET['https://u.example/update.json'] = () => 404; await checkUpdate(); assert.equal(UP.state, 'failed');
        GET['https://u.example/update.json'] = () => ({...good, release: 'javascript:1'}); await checkUpdate(); assert.equal(UP.release, '');
        """)

    def test_a_firmware_file_is_only_sent_after_a_question(self):
        self.run_page(r"""
        const image = new Uint8Array(40); image[0] = 0xe9; image.set([0x32, 0x54, 0xcd, 0xab], 32);
        const file = (name, b = image) => new File([b], name);
        const pick1 = async f => { at('settings'); const [i] = fileBtn('Use a file', '', 'uf'); i.onchange({target: {files: [f], value: 'x'}}); await flush() };
        await pick1(file('firmware-esp32s3-v1.3.0.bin'));
        assert.deepEqual(SENT, []); assert.match(text(dialog()), /Install version 1\.3\.0\?.*firmware-esp32s3-v1\.3\.0\.bin.*restarts/);
        assert.doesNotMatch(text(dialog()), /older/); press(dialog(), 'Cancel'); assert.deepEqual(SENT, []);
        await pick1(file('firmware-esp32s3-v1.1.0.bin')); assert.match(text(dialog()), /older than 1\.2\.0/); dialog().close();
        await pick1(file('firmware.bin')); assert.match(text(dialog()), /Install this file\?.*doesn’t say which version/);
        press(dialog(), 'Install'); await flush(); assert.deepEqual(SENT, [['/api/firmware', 'file']]); assert.equal(st.ph, 'rst');
        await pick1(file('factory.bin', new Uint8Array(40))); assert.deepEqual(SENT, []); assert.ok(!dialog()); assert.equal(st.ph, 'refused');
        """)

    # A firmware file as the project signs it: 128 bytes at the end, with the target, the version and a mark.
    SIGNED = r"""
        const image = (n = 400) => { const b = new Uint8Array(n); b[0] = 0xe9; b.set([0x32, 0x54, 0xcd, 0xab], 32); return b };
        const put = (b, at, s) => b.set([...s].map(c => c.charCodeAt(0)), at);
        const signed = (v, mark = 'S3ADBLOCK-SIG-1\n') => { const b = image(), o = b.length - 128; put(b, o, 'esp32s3'); put(b, o + 16, v); put(b, o + 112, mark); return b };
        const pick1 = async (name, b, s = {signedUpdates: true}) => { if (dialog()) dialog().close(); quiet(); at('settings'); Object.assign(S, s); const [i] = fileBtn('Use a file', '', 'uf');
          i.onchange({target: {files: [new File([b], name)], value: 'x'}}); await flush(); return dialog() ? text(dialog()) : '' };
        const go1 = async word => { press(dialog(), word); await flush(); return SENT.map(x => x[0]) };
        const NOSIG = "This file isn't signed by the project. Nothing changed.", BADSIG = "The signature doesn't match: the file was changed, or somebody else signed it. Nothing changed.";
    """

    def test_a_signed_file_says_itself_which_version_it_is(self):
        self.run_page(self.SIGNED + r"""
        // Same or newer: today's question, by the version in the file and not the one in its name.
        for (const v of ['1.2.0', '1.3.0', '1.10.0']) {
          const t = await pick1('firmware-v9.9.9.bin', signed(v)); assert.ok(t.startsWith(`Install version ${v}?`), t); assert.doesNotMatch(t, /older|isn’t from/);
          assert.deepEqual(await go1('Install'), ['/api/firmware']);
        }
        let t = await pick1('firmware-v9.9.9.bin', signed('1.1.0')); assert.match(t, /Install version 1\.1\.0\?.*older than 1\.2\.0, which you have now/);
        assert.deepEqual(await go1('Install'), ['/api/firmware?allow=older']);
        // A later kind of signature: not "unsigned", and nobody knows its version. The blocker answers.
        for (const mark of ['S3ADBLOCK-SIG-2\n', 'S3ADBLOCK-SIG-10']) {
          t = await pick1('firmware-v1.0.0.bin', signed('1.0.0', mark)); assert.match(t, /^Install this file\?/); assert.doesNotMatch(t, /older|isn’t from|1\.0\.0\?/);
          assert.deepEqual(await go1('Install'), ['/api/firmware']);
        }
        t = await pick1('a.bin', signed('rubbish')); assert.match(t, /^Install this file\?.*doesn’t say which version/);
        """)

    def test_a_file_without_the_signature_needs_its_own_answer(self):
        self.run_page(self.SIGNED + r"""
        for (const b of [image(), image(40), signed('1.3.0', 'S3ADBLOCK-SIG-\n'), signed('1.3.0', 'x3ADBLOCK-SIG-1\n')]) {
          const t = await pick1('mine.bin', b); assert.match(t, /^Install a file that isn’t from the project\?mine\.bin has no signature of the project\. That is normal for a version you built yourself, and for 0\.10\.0 or older\..*it was changed, so don’t install it.*lookups and passwords/);
          assert.equal(text(document.activeElement), 'Cancel'); assert.ok(!button(dialog(), 'Install') || text(button(dialog(), 'Install')) === 'Install anyway');
          press(dialog(), 'Cancel'); await flush(); assert.deepEqual(SENT, []);
        }
        await pick1('mine.bin', image()); assert.deepEqual(await go1('Install anyway'), ['/api/firmware?allow=unsigned']);
        // Never remembered.
        assert.match(await pick1('mine.bin', image()), /isn’t from the project/); dialog().close();
        // A blocker without keys, or one that says nothing about them, takes any file: no question about it.
        for (const s of [{signedUpdates: false}, {}]) { assert.match(await pick1('firmware-v1.1.0.bin', image(), s), /^Install version 1\.1\.0\?.*older than 1\.2\.0/); assert.deepEqual(await go1('Install'), ['/api/firmware']) }
        """)

    def test_what_is_offered_after_a_refused_file(self):
        self.run_page(self.SIGNED + r"""
        const shown1 = () => text(G.refused());
        await pick1('new.bin', signed('1.3.0')); reply = () => [400, BADSIG]; await go1('Install'); assert.equal(st.ph, 'refused');
        assert.match(shown1(), /The signature doesn't match: the file was changed, or somebody else signed it\.(?! Nothing)/); assert.ok(button(G.refused(), 'Choose another file'));
        press(button(G.refused(), 'Install anyway')); let t = text(dialog());
        assert.match(t, /^Install a file that isn’t from the project\?new\.bin was changed or signed by somebody else\./); assert.match(t, /A release from before the project changed its key looks like this too: take it from the release page only\./); assert.doesNotMatch(t, /has no signature/); assert.equal(text(document.activeElement), 'Cancel');
        SENT = []; reply = () => [200, 'ok']; assert.deepEqual(await go1('Install anyway'), ['/api/firmware?allow=unsigned']);
        // Another board: no way around it. Nor for the other answers.
        for (const [a, words] of [['This file is for another kind of board. Nothing changed.', /another kind of board\. Choose the file for your board\./], ['This version is older than the one you have. Nothing changed.', /older/],
          ["This file is made for a newer version: this one can't check its signature. Nothing changed.", /made for a newer version/], [NOSIG, /isn't signed by the project/]]) {
          await pick1('new.bin', signed('1.3.0')); reply = () => [400, a]; await go1('Install'); assert.match(shown1(), words); assert.ok(!button(G.refused(), 'Install anyway'), a);
        }
        // It couldn't be checked: that says nothing about the file, so there is no question, only another try.
        await pick1('new.bin', signed('1.3.0')); reply = () => [507, "The signature couldn't be checked, probably because memory is short. Nothing changed; try again."]; await go1('Install'); assert.match(shown1(), /couldn't be checked.*try again\./); assert.ok(!button(G.refused(), 'Install anyway')); assert.ok(button(G.refused(), 'Choose another file'));
        // Somebody chose to install it anyway, and it is still refused: not the same question again.
        await pick1('mine.bin', image()); reply = () => [400, BADSIG]; await go1('Install anyway'); assert.ok(!button(G.refused(), 'Install anyway'));
        """)

    def test_a_download_never_gets_around_the_signature(self):
        self.run_page(self.SIGNED + r"""
        const NOCHECK = "The signature couldn't be checked, probably because memory is short. Nothing changed; try again.";
        for (const [code, a] of [[400, NOSIG], [400, BADSIG], [507, NOCHECK]]) {
          at('settings'); S.signedUpdates = true; const b = image(); UP = {state: 'new', version: '1.3.0', firmware: 'f.bin', size: b.length, sha256: sha256(b)}; reply = () => [code, a];
          const was = globalThis.fetch; globalThis.fetch = async p => { let n = 0; return {ok: true, body: {getReader: () => ({read: async () => n++ ? {done: true} : {done: false, value: b}, cancel: async () => 0})}} };
          await fetchUpdate(); globalThis.fetch = was; await flush();
          assert.deepEqual(SENT.map(x => x[0]), ['/api/firmware']); assert.equal(st.ph, 'refused');
          assert.match(text(G.refused()), /Nothing changedYour current version.*((signed it|by the project)\. Try again later\.|couldn't be checked.*try again\.)/);
          for (const w of ['Install anyway', 'Choose another file']) assert.ok(!button(G.refused(), w), w); assert.ok(button(G.refused(), 'Back to the dashboard'));
        }
        """)

    def test_the_update_card_about_signatures_and_steps_in_between(self):
        self.run_page(r"""
        const card1 = (u, s) => { at('settings'); UP = u; Object.assign(S, s); return text(updateCard()) };
        assert.match(card1({state: 'latest'}, {signedUpdates: false}), /built without signing keys, so it can’t check who made an update/);
        for (const s of [{signedUpdates: true}, {}]) assert.doesNotMatch(card1({state: 'latest'}, s), /signing keys/);
        const t = card1({state: 'cable', version: '3.0.0', release: 'https://x.example/'}); assert.match(t, /Version 3\.0\.0 is out, but it can’t be installed directly from 1\.2\.0\. What’s new says what to do\./); assert.doesNotMatch(t, /cable/);
        """)

    BOX = r"""
        const page = () => document.querySelector('#app'), cardOf = t => inside(page(), 'section').find(c => inside(c, 'h2').some(x => text(x) === t));
        const show1 = (c = {}, s = {}) => { if (dialog()) dialog().close(); quiet(); at('settings'); ED = {}; Object.assign(CF, c); Object.assign(S, s); draw() };
        const tap = l => { const b = inside(dialog() || page(), 'button').find(x => x.at['aria-label'] === l); assert.ok(b, l); return press(b) };
        const choose = (l, v) => inside(page(), 'select').find(x => x.at['aria-label'] === l).onchange({target: {value: v}});
    """

    def test_the_button_on_the_blocker(self):
        self.run_page(self.BOX + r"""
        const C = {btn_pause: false, led: 'off', led_pin: 48};
        show1(C); assert.match(text(cardOf('Button and light')), /Pause with the button/);
        tap('Pause with the button'); assert.deepEqual(SENT, []);
        assert.match(text(dialog()), /Anyone who can touch the blocker.*everyone.*5 minutes.*sites you blocked yourself.*Profiles, bedtimes and paused devices.*double press.*first 10 seconds.*blocklist is updated.*6 pauses in 10 minutes/);
        GET['/api/config'] = () => aConfig({...C, btn_pause: true}); press(dialog(), 'Turn on'); await flush(); assert.deepEqual(SENT, [['/api/config', {btn_pause: 1}]]); assert.equal(CF.btn_pause, true); assert.ok(!dialog());
        const t = text(cardOf('Button and light')); assert.match(t, /short press.*BOOT.*5 minutes.*Press again to end any pause/); assert.match(t, /10 seconds.*resets/); assert.doesNotMatch(t, /double press/);
        // Off needs no question: that takes nothing away.
        SENT = []; tap('Pause with the button'); await flush(); assert.ok(!dialog()); assert.deepEqual(SENT, [['/api/config', {btn_pause: 0}]]);
        // Refused: it stays as it was.
        show1(C); GET['/api/config'] = () => aConfig(C); reply = () => [400, 'This setting can only be on (1) or off (0).']; tap('Pause with the button'); press(dialog(), 'Turn on'); await flush(); assert.equal(CF.btn_pause, false); assert.match(said(), /only be on/);
        // An older blocker doesn't have it.
        show1({}); assert.ok(!cardOf('Button and light')); assert.doesNotMatch(text(page()), /Pin of the status light/);
        """)

    def test_the_status_light(self):
        self.run_page(self.BOX + r"""
        const C = {btn_pause: false, led: 'off', led_pin: 48}, words = o => { show1({...C, ...o}); return text(cardOf('Button and light')) };
        assert.doesNotMatch(words({}), /blinking/); assert.match(words({led: 'always'}), /Steady green: all is well\. Slow yellow blinking: paused\. Quick red blinking: a problem/);
        assert.match(words({led: 'problems'}), /Quick red blinking: a problem.*Otherwise it is dark, also while paused/); assert.doesNotMatch(words({led: 'problems'}), /green: all/);
        for (const led of ['problems', 'always']) assert.match(words({led}), /Not every board has this light.*other pin under Technical details.*go by the rhythm/);
        show1(C); choose('Status light', 'always'); await flush(); assert.deepEqual(SENT, [['/api/config', {led: 'always'}]]); assert.ok(!dirty());
        // The pin is a detail, and waits for "Save" like the others there. No restart.
        show1(C); choose('Pin of the status light', '38'); assert.deepEqual(ED, {led_pin: '38'}); SENT = []; await saveEdits(h('button', {}, 'Save')); await flush(); assert.ok(!dialog()); assert.deepEqual(SENT.map(x => x[0]), ['/api/config']);
        """)

    def test_the_wifi_signal_and_the_access_point(self):
        self.run_page(self.BOX + r"""
        for (const [rssi, weak, word] of [[-50, false, 'Strong'], [-60, false, 'Strong'], [-61, false, 'Good'], [-70, false, 'Good'], [-71, false, 'Fair'], [-85, false, 'Fair'], [-78, true, 'Weak']]) {
          show1({}, {rssi, wifi: {bssid: '02:00:5e:10:00:01', channel: 6, weak}}); assert.match(text(healthCard()), new RegExp('Wi-Fi signal' + word), rssi + word);
          assert.equal(/restart.*strongest/i.test(text(cardOf('Network'))), weak);
        }
        // An older blocker: by the number alone.
        show1({}, {rssi: -85}); assert.match(text(healthCard()), /Wi-Fi signalWeak/);
        show1({}, {rssi: -50, wifi: {bssid: '02:00:5e:10:00:01', channel: 6, weak: false}}); const D = inside(page(), 'details')[0];
        assert.match(text(D), /Access point02:00:5e:10:00:01, channel 6/); assert.match(text(D), /repeater without internet can be the strongest access point\. Switch it off, then restart the blocker/);
        // It can tell where somebody lives: only there, never in what is copied for a report.
        assert.equal(text(page()).split('02:00:5e').length, 2); assert.doesNotMatch(JSON.stringify(facts()), /02:00:5e/);
        document.execCommand = () => false; support(); assert.doesNotMatch(text(dialog()), /02:00:5e/); dialog().close();
        show1({}, {wifi: {bssid: '', channel: 0, weak: false}}); assert.doesNotMatch(text(page()), /Access point0|channel 0/);
        assert.match(issWords('wifi_weak').join(' '), /closer to the router or an access point, then restart it/);
        """)

    KEY = BOX + r"""
        const K = 'ab_0123456789abcdef0123456789abcdef01234567', row1 = () => inside(cardOf('Access and setup'), 'li').find(x => /^Read-only key/.test(text(x)));
        const kept = () => JSON.stringify([ED, CF, st, SENT, GOT, {...localStorage}, {...sessionStorage}, location.hash, page() && text(page()), WY, U]);
    """

    def test_the_read_only_key_is_shown_once(self):
        self.run_page(self.KEY + r"""
        show1({key: false, key_used: -1}); assert.match(text(row1()), /Home Assistant/); tap('Create a read-only key');
        assert.match(text(dialog()), /Prometheus.*totals.*can’t change anything.*pause/); assert.equal(inside(dialog(), 'a')[0].at.href, 'https://github.com/denzilrdz/esp32-s3-adblock/blob/main/docs/HOME_ASSISTANT.md'); assert.deepEqual(SENT, []);
        reply = () => [200, JSON.stringify({key: K})]; GET['/api/config'] = () => aConfig({key: true, key_used: -1}); press(dialog(), 'Create key'); await flush(); assert.deepEqual(SENT, [['/api/key/new', {}]]);
        const D = dialog(), field = inside(D, 'textarea')[0]; assert.equal(text(field), K); assert.equal(field.at.autocomplete, 'off'); assert.match(text(D), /only now/); assert.ok(!kept().includes(K));
        // Copied without the clipboard API, which plain http doesn't have.
        let got = ''; document.execCommand = () => { got = text(document.querySelectorAll('textarea').at(-1)); return true };
        // Closing it before asks once.
        press(D, 'Done'); assert.match(text(dialog()), /Close without copying\?.*shown again/); press(dialog(), 'Keep it open'); assert.ok(D.open);
        press(D, 'Copy'); assert.equal(got, K); assert.match(said(), /Copied/); press(D, 'Done'); assert.ok(!D.open); assert.ok(!kept().includes(K)); D.remove(); assert.ok(!text(document.body).includes(K));
        assert.match(text(row1()), /Not used since the last start/); assert.doesNotMatch(text(row1()), /never/i);
        """)

    def test_the_key_goes_with_the_session_and_when_copying_fails(self):
        self.run_page(self.KEY + r"""
        show1({key: false, key_used: -1}); tap('Create a read-only key'); reply = () => [200, JSON.stringify({key: K})]; press(dialog(), 'Create key'); await flush();
        document.execCommand = () => false; const D = dialog(); press(D, 'Copy'); // On a small screen a message would lie over the key: it is said in the dialog.
        assert.equal(said(), ''); const how = inside(D, 'p').find(p => p.at.role === 'status'); assert.match(text(how), /Select the key and copy it/);
        signedOut(); assert.ok(!D.open); assert.ok(!st.dlg); assert.ok(!kept().includes(K)); D.remove();
        // Two at once, or no room: said, and no key on the page.
        for (const [a, words] of [[[409, 'there is a key already; a new one replaces it'], /There is a key already/], [[507, 'not saved: storage is full or failing'], /storage is full/], [[200, '{}'], /didn’t answer/], [[200, 'x'], /didn’t answer/]]) {
          show1({key: false, key_used: -1}); tap('Create a read-only key'); reply = () => a; press(dialog(), 'Create key'); await flush(); assert.match(said(), words); assert.equal(inside(document.body, 'textarea').length, 0);
        }
        """)

    def test_replacing_and_removing_the_key_ask_first(self):
        self.run_page(self.KEY + r"""
        const C = {key: true, key_used: 61}; GET['/api/config'] = () => aConfig(C);
        for (const [s, words] of [[-1, /Not used since the last start/], [0, /Last used less than a minute ago/], [61, /Last used 1 minute ago/], [7200, /Last used 2 hours ago/]]) { show1({key: true, key_used: s}); assert.match(text(row1()), words, String(s)) }
        show1(C); tap('Manage the read-only key'); assert.match(text(dialog()), /stays.*password.*10 seconds/s);
        press(dialog(), 'Replace'); assert.deepEqual(SENT, []); assert.match(text(dialog()), /Replace the key\?.*no more numbers until they have the new one/); reply = () => [200, JSON.stringify({key: K})];
        await press(dialog(), 'Replace key'); await flush(); assert.deepEqual(SENT, [['/api/key/new', {replace: 1}]]); assert.equal(text(inside(dialog(), 'textarea')[0]), K); assert.equal(document.querySelectorAll('dialog').filter(d => d.open).length, 1); dialog().close();
        show1(C); tap('Manage the read-only key'); press(dialog(), 'Remove'); assert.deepEqual(SENT, []); assert.match(text(dialog()), /Remove the key\?.*no more numbers/); GET['/api/config'] = () => aConfig({key: false, key_used: -1}); reply = () => [200, 'key removed'];
        await press(dialog(), 'Remove key'); await flush(); assert.deepEqual(SENT, [['/api/key/remove', {}]]); assert.ok(!document.querySelectorAll('dialog').some(d => d.open)); assert.match(text(row1()), /Create/);
        show1(C); tap('Manage the read-only key'); press(dialog(), 'Remove'); GET['/api/config'] = () => aConfig(C); reply = () => [507, 'not removed: storage is full or failing; the key still works']; await press(dialog(), 'Remove key'); await flush(); assert.match(said(), /the key still works/); assert.equal(CF.key, true);
        // Who changes the password because somebody knows it has to know that the key stays.
        for (const key of [true, false]) { show1({key, key_used: -1}); password('pw'); assert.equal(/keys for other programs.*replace it too/i.test(text(dialog())), key) }
        show1({}); assert.ok(!row1());
        """)

    def test_the_pause_key_is_a_key_of_its_own(self):
        self.run_page(self.KEY + r"""
        const P = 'ap_0123456789abcdef0123456789abcdef01234567', N = {key: false, key_used: -1, pause_key: false, pause_key_used: -1}, row2 = () => inside(cardOf('Access and setup'), 'li').find(x => /^Pause key/.test(text(x)));
        show1(N); assert.match(text(row2()), /Pauses blocking from Home Assistant/); tap('Create a pause key'); let D = dialog();
        assert.match(text(D), /24 hours at most.*see and change nothing else.*Bedtimes and limits of profiles stay on/); assert.doesNotMatch(text(D), /this blocker only/); assert.deepEqual(SENT, []);
        reply = () => [200, JSON.stringify({key: P})]; GET['/api/config'] = () => aConfig({...N, pause_key: true}); press(D, 'Create key'); await flush(); assert.deepEqual(SENT, [['/api/key/pause/new', {}]]);
        D = dialog(); assert.equal(text(inside(D, 'textarea')[0]), P); assert.match(text(D), /Your pause key.*only now.*pauses blocking/); assert.ok(!kept().includes(P)); assert.equal(CF.key, false); assert.match(text(row1()), /Create/);
        document.execCommand = () => true; press(D, 'Copy'); press(D, 'Done'); assert.ok(!D.open); D.remove(); assert.ok(!text(document.body).includes(P)); assert.match(text(row2()), /Not used since the last start/);
        // Replaced and removed without touching the other one.
        const C = {...N, key: true, pause_key: true, pause_key_used: 61}; GET['/api/config'] = () => aConfig(C); show1(C); assert.match(text(row2()), /Last used 1 minute ago/); tap('Manage the pause key'); assert.match(text(dialog()), /stays.*password.*10 seconds/s);
        press(dialog(), 'Replace'); assert.match(text(dialog()), /can’t pause blocking any more until they have the new one/); reply = () => [200, JSON.stringify({key: P})]; await press(dialog(), 'Replace key'); await flush(); assert.deepEqual(SENT, [['/api/key/pause/new', {replace: 1}]]); dialog().close();
        show1(C); tap('Manage the pause key'); press(dialog(), 'Replace'); assert.match(text(dialog()), /Replace the key\?.*new one\. A running pause goes on/); for (const d of document.querySelectorAll('dialog')) d.remove();
        show1(C); tap('Manage the pause key'); press(dialog(), 'Remove'); assert.match(text(dialog()), /running pause goes on/); GET['/api/config'] = () => aConfig({...C, pause_key: false}); reply = () => [200, 'key removed']; await press(dialog(), 'Remove key'); await flush(); assert.deepEqual(SENT, [['/api/key/pause/remove', {}]]); assert.match(text(row2()), /Create/); assert.match(text(row1()), /Manage/);
        // With two blockers it is said that a pause counts for one.
        show1(N, {follow: 'main'}); tap('Create a pause key'); assert.match(text(dialog()), /counts for this blocker only.*key of its own/); dialog().close();
        for (const [o, said1] of [[{pause_key: true}, true], [{key: true, pause_key: true}, true], [{}, false]]) { show1({...N, ...o}); password('pw'); assert.equal(/Keys for other programs stay valid.*replace it too/.test(text(dialog())), said1); dialog().close() }
        show1({key: true, key_used: -1}); assert.ok(!row2()); // firmware without it
        """)

    def test_disguised_trackers_and_names_that_point_home(self):
        self.run_page(self.BOX + r"""
        const C = {cname: true, rebind: false}; show1(C, {dns: {...aStats().dns, disguised: 12, rebind: 0}}); let t = text(cardOf('Protection'));
        assert.match(t, /Block disguised trackers.*hide a tracker behind a name of their own/); assert.match(t, /12 stopped since the last start/); assert.match(t, /allow its name under Activity/); assert.match(t, /Refuse names that point into your home/);
        tap('Block disguised trackers'); await flush(); assert.deepEqual(SENT, [['/api/config', {cname: 0}]]); assert.match(said(), /Undo/);
        // What stops working is said before it is on.
        show1(C); tap('Refuse names that point into your home'); assert.deepEqual(SENT, []); assert.match(text(dialog()), /home server with a public name, fritz\.box, and some programs.*Dropbox or MEGA, stop working until you allow their names.*nas\.home.*Plex.*QuickConnect go on working.*Sites you allow aren’t checked.*Pausing.*doesn’t/);
        press(dialog(), 'Turn on'); await flush(); assert.deepEqual(SENT, [['/api/config', {rebind: 1}]]);
        show1({...C, rebind: true}); tap('Refuse names that point into your home'); await flush(); assert.deepEqual(SENT, [['/api/config', {rebind: 0}]]);
        show1({}); assert.ok(!cardOf('Protection'));
        """)

    def test_a_setting_that_holds_at_once_shows_what_the_blocker_has(self):
        self.run_page(self.BOX + r"""
        const C = {cname: true, rebind: false, led: 'off', led_pin: 48, btn_pause: false}, N = 'Block disguised trackers', on1 = () => inside(page(), 'button').find(x => x.at['aria-label'] === N).at['aria-checked'];
        // Saved, but the answer got lost.
        show1(C); GET['/api/config'] = () => aConfig({...C, cname: false}); reply = () => [0, '']; tap(N); await flush(); assert.equal(SENT.length, 1); assert.equal(CF.cname, false); assert.equal(on1(), 'false'); assert.match(said(), /didn’t answer/);
        // Refused, and tapped twice: one change goes out, and the switch shows what holds.
        show1(C); GET['/api/config'] = () => aConfig(C); reply = () => [507, 'not saved: storage is full or failing']; tap(N); tap(N); await flush(); assert.deepEqual(SENT, [['/api/config', {cname: 0}]]); assert.equal(CF.cname, true); assert.equal(on1(), 'true');
        // Another one meanwhile isn't sent either, and that is said. Afterwards all work again.
        show1(C); let go; reply = async () => (await new Promise(r => (go = r)), [200, 'saved']); tap(N); await flush(); choose('Status light', 'always'); await flush(); assert.equal(SENT.length, 1); assert.equal(CF.led, 'off'); assert.match(said(), /still being saved/);
        GET['/api/config'] = () => aConfig({...C, cname: false}); go(); await flush(); reply = () => [200, 'saved']; choose('Status light', 'always'); await flush(); assert.equal(SENT.length, 2);
        // The session ended: nothing breaks, and the next one can change things.
        show1(C); reply = () => [401, 'no']; tap(N); await flush(); assert.equal(st.ph, 'login'); assert.equal(SAVING, 0);
        """)

    def test_a_key_is_shown_before_anything_else_is_read(self):
        self.run_page(self.KEY + r"""
        show1({key: false, key_used: -1}); let go; GET['/api/stats'] = () => new Promise(r => (go = () => r(aStats()))); tap('Create a read-only key'); reply = () => [200, JSON.stringify({key: K})]; press(dialog(), 'Create key'); await flush();
        assert.equal(text(inside(document.body, 'textarea')[0]), K); GET['/api/config'] = () => aConfig({key: true, key_used: -1}); go(); await flush(); assert.equal(CF.key, true); assert.equal(inside(document.body, 'textarea').length, 1);
        for (const d of document.querySelectorAll('dialog')) d.remove();
        // The session ends while the key is being made: it is nowhere, and nothing breaks.
        for (const answer of [[200, JSON.stringify({key: K})], [401, 'no']]) {
          st.ph = 'in'; GET['/api/stats'] = () => aStats(); S = aStats(); CF = aConfig({key: false}); show1({key: false, key_used: -1}); let end; reply = async () => (await new Promise(r => (end = r)), answer); tap('Create a read-only key'); press(dialog(), 'Create key'); await flush();
          signedOut(); end(); await flush(); assert.equal(st.ph, 'login'); assert.equal(CF, null); assert.equal(inside(document.body, 'textarea').length, 0); assert.ok(!text(document.body).includes(K)); assert.ok(!JSON.stringify([st, SENT, GOT, {...localStorage}, {...sessionStorage}]).includes(K));
          for (const d of document.querySelectorAll('dialog')) d.remove();
        }
        """)

    def test_why_says_where_a_name_leads(self):
        self.run_page(r"""
        const T = 'x.tracker.example', r = {n: 'shop.example', ip: '192.168.1.20', o: 'b', t: NOW, ms: 1, x: 1};
        const w1 = (y, o = {}) => { at('activity'); WY = {id: 'x', r: {...r, ...o}, data: {outcome: 'blocked', ...y}}; return text(why(WY)) }, buttons = (y, o) => { w1(y, o); return inside(whyActs(WY), 'button').map(text) };
        const only = 'This name only leads to x.tracker.example, ';
        for (const [y, words, b] of [
          [{by: 'blocklist', rule: 'tracker.example', leadsTo: T}, only + 'which is on your blocklist.', ['Allow for 1 hour', 'Always allow']],
          [{by: 'block', rule: 'tracker.example', leadsTo: T}, only + 'and you block tracker.example.', ['Stop blocking tracker.example']],
          [{by: 'profile_block', rule: 'tracker.example', profile: 'Kids', leadsTo: T}, only + 'and the profile Kids blocks tracker.example.', ['Go to profiles']],
          [{by: 'service', service: 'TikTok', profile: 'Kids', leadsTo: T}, only + 'and that belongs to TikTok, blocked for Kids.', ['Go to profiles']],
          [{by: 'rebind', leadsTo: '192.168.1.1'}, 'This name points to 192.168.1.1 in your home network. Websites can use that to reach your devices, so the blocker refuses it. Only allow it if you know this name, such as your own server.', ['Allow for 1 hour', 'Always allow']],
        ]) { assert.ok(w1(y).includes(words), w1(y)); assert.doesNotMatch(w1(y), /This name is on your blocklist/); assert.deepEqual(buttons(y), b) }
        assert.match(w1({by: 'blocklist'}), /This name is on your blocklist/);
        // An old line, and nobody knows now where the name leads: what the activity log kept, and nothing about now.
        const old = {by: 'none', outcome: 'forwarded', noAnswer: true};
        let t = w1(old, {by: 'cname', leads: T}); assert.match(t, /It led to x\.tracker\.example, which is blocked\./); assert.doesNotMatch(t, /would get an answer|Not on any list/); assert.deepEqual(buttons(old, {by: 'cname', leads: T}), ['Allow for 1 hour', 'Always allow']);
        t = w1(old, {by: 'rebind', leads: '192.168.1.1'}); assert.match(t, /It pointed to 192\.168\.1\.1 in your home network\. Only allow it if you know this name, such as your own server\./); assert.doesNotMatch(t, /would get an answer/);
        t = w1(old, {o: 'q', by: 'profile', leads: T}); assert.match(t, /It led to x\.tracker\.example, which a limit of its profile blocked\./); assert.doesNotMatch(t, /would get an answer/); assert.deepEqual(buttons(old, {o: 'q', by: 'profile', leads: T}), []);
        // The provider gave no address: no rule helps against that.
        const none0 = /Your DNS provider gave no real address \((0\.0\.0\.0|::)\)\. It may block this name itself\./;
        for (const [y, r] of [[{by: 'no_address', outcome: 'blocked', leadsTo: '::'}, {by: 'no_address'}], [old, {by: 'no_address', leads: '0.0.0.0'}]]) { t = w1(y, r); assert.match(t, none0); assert.doesNotMatch(t, /would/); assert.deepEqual(buttons(y, r), []) }
        // An old line without a target: not called free of blocking, as it may lead to a blocked name.
        t = w1(old, {o: 'b'}); assert.match(t, /can’t say right now where it leads/); assert.doesNotMatch(t, /would get an answer|Not on any list/);
        t = w1(old, {o: 'q', by: 'profile'}); assert.match(t, /limit of its profile blocked it then\./); assert.doesNotMatch(t, /would get an answer/);
        // One that was let through then: nothing new to say.
        assert.match(w1(old, {o: 's'}), /Not on any list/);
        // Known again, and not blocked any more.
        assert.match(w1({by: 'none', outcome: 'forwarded'}, {by: 'cname', leads: T}), /would get an answer now/);
        const g = group([{seq: 1, at: NOW, name: 'shop.example', client: '', outcome: 'blocked', by: 'cname', leadsTo: T, ms: 1}])[0]; assert.deepEqual([g.o, g.by, g.leads], ['b', 'cname', T]);
        // An allow rule that didn't help is said, not called allowed.
        for (const a of ['shop.example is still blocked: it leads to x.tracker.example (tracker.example)', 'shop.example is still blocked: it points into your home network (192.168.1.1)']) assert.equal(odd({text: a}), plain(a));
        // A request from the help page for such a name.
        at('devices'); t = text(rqWhy({outcome: 'blocked', by: 'rebind', state: 'waiting', name: 'a.example', ip: '192.168.1.20'})); assert.match(t, /points into your home network, so the blocker refuses it\. If you know it, allow it yourself under Blocking/);
        const na = {outcome: 'blocked', by: 'no_address', state: 'waiting', name: 'a.example', ip: '192.168.1.20'};
        assert.match(text(rqWhy(na)), /DNS provider seems to block this site.*A rule here can’t change that/); assert.equal(ruled(na), '');
        assert.doesNotMatch(text(rqWhy({...na, outcome: 'forwarded', by: 'none'})), /isn’t blocked/);
        """)

    # A second blocker. fol(o) draws the page `v` of one that follows; F: what /api/follow says.
    FOLLOW = r"""
        const F = o => ({address: '192.168.1.5', connecting: false, state: 'ok', text: 'up to date', okAgo: 42, changedAgo: 3600, next: 258, stale: false, mainVersion: '1.0.0', mainUploaded: false, ...o});
        const R = {block: ['b.example'], allow: ['a.example'], allowUntil: [{d: 'hour.example', s: 900}]}, RW = {max: 64, items: [{d: 'nas.home', t: '192.168.1.9', k: 'ipv4', s: 0}, {d: 'tmp.home', t: '192.168.1.8', k: 'ipv4', s: 600}]};
        const C = [{ip: '192.168.1.12', mac: 'aa:bb:cc:dd:ee:12', key: 'mac', name: 'Sam', profile: 1, blocked: 1, allowed: 9, seen: true}];
        const page = () => document.querySelector('#app'), cardOf = t => inside(page(), 'section').find(c => inside(c, 'h2').some(x => text(x) === t));
        const names = e => inside(e, 'button').filter(b => !b.disabled && !b.closest('fieldset[disabled]')).map(b => b.at['aria-label'] || text(b));
        const put1 = (v, role, x, s = {}) => { for (const d of document.querySelectorAll('dialog')) d.remove(); quiet(); ED = {}; const st1 = () => aStats({rules: R, rewrites: RW, clients: C, family: {profiles: 1}, help: {on: true, waiting: 0}, follow: role, ...s});
          at(v); GET['/api/stats'] = GET['/api/stats?view=live'] = st1; GET['/api/profiles'] = () => someProfiles({}, aProfile()); GET['/api/follow'] = () => ({role, ...x});
          S = {...st1(), _at: NOW}; st.ph = 'in'; PR = someProfiles({}, aProfile()); CF = aConfig({cname: true, rebind: false, find_names: true, help: true, led: 'off', led_pin: 48, btn_pause: false}); FO = {role, ...x}; LAST.follow = NOW; draw(); return text(page()) };
        const fol = (v, o, s) => put1(v, 'follower', {follow: F(o)}, s), COPY = /Copied from the main blocker\. Change it there\./;
        const tap = l => { const b = inside(dialog() || page(), 'button').find(x => x.at['aria-label'] === l || text(x) === l); assert.ok(b, l); return press(b) };
        const submit1 = async (w, v) => { const f1 = inside(dialog(), 'form')[0]; for (const k in v) f1.elements[k].value = v[k]; await f1.onsubmit({preventDefault() {}, currentTarget: f1, submitter: button(f1, w)}); await flush() };
    """

    def test_a_follower_says_what_is_changed_elsewhere(self):
        self.run_page(self.FOLLOW + r"""
        fol('blocking'); const sites = cardOf('Allowed and blocked sites'), red = cardOf('Redirects'), up = cardOf('List updates');
        for (const c of [sites, red, up]) { assert.match(text(c), COPY); const a = inside(c, 'a').find(x => text(x) === 'main blocker'); assert.deepEqual([a.at.href, a.at.rel], ['http://192.168.1.5/', 'noopener noreferrer']) }
        // What ends by itself is this blocker's own.
        assert.deepEqual(names(sites), ['Remove hour.example']); assert.ok(!inside(sites, 'form').length);
        assert.deepEqual(names(red), ['Edit tmp.home', 'Remove tmp.home', 'Add a redirect']); press(red, 'Add a redirect'); assert.doesNotMatch(text(dialog()), /Always/); assert.equal(inside(dialog(), 'option')[0].at.value, '15');
        await submit1('Save', {rd: 'x.home', rt: '192.168.1.7'}); assert.deepEqual(SENT, [['/api/rewrites/add', {d: 'x.home', t: '192.168.1.7', m: 60}]]);
        fol('blocking'); assert.ok(names(cardOf('List updates')).includes('Update now')); for (const l of ['Choose a blocklist', 'Change where the list comes from']) assert.ok(!names(page()).includes(l), l);
        // Without the address yet: the same words, no link.
        fol('blocking'); FO = null; draw(); assert.match(text(cardOf('Redirects')), COPY); assert.ok(!inside(cardOf('Redirects'), 'a').length);
        // Nobody follows: nothing of it.
        for (const role of ['none', 'main', undefined]) { const t = put1('blocking', role, {}); assert.doesNotMatch(t, /main blocker/); assert.ok(names(page()).includes('Remove b.example')); assert.ok(names(page()).includes('Choose a blocklist')) }
        """)

    def test_devices_of_a_follower(self):
        self.run_page(self.FOLLOW + r"""
        fol('devices'); go('dopen', '192.168.1.12'); assert.match(text(page()), COPY);
        const N = names(page()); assert.ok(N.includes('Pause the internet of Kids'), N); for (const l of ['Edit the profile Kids', 'New profile', 'Pause the internet of Sam', 'Rename Sam']) assert.ok(!N.includes(l), l);
        assert.ok(!inside(page(), 'select').some(x => /^Profile of/.test(x.at['aria-label'])));
        put1('devices', 'none', {}); go('dopen', '192.168.1.12'); for (const l of ['Edit the profile Kids', 'New profile', 'Pause the internet of Sam', 'Rename Sam']) assert.ok(names(page()).includes(l), l);
        // Requests from the help page: for an hour here, for good there.
        const a = {id: 1, name: 'x.example', ip: '192.168.1.12', mac: '', ago: 5, state: 'waiting', outcome: 'blocked', by: 'blocklist'};
        fol('devices'); let r = rqRow(['k', a]); assert.ok(button(r, 'Allow for 1 hour: x.example')); assert.ok(!button(r, 'Always allow: x.example')); assert.match(text(r), /For good only on the main blocker/);
        r = rqRow(['k', {...a, mac: C[0].mac, limited: true, by: 'service'}]); assert.match(text(r), /limits of “Kids” block it/); assert.ok(!button(r, 'Change them'));
        // Lists that can't be read are started again there, too.
        assert.ok(!button(damaged().flat().filter(Boolean)[0] || h('p'), 'Start again')); fol('devices', {}, {bansIncomplete: true, devicesIncomplete: true}); assert.ok(!names(page()).includes('Start again'));
        put1('devices', 'none', {}, {bansIncomplete: true}); assert.ok(names(page()).includes('Start again'));
        """)

    def test_the_reason_panel_of_a_follower(self):
        self.run_page(self.FOLLOW + r"""
        const b = (y, role = 'follower') => { put1('activity', role, {follow: F()}); const x = h('div', {}, [whyActs({id: 'x', r: {n: 'x.example', ip: '192.168.1.12', o: 'b', t: NOW}, data: {outcome: 'blocked', ...y}})].flat(9).filter(Boolean)); return [names(x), COPY.test(text(x))] };
        assert.deepEqual(b({by: 'blocklist'}), [['Allow for 1 hour'], false]); assert.deepEqual(b({by: 'blocklist'}, 'none'), [['Allow for 1 hour', 'Always allow'], false]);
        for (const by of ['block', 'allow', 'none', 'ban']) { assert.deepEqual(b({by, rule: 'x.example'}), [[], true], by); assert.equal(b({by, rule: 'x.example'}, 'none')[0].length, 1, by) }
        assert.deepEqual(b({by: 'allow_until', rule: 'x.example', secondsLeft: 60}), [['Stop allowing it'], false]);
        """)

    def test_settings_of_a_follower(self):
        self.run_page(self.FOLLOW + r"""
        fol('settings'); for (const c of ['Privacy', 'Protection', 'DNS provider', 'Technical details']) assert.match(text(c === 'Technical details' ? inside(page(), 'details').at(-1) : cardOf(c)), COPY, c);
        const open = inside(page(), 'select,button,input').filter(x => !x.disabled && !x.closest('fieldset[disabled]')).map(x => x.dataset.k).filter(Boolean);
        // Every setting of the first list comes from there; the others are this blocker's own.
        for (const k of ['lvoff', 'lvfull', 'pvquad9', 'sup_sec', 'gup_plain', 'gstale', 'gcname', 'grebind', 'gfind_names', 'ghelp', 'tz', 'srb_mode', 'gff_canary', 'gicloud', 'gpriv_rev', 'sblk_ttl', 'gup_doh', 'gup_cdoh', 'gpad', 'gad', 're']) assert.ok(!open.includes(k), k + ' is open');
        for (const k of ['cl2', 'cn', 'gbtn_pause', 'sled', 'sled_pin', 'slog', 'scpu_mhz', 'fl', 'wf', 'ad', 'hn', 'bk', 'rs', 'pw', 'lo', 'ui', 'uf', 'uc', 'fn1', 'fs1'].filter(k => !['ui', 'uc'].includes(k))) assert.ok(open.includes(k), k + ' is locked');
        assert.match(text(cardOf('Care')), /Restore.*main blocker/);
        put1('settings', 'none', {}); assert.ok(button(page(), 'Find names of devices')); assert.doesNotMatch(text(page()), COPY); assert.equal(inside(page(), 'fieldset').length, 0);
        // The clock comes from there: no button that would be refused.
        assert.ok(!issBtn('clock_zone', true)); assert.ok(issBtn('clock_zone', false));
        function issBtn(c, on) { S.follow = on ? 'follower' : 'none'; return fixBtn(c, 'Use my time zone') }
        """)

    def test_pairing_in_two_steps(self):
        self.run_page(self.FOLLOW + r"""
        put1('settings', 'none', {}); let c = cardOf('Second blocker'); assert.match(text(c), /1\. On the main blocker.*2\. On the second one/);
        // Step 1, on the main one.
        const K = 'ABCD-EFGH-JKMN-PQRS-TVWX-YZ01-2345'; tap('Make a key for a second blocker'); assert.match(text(dialog()), /whoever has it can read your sites, device names and profiles, and can change the settings/); assert.deepEqual(SENT, []);
        reply = () => [200, JSON.stringify({key: K})]; GET['/api/follow'] = () => ({role: 'main', main: {storageReset: false, seen: null}}); GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({follow: 'main'});
        press(dialog(), 'Make the key'); await flush(); assert.deepEqual(SENT, [['/api/follow/key', {}]]); assert.equal(text(inside(dialog(), 'textarea')[0]), K); assert.match(text(dialog()), /only now.*Enter it on the second blocker/); assert.match(text(dialog()), /192\.168\.1\.53/);
        const D = dialog(); D.close(); D.remove(); assert.ok(!JSON.stringify([st, FO, CF, GOT, SENT, {...localStorage}, {...sessionStorage}]).includes(K)); assert.match(text(cardOf('Second blocker')), /No other blocker has asked/);
        // Step 2, on the second one: said before, with a way to save what is there.
        put1('settings', 'none', {}); tap('Follow another blocker'); assert.match(text(dialog()), /same home network/);
        await submit1('Follow', {fa: ' ', fk: K}); assert.match(text(dialog()), /Enter its address/); await submit1('Follow', {fa: '192.168.1.5', fk: ' '}); assert.match(text(dialog()), /Enter the key/); assert.deepEqual(SENT, []);
        await submit1('Follow', {fa: ' 192.168.1.5 ', fk: ` ${K} `}); const Q = dialog(); assert.match(text(Q), /Replace what is on this blocker\?.*sites, paused devices, names, lasting redirects, profiles and most settings.*replaced by those of the main blocker.*can’t be undone.*restart once/); assert.ok(button(Q, 'Save a backup first')); assert.equal(text(document.activeElement), 'Cancel'); assert.deepEqual(SENT, []);
        const ask1 = {role: 'none', follow: F({connecting: true, state: 'connecting', okAgo: null, changedAgo: null})}; reply = () => [200, 'asking the main blocker']; GET['/api/follow'] = () => ask1; GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({follow: 'none'});
        await press(Q, 'Replace and follow'); await flush(); assert.deepEqual(SENT, [['/api/follow/start', {address: '192.168.1.5', key: K}]]); Q.remove();
        assert.match(text(dialog()), /Asking the main blocker/); assert.ok(button(dialog(), 'Asking').disabled); assert.equal(wants('settings').follow, 1); assert.doesNotMatch(said(), /follows/);
        // There: the dialog goes, and the page says so.
        GET['/api/follow'] = () => ({role: 'follower', follow: F()}); GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({follow: 'follower'}); await fresh('follow'); assert.ok(!document.querySelectorAll('dialog').some(d => d.open)); assert.match(said(), /This blocker follows 192\.168\.1\.5 now/); assert.equal(S.follow, 'follower'); assert.deepEqual(SENT.length, 1);
        """)

    def test_a_pairing_that_fails(self):
        self.run_page(self.FOLLOW + r"""
        const start = async () => { put1('settings', 'none', {}); tap('Follow another blocker'); await submit1('Follow', {fa: 'main.local', fk: 'K'}) };
        await start(); reply = () => [400, 'that is not a key of a main blocker; check it for a typing mistake (28 letters and digits)']; await press(dialog(), 'Replace and follow'); await flush(); for (const d of document.querySelectorAll('dialog')) if (!d.open) d.remove();
        assert.match(text(dialog()), /not a key of a main blocker; check it/); assert.equal(document.activeElement.id, 'fk'); assert.equal(inside(dialog(), 'input')[0].value, 'main.local');
        reply = () => [400, 'that is the address of this blocker; enter the one of the main blocker']; await submit1('Follow', {}); await press(dialog(), 'Replace and follow'); await flush(); for (const d of document.querySelectorAll('dialog')) if (!d.open) d.remove(); assert.equal(document.activeElement.id, 'fa');
        // It asks, and gets a no: the form stays, with the reason. Closing it ends the attempt on the blocker.
        await start(); reply = () => [200, 'ok']; GET['/api/follow'] = () => ({role: 'none', follow: F({connecting: true, state: 'wrong_key', text: "the main blocker doesn't accept this key; make a new one there and enter it here"})});
        await press(dialog(), 'Replace and follow'); await flush(); for (const d of document.querySelectorAll('dialog')) if (!d.open) d.remove();
        assert.match(text(dialog()), /The main blocker doesn't accept this key; make a new one there/); assert.ok(!button(dialog(), 'Follow').disabled); assert.equal(inside(dialog(), 'input')[1].value, 'K');
        // Again: the attempt before has to end first.
        SENT = []; await submit1('Follow', {fk: 'K2'}); await press(dialog(), 'Replace and follow'); await flush(); for (const d of document.querySelectorAll('dialog')) if (!d.open) d.remove(); assert.deepEqual(SENT.map(x => x[0]), ['/api/follow/stop', '/api/follow/start']);
        SENT = []; press(dialog(), 'Cancel'); await flush(); assert.deepEqual(SENT.map(x => x[0]), ['/api/follow/stop']);
        // The other one is empty: before the first copy both ways out are in the form, and closing it still ends the attempt.
        const E1 = {connecting: true, state: 'main_empty', text: "the main blocker has no rules and this one does, so nothing was copied; check that you haven't mixed up the two"};
        await start(); reply = () => [200, 'ok']; GET['/api/follow'] = () => ({role: 'none', follow: F(E1)}); await press(dialog(), 'Replace and follow'); await flush(); for (const d of document.querySelectorAll('dialog')) if (!d.open) d.remove();
        assert.match(text(dialog()), /mixed up the two\. If so, cancel this, then set it up the other way round\./); assert.equal(wants('settings').follow, 5); SENT = [];
        press(dialog(), 'Copy the empty lists too'); assert.deepEqual(SENT, []); let q1 = [...document.querySelectorAll('dialog')].filter(d => d.open).at(-1); assert.match(text(q1), /removes all sites/); assert.equal(text(document.activeElement), 'Cancel'); await press(q1, 'Copy the empty lists too'); await flush(); assert.deepEqual(SENT, [['/api/follow/now', {empty: 1}]]);
        put1('settings', 'none', {follow: F(E1)}); assert.ok(button(cardOf('Second blocker'), 'Copy the empty lists too')); assert.ok(button(cardOf('Second blocker'), 'Cancel')); assert.ok(!button(cardOf('Second blocker'), 'Stop following'));
        // Begun in another browser, or before a reload: the card says it, with a way out.
        put1('settings', 'none', {follow: F({connecting: true, state: 'no_answer', text: "the main blocker doesn't answer"})}); const c = cardOf('Second blocker'); assert.match(text(c), /The main blocker doesn't answer/); await press(c, 'Cancel'); await flush(); assert.deepEqual(SENT, [['/api/follow/stop', {}]]);
        """)

    def test_the_form_for_following_when_things_change_meanwhile(self):
        self.run_page(self.FOLLOW + r"""
        const open1 = () => { put1('settings', 'none', {}); tap('Follow another blocker'); return dialog() }, role1 = (role, x = {}) => { GET['/api/follow'] = () => ({role, ...x}); GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({follow: role}) };
        const beside = d => d.onclick({target: d}), opened = () => document.querySelectorAll('dialog').filter(d => d.open), type = (d, v) => { const f1 = inside(d, 'form')[0]; for (const k in v) f1.elements[k].value = v[k] };
        // It began to follow in another browser: the form goes, also with the question over it.
        let d = open1(); type(d, {fa: 'a', fk: 'K'}); role1('follower', {follow: F()}); await fresh('follow'); await flush(); assert.equal(opened().length, 0); assert.match(said(), /follows 192\.168\.1\.5 now/); assert.deepEqual(SENT, []);
        d = open1(); await submit1('Follow', {fa: 'a', fk: 'K'}); assert.equal(opened().length, 2); role1('follower', {follow: F()}); await fresh('follow'); await flush(); assert.equal(opened().length, 0); assert.deepEqual(SENT, []);
        // The statistics say so first.
        d = open1(); GET['/api/follow'] = () => 503; GET['/api/stats'] = () => aStats({follow: 'follower'}); await fresh('full'); await flush(); assert.equal(opened().length, 0);
        // Changes to what is copied, made before, are dropped: they can't be saved here any more. The blocker's own stay.
        put1('settings', 'none', {}); ED = {block_min: 5, up_pri: 'quad9', name: 'x', led_pin: '38'}; const own = Object.keys(ED).filter(k => !COPIED.test(k)); assert.ok(own.length && own.length < 4); role1('follower', {follow: F()}); await fresh('follow'); await flush(); assert.deepEqual(Object.keys(ED), own);
        // A tap beside it: only while there is nothing to lose.
        d = open1(); beside(d); assert.ok(!d.open);
        for (const v of [{fa: 'a'}, {fk: 'K'}]) { d = open1(); type(d, v); beside(d); assert.ok(d.open) }
        d = open1(); role1('none', {follow: F({connecting: true, state: 'connecting'})}); reply = () => [200, 'ok']; await submit1('Follow', {fa: 'a', fk: 'K'}); await press(dialog(), 'Replace and follow'); await flush(); type(d, {fa: '', fk: ''}); beside(d); assert.ok(d.open);
        // Cancelled just after the main blocker had answered: what happened is said, and it doesn't follow.
        SENT = []; let n = 0; role1('follower', {follow: F()}); reply = () => { role1('none'); return [200, 'stopped'] }; press(d, 'Cancel'); await flush(); assert.deepEqual(SENT, [['/api/follow/stop', {}]]); assert.match(said(), /had answered already.*may have its lists.*doesn’t follow it/); assert.equal(S.follow, 'none');
        // Cancelled in time: nothing to say.
        d = open1(); role1('none', {follow: F({connecting: true, state: 'connecting'})}); reply = () => [200, 'ok']; await submit1('Follow', {fa: 'a', fk: 'K'}); await press(dialog(), 'Replace and follow'); await flush(); press(d, 'Cancel'); await flush(); assert.doesNotMatch(said(), /answered already/); assert.equal(document.activeElement.at['data-k'], 'fw');
        // A no is announced: the place for it is there before.
        d = open1(); const A = inside(d, 'div').find(x => x.at.role === 'alert'); assert.ok(A); assert.equal(text(A), ''); role1('none', {follow: F({connecting: true, state: 'wrong_key', text: 'wrong'})}); await submit1('Follow', {fa: 'a', fk: 'K'}); await press(dialog(), 'Replace and follow'); await flush(); assert.ok(inside(d, 'div').includes(A)); assert.match(text(A), /Wrong/);
        // Neither the form nor the key in it outlives the session.
        for (const why of ['out', 'left']) { st.ph = 'in'; d = open1(); type(d, {fa: 'a', fk: 'K'}); signedOut(why); assert.ok(!d.open); assert.ok(!st.dlg) }
        """)

    def test_the_focus_goes_to_the_card_when_the_button_is_gone(self):
        self.run_page(self.FOLLOW + r"""
        const to = role => { GET['/api/follow'] = () => ({role}); GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({follow: role}) }, key = () => document.activeElement.at['data-k'];
        const M = {main: {storageReset: false, seen: null}};
        put1('settings', 'main', M); tap('Withdraw the key'); to('none'); await press(dialog(), 'Withdraw the key'); await flush(); assert.equal(key(), 'fw');
        put1('settings', 'main', M); tap('Withdraw the key'); press(dialog(), 'Cancel'); assert.equal(key(), 'fk2');
        fol('settings'); tap('Stop following'); to('none'); await press(dialog(), 'Stop following'); await flush(); assert.equal(key(), 'fw');
        put1('settings', 'none', {follow: F({connecting: true, state: 'no_answer', text: 'x'})}); to('none'); button(cardOf('Second blocker'), 'Cancel').focus(); await press(cardOf('Second blocker'), 'Cancel'); await flush(); assert.equal(key(), 'fw');
        """)

    def test_the_first_steps_on_a_follower(self):
        self.run_page(self.FOLLOW + r"""
        for (const [role, n] of [['none', 1], ['main', 1], ['follower', 0]]) { put1('home', role, {follow: F()}); HI = {...HI, now: NOW / 1000 + 7200}; S.timeSynced = true; st.ph = 'check'; draw(); assert.equal(inside(document.body, 'button').filter(b => text(b) === 'Use my time zone').length, n, role) }
        """)

    def test_the_card_of_a_follower(self):
        self.run_page(self.FOLLOW + r"""
        const c1 = (o, s) => { fol('settings', o, s); return cardOf('Second blocker') };
        let t = text(c1()); assert.match(t, /Up to date/); assert.match(t, /Last copy less than a minute ago/); assert.match(t, /90 minutes later/); assert.match(t, /give this blocker away.*stop following/); assert.match(text(c1({okAgo: null})), /No copy yet since the last start/);
        assert.match(text(c1({mainUploaded: true})), /list file.*isn’t copied.*upload the same file here/i);
        // The words of the blocker, in those of this page.
        for (const [state, was, words] of [['newer_main', "the main blocker has a newer firmware with settings that this one doesn't know, so nothing was copied; update this blocker", /The main blocker has a newer version with settings/], ['main_loop', 'a rewrite on the main blocker loops, so nothing was copied; change or remove it there', /A redirect on the main blocker loops/],
          ['a_new_one', 'something else', /Something else\./], ['other_format', "the two blockers don't understand each other; install the same firmware on both", /install the same version on both/]]) { t = text(c1({state, text: was})); assert.match(t, words); assert.doesNotMatch(t, /Up to date|firmware|rewrite/) }
        assert.match(text(c1({state: 'no_answer', text: 'x', stale: true, okAgo: 90000})), /Last copy 25 hours ago/);
        // What passes by itself isn't an error.
        for (const [state, cls] of [['wait_main', 'inf'], ['wait_trial', 'inf'], ['main_busy', 'inf'], ['memory', 'inf'], ['no_answer', 'bad']]) assert.ok(inside(c1({state, text: 'x'}), '.note')[0].classList.has(cls), state);
        await press(c1(), 'Copy now'); await flush(); assert.deepEqual(SENT, [['/api/follow/now', {}]]);
        // An empty main blocker: only after a question.
        const c = c1({state: 'main_empty', text: 'the main blocker has no rules, devices, rewrites or profiles, and this one does, so nothing was copied; check that you haven\'t mixed up the two'}); assert.match(text(c), /mixed up the two\. If so, stop following, then set it up the other way round\./); { const B1 = inside(c, 'button').filter(b => text(b) === 'Stop following'); assert.equal(B1.length, 1); assert.ok(B1[0].classList.has('main')); assert.ok(inside(c, 'button').indexOf(B1[0]) < inside(c, 'button').indexOf(button(c, 'Copy the empty lists too'))); press(B1[0].parentElement, 'Stop following'); assert.match(text(dialog()), /Stop following\?/); dialog().close(); for (const d of document.querySelectorAll('dialog')) d.remove() } press(c, 'Copy the empty lists too'); assert.deepEqual(SENT, []); assert.match(text(dialog()), /removes all sites, paused devices, names, lasting redirects and profiles on this blocker/); assert.equal(text(document.activeElement), 'Cancel');
        await press(dialog(), 'Copy the empty lists too'); await flush(); assert.deepEqual(SENT, [['/api/follow/now', {empty: 1}]]); assert.ok(!button(c1(), 'Copy the empty lists too'));
        // A new key only fits after stopping.
        for (const state of ['wrong_key', 'main_reset']) assert.match(text(c1({state, text: 'x'})), /stop following, then set it up again with the new key/i);
        press(c1(), 'Stop following'); assert.deepEqual(SENT, []); assert.match(text(dialog()), /Everything that was copied stays/); GET['/api/follow'] = () => ({role: 'none'}); GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({follow: 'none'}); await press(dialog(), 'Stop following'); await flush(); assert.deepEqual(SENT, [['/api/follow/stop', {}]]); assert.equal(S.follow, 'none'); assert.doesNotMatch(text(page()), COPY);
        // The address becomes a link: nothing else than an address.
        for (const address of ['x"y', 'javascript:1', 'a/b', '1.2.3.4@evil.example']) assert.ok(!inside(c1({address}), 'a').some(a => /^(http:|java)/.test(a.at.href)), address);
        // New settings came with a copy: this page reads them.
        fol('settings', {changedAgo: 500}); LAST.conf = LAST.full = NOW; GET['/api/follow'] = () => ({role: 'follower', follow: F({changedAgo: 3})}); GOT.length = 0; await fresh('follow'); await flush(); assert.ok(GOT.includes('/api/config')); assert.ok(GOT.includes('/api/stats'));
        // The first copy since the start counts too; no news doesn't.
        for (const [was, now, n] of [[null, 3, 1], [3, 8, 0], [null, null, 0]]) { fol('settings', {changedAgo: was}); LAST.conf = LAST.full = LAST.live = NOW; GET['/api/follow'] = () => ({role: 'follower', follow: F({changedAgo: now})}); GOT.length = 0; await fresh('follow'); await flush(); assert.equal(GOT.includes('/api/config'), !!n, was + ' ' + now) }
        assert.match(saidF(''), /didn’t answer/);
        // The role changed elsewhere: the page knows at once, and reads the rest again.
        put1('settings', 'none', {}); LAST.conf = LAST.full = LAST.live = NOW; GET['/api/follow'] = () => ({role: 'follower', follow: F()}); GOT.length = 0; await readFollow(); assert.ok(follows()); assert.equal(LAST.conf, 0); assert.equal(LAST.full, 0);
        // It can't be read: said on the card, and an older answer stays.
        fol('settings'); GET['/api/follow'] = () => 503; await readFollow().catch(() => 0); assert.equal(FO.role, 'follower'); FO = null; await readFollow().catch(() => 0); assert.ok(FO.err); draw(); assert.match(text(cardOf('Second blocker')), /can’t be shown right now/);
        fol('settings'); forget(); assert.equal(FO, null); assert.ok(!follows());
        // The session ended while the form was open.
        put1('settings', 'none', {}); tap('Follow another blocker'); await submit1('Follow', {fa: '192.168.1.5', fk: 'K'}); reply = () => [401, 'no']; await press(dialog(), 'Replace and follow'); await flush(); assert.equal(st.ph, 'login'); st.ph = 'in';
        """)

    def test_the_card_of_a_main_blocker(self):
        self.run_page(self.FOLLOW + r"""
        const seen = {ago: 12, ip: '192.168.1.6', host: 's3adblock-2', version: '1.0.0', upToDate: false, refused: false}, c1 = o => { put1('settings', 'main', {main: {storageReset: false, seen, ...o}}); return cardOf('Second blocker') };
        let t = text(c1()); assert.match(t, /s3adblock-2 \(192\.168\.1\.6\) asked less than a minute ago/); assert.doesNotMatch(t, /not up to date|isn’t up to date/); assert.match(t, /count on one blocker only.*lost or stolen, withdraw the key, press “Stop following” on every other one, then pair again with a new key/); assert.match(text(c1({seen: null})), /No other blocker has asked since the last start/);
        assert.match(text(c1({storageReset: true})), /second one gets nothing from here\. It still has its full list: save a backup there first, then check the entries here, make a new key and pair again/); assert.match(text(c1({seen: {...seen, refused: true}})), /couldn’t give it a copy/);
        press(c1(), 'New key'); assert.deepEqual(SENT, []); assert.match(text(dialog()), /old key ends.*every blocker that follows.*Keep the key to yourself.*change the settings of every blocker that follows, also its DNS provider/i); reply = () => [200, '{"key":"K-K"}']; await press(dialog(), 'Make a new key'); await flush(); assert.deepEqual(SENT, [['/api/follow/key', {}]]); assert.equal(text(inside(dialog(), 'textarea')[0]), 'K-K'); dialog().close();
        press(c1(), 'Withdraw the key'); assert.deepEqual(SENT, []); assert.match(text(dialog()), /No blocker can follow this one any more.*trusting this key until you press “Stop following” there/); await press(dialog(), 'Withdraw the key'); await flush(); assert.deepEqual(SENT, [['/api/follow/key/remove', {}]]);
        // It gives no copies while this can't be read, so it can't be paired here either. An older blocker has none of it.
        put1('settings', undefined, {}); assert.ok(!cardOf('Second blocker')); assert.equal(wants('settings').follow, 0); GET['/api/follow'] = () => 503; put1('settings', 'follower', {follow: F()}); FO = null; draw(); assert.ok(cardOf('Second blocker'));
        """)

    def test_the_way_out_of_harm_is_the_filled_button(self):
        self.run_page(r"""
        at('settings'); const cls = w => button(dialog(), w).classList.has('main'), q = (...a) => { for (const d of document.querySelectorAll('dialog')) d.remove(); ask('T', 'x', 'Do it', () => 0, 'k', ...a) };
        q(1); assert.ok(cls('Cancel')); assert.ok(!cls('Do it')); assert.equal(text(document.activeElement), 'Cancel');
        q(); assert.ok(!cls('Cancel')); assert.ok(cls('Do it'));
        for (const changed of [0, 1]) { for (const d of document.querySelectorAll('dialog')) d.remove(); askUnsigned({name: 'a.bin'}, 'k', changed); assert.ok(cls('Cancel')); assert.ok(!cls('Install anyway')) }
        """)

    def test_what_counts_on_one_of_two_blockers(self):
        self.run_page(self.FOLLOW + r"""
        // Giving up what can't be read: the copy may be the only full list. Only a blocker that is copied says so.
        const keep1 = /second blocker may still have the full list\. Save a backup there before you go on\. It gets nothing more from here until you make a new key\./;
        for (const role of ['main', 'none']) {
          const says = (v, s, name) => { put1(v, role, {}, s); if (s.bad) PR = {...PR, incomplete: true}; draw(); tap(name); const t = text(dialog()); assert.deepEqual(SENT, []); role === 'main' ? assert.match(t, keep1, name) : assert.doesNotMatch(t, /second blocker/) };
          says('devices', {devicesIncomplete: true}, 'Start again'); says('devices', {bansIncomplete: true}, 'Start again'); says('devices', {bad: 1}, 'Start again');
          says('blocking', {rewrites: {...RW, incomplete: true}}, 'Keep what can be read');
          put1('home', role, {}); FIX.storage_unreadable(); role === 'main' ? assert.match(text(dialog()), keep1) : assert.doesNotMatch(text(dialog()), /second blocker/);
        }
        // A pause isn't copied.
        for (const role of ['main', 'follower', 'none']) {
          const x = {follow: F()}, two = role !== 'none';
          put1('home', role, x); pauseBox(); assert.equal(/This counts for this blocker only\. Devices may use the other one too\./.test(text(dialog())), two, role);
          put1('devices', role, x); tap('Pause the internet of Kids'); assert.equal(/To take a child offline, pause on both blockers\./.test(text(dialog())), two, role);
        }
        assert.match(text((fol('settings'), cardOf('Second blocker'))), /Pauses, and what is allowed for a while, count on one blocker only/);
        assert.match(saidF('this one still has its full list: export the settings here first'), /save a backup here first/);
        """)

    def test_a_login_says_that_the_blocker_is_paired(self):
        self.run_page(self.FOLLOW + r"""
        fol('home'); assert.doesNotMatch(text(page()), /follows another/); st.pair = 1; draw(); assert.match(text(page()), /This blocker follows another one, 192\.168\.1\.5\..*Change them there/); press(page(), 'OK'); assert.doesNotMatch(text(page()), /follows another/);
        fol('home', {state: 'wrong_key', text: "the main blocker doesn't accept this key"}); st.pair = 1; draw(); assert.match(text(page()), /follows another one.*doesn't accept this key/); st.pair = 0;
        put1('home', 'main', {main: {storageReset: false, seen: null}}); st.pair = 1; draw(); assert.match(text(page()), /Another blocker can copy this one/); st.pair = 0;
        put1('home', 'none', {}); st.pair = 1; draw(); assert.doesNotMatch(text(page()), /blocker can copy|follows another/); st.pair = 0;
        assert.match(issWords('follow_stale').join(' '), /No copy from the main blocker for a day.*goes on/); assert.ok(fixBtn('follow_stale', 'Show'));
        """)

    # The Devices page with profiles. home(o, stats, ...profiles) draws it; sent() is what went out as JSON.
    FAMILY = r"""
        const C = [{ip: '192.168.1.12', mac: 'aa:bb:cc:dd:ee:12', key: 'mac', name: 'Sam', profile: 1, blocked: 1, allowed: 9, seen: true}, {ip: '192.168.1.20', mac: '02:bb:cc:dd:ee:20', key: 'ip', profile: 1, blocked: 1, allowed: 5, seen: true},
          {ip: '192.168.1.31', mac: 'aa:bb:cc:dd:ee:31', key: 'mac', name: 'Laptop', blocked: 0, allowed: 3, seen: true}];
        const page = () => text(document.querySelector('#app')), card1 = id => inside(document.querySelector('#app'), 'section').find(c => c.dataset.id === 'pf' + id);
        const words = e => inside(e || document.querySelector('#app'), 'button').map(b => b.at['aria-label'] || text(b));
        const home1 = (o, s, ...p) => { quiet(); if (dialog()) dialog().close(); at('devices'); const f = someProfiles(o, ...p), n = f.profiles.length; const all = () => aStats({clients: C, family: {profiles: n, incomplete: !!f.incomplete}, ...s});
          GET['/api/stats'] = GET['/api/stats?view=live'] = all; GET['/api/profiles'] = () => f; S = {...all(), _at: NOW}; PR = f; draw(); return page() };
        const save = async (word = 'Save') => { const F = inside(dialog(), 'form')[0]; await F.onsubmit({preventDefault() {}, currentTarget: F, submitter: button(dialog(), word)}); await flush() };
        const tick = (word, on) => { const l = inside(dialog(), 'label').find(x => text(x).startsWith(word)), i = inside(l, 'input')[0]; assert.ok(i, word); i.onchange({target: {checked: on}}) };
        const sent = () => SENT.filter(x => x[0] === '/api/profiles').map(x => JSON.parse(x[1]));
        const bed = {until: NOW / 1000 + 3600 * 4, untilText: '19:30'};
    """

    def test_who_has_internet_and_until_when(self):
        self.run_page(self.FAMILY + r"""
        for (const [p, big1, say1, buttons] of [
          [{}, /^KidsEditOnuntil 9:00 PMInternet is on until the next bedtime\./, /TikTok blocked, safe search, and YouTube filtered\./, ['Pause the internet of Kids']],
          [{bedtimes: []}, /EditOnInternet is on, without a bedtime\./, /Sam192\.168\.1\.20/, ['Pause the internet of Kids']],
          [{bedtimes: [{days: [4], from: '01:15', to: '02:00'}]}, /Onuntil tomorrow 1:15 AM/, /Kids/, ['Pause the internet of Kids']],
          [{bedtimes: [{days: [3], from: '15:30', to: '16:00'}, {days: [6], from: '08:00', to: '09:00'}]}, /Onuntil Sat 8:00 AM/, /Kids/, ['Pause the internet of Kids']],
          [{bedtimes: [{days: [3], from: '15:00', to: '16:00'}]}, /Onuntil Wed 3:00 PM/, /Kids/, ['Pause the internet of Kids']],
          [{state: 'bedtime', bedtime: bed}, /EditOffuntil 7:30 PMIt is bedtime\./, /Kids/, ['Keep off longer: Kids']],
          [{state: 'bedtime', bedtime: {}}, /EditOffIt is bedtime\./, /Kids/, ['Keep off longer: Kids']],
          [{state: 'paused', pause: {}}, /EditOffPaused until you resume it\./, /Kids/, ['Resume the internet of Kids']],
          [{state: 'paused', pause: {until: 1, untilText: '22:00'}}, /Offuntil 10:00 PMPaused\./, /Kids/, ['Resume the internet of Kids']],
          [{state: 'paused', pause: {until: 1, untilText: '22:00', then: {until: 2, untilText: 'Thu 07:00'}}, bedtime: bed}, /Offuntil Thu 7:00 AMPaused until 10:00 PM, then bedtime until Thu 7:00 AM\./, /End the pauseBedtime goes on until 7:30 PM\./, ['Resume the internet of Kids']],
          [{state: 'bedtime', pause: {until: 1, untilText: '16:00'}, bedtime: bed}, /Offuntil 7:30 PMIt is bedtime\./, /Bedtime goes on until 7:30 PM\./, ['Resume the internet of Kids']],
        ]) {
          home1({}, {}, aProfile(p)); const t = text(card1(1)); assert.match(t, big1); assert.match(t, say1); assert.deepEqual(words(card1(1)).slice(1), buttons);
        }
        // Everything without internet counts, however it lost it.
        assert.match(home1({}, {clients: [C[0], C[1], {...C[2], banned: true}]}, aProfile({state: 'paused', pause: {}})), /3 devices, 3 without internet/);
        assert.match(page(), /SamKids: Paused until you resume it/); assert.match(home1(), /3 devices\. Counted/); assert.match(page(), /SamKids: No lookups today/);
        assert.match(page(), /Everyone else1device/); assert.match(text(card1(2)), /No devices yet/);
        // No clock: said once, and no time that nobody knows.
        assert.match(home1({clock: false}), /doesn’t know the time yet\. Bedtimes start once it does\. Until then the internet stays on/); assert.doesNotMatch(text(card1(1)), /until/);
        assert.doesNotMatch(home1({clock: false}, {}, aProfile({bedtimes: []})), /doesn’t know the time/);
        // A hardware address that several devices share names none of them.
        home1({}, {}, aProfile({devices: ['02:bb:cc:dd:ee:20']})); assert.match(text(card1(1)), /02:bb:cc:dd:ee:20/);
        // Eight is the most.
        home1({}, {}, ...[1, 2, 3, 4, 5, 6, 7, 8].map(id => aProfile({id, name: 'P' + id, devices: []}))); assert.ok(!words().includes('New profile')); assert.match(page(), /can’t be more than 8 profiles/);
        """)

    def test_profiles_before_there_are_any_and_when_they_cannot_be_read(self):
        self.run_page(self.FAMILY + r"""
        assert.match(home1({profiles: []}), /Limits for some devices.*All other devices stay as they are\.New profile/); assert.doesNotMatch(page(), /Everyone else|All devices/); assert.ok(!card1(1));
        st.dopen = '192.168.1.12'; home1({profiles: []}); assert.ok(!words().some(w => /^Profile of/.test(w))); st.dopen = '';
        // Not completely read: what is left is shown, nothing can be changed, and starting again is a question.
        home1({incomplete: true}); assert.match(page(), /Some profiles or limits couldn’t be read.*The ones below apply/); assert.deepEqual(words().filter(w => /Edit|New profile|internet of Kids/.test(w)), []);
        st.dopen = '192.168.1.12'; draw(); assert.ok(!inside(document.querySelector('#app'), 'select').some(s => /^Profile of/.test(s.at['aria-label']))); st.dopen = '';
        press(document.body, 'Start again'); assert.deepEqual(SENT, []); assert.match(text(dialog()), /What can’t be read is lost\. Check the limits and devices afterwards/); assert.equal(text(document.activeElement), 'Cancel');
        await press(dialog(), 'Start again'); await flush(); assert.deepEqual(SENT[0], ['/api/profiles/reset', {}]);
        home1({incomplete: true, profiles: []}); assert.doesNotMatch(page(), /Limits for some devices|ones below|with these/); assert.match(page(), /The saved profiles couldn’t be read, so no limits apply/); press(document.body, 'Start again'); assert.match(text(dialog()), /Start again without profiles\?All saved profiles are lost/);
        // Without storage only the notice about it, and no "none yet".
        home1({incomplete: true, profiles: []}, {storage: 'unreadable'}); assert.match(page(), /any limits and bedtimes of profiles/); assert.doesNotMatch(page(), /Limits for some devices|Some profiles|New profile/);
        // No answer yet, no memory, and firmware without profiles.
        home1(); PR = null; draw(); assert.ok(!card1(1)); assert.ok(document.querySelector('.wait'));
        GET['/api/profiles'] = () => 503; await fresh('prof'); assert.match(page(), /profiles can’t be shown right now/); assert.ok(!st.busy && !st.lost);
        PR = null; delete S.family; draw(); assert.doesNotMatch(page(), /profile/i);
        // Asked for on this page only, and gone after signing out.
        assert.equal(wants('home').prof, 0); assert.ok(wants('devices').prof); PR = someProfiles(); forget(); assert.equal(PR, null);
        """)

    def test_pausing_a_profile(self):
        self.run_page(self.FAMILY + r"""
        const go = async (p, word, o, ...button1) => { home1(o, {}, aProfile(p)); await press(document.querySelector('#app'), word); if (!button1.length) return; await press(dialog(), ...button1); await flush() };
        for (const [word, minutes] of [['30 minutes', 30], ['1 hour', 60], ['2 hours', 120], ['Until morning', 930], ['Until I resume it', 'until_resumed']]) {
          await go({}, 'Pause the internet of Kids', {}, word); assert.deepEqual(SENT, [['/api/profiles/pause', {id: 1, was: 'Kids', minutes}]]); assert.ok(!dialog());
        }
        await go({}, 'Pause the internet of Kids'); assert.match(text(dialog()), /already running can go on for a while\. Mobile data and VPNs aren’t affected/); assert.doesNotMatch(text(dialog()), /device you’re using/);
        // The device in the hand loses it too.
        await go({devices: ['aa:bb:cc:dd:ee:31']}, 'Pause the internet of Kids'); assert.match(text(dialog()), /device you’re using is one of them/);
        // In a bedtime only what lasts longer.
        await go({state: 'bedtime', bedtime: bed}, 'Keep off longer: Kids'); assert.match(text(dialog()), /Keep “Kids” offline after the bedtime\?The bedtime lasts until 7:30 PM\. A pause can last longer/); assert.doesNotMatch(text(dialog()), /30 minutes/);
        await press(dialog(), '1 hour longer'); await flush(); assert.deepEqual(SENT[0][1], {id: 1, was: 'Kids', minutes: 300});
        await go({state: 'bedtime', bedtime: {}}, 'Keep off longer: Kids'); assert.deepEqual(words(dialog()), ['Until I resume it', 'Cancel']);
        // Without the time a pause can't have an end.
        await go({}, 'Pause the internet of Kids', {clock: false}); assert.deepEqual(words(dialog()), ['Until I resume it', 'Cancel']);
        // Ending it, and what that brings.
        await go({state: 'paused', pause: {}}, 'Resume the internet of Kids'); await flush(); assert.deepEqual(SENT, [['/api/profiles/pause', {id: 1, was: 'Kids', minutes: 0}]]); assert.match(said(), /“Kids” has internet again/);
        await go({state: 'paused', pause: {}, bedtime: bed}, 'Resume the internet of Kids'); await flush();
        // What the blocker answers counts, not what this page knew.
        for (const [r, t] of [['Kids has no internet: bedtime until 19:30', 'The pause is over, but “Kids” still has no internet: bedtime until 7:30 PM.'], ['Kids has no internet: bedtime until Thu 07:00', 'The pause is over, but “Kids” still has no internet: bedtime until Thu 7:00 AM.'], ['Kids has internet', '“Kids” has internet again']]) {
          home1({}, {}, aProfile({state: 'paused', pause: {}})); reply = () => [200, r]; await press(document.querySelector('#app'), 'Resume the internet of Kids'); await flush(); assert.equal(document.querySelector('.tst span').textContent, t) }
        // Somebody paused it since the question came up: that stays.
        home1(); await press(document.querySelector('#app'), 'Pause the internet of Kids'); GET['/api/profiles'] = () => someProfiles({}, aProfile({state: 'paused', pause: {until: 1, untilText: '22:00'}})); await press(dialog(), '30 minutes'); await flush();
        assert.deepEqual(SENT, []); assert.ok(!dialog()); assert.match(said(), /“Kids” is already paused until 10:00 PM\. Nothing was changed/);
        home1(); await press(document.querySelector('#app'), 'Pause the internet of Kids'); GET['/api/profiles'] = () => 503; await press(dialog(), '30 minutes'); await flush(); assert.deepEqual(SENT, []);
        // Refused: the reason, and the question stays.
        home1(); reply = () => [409, 'this profile was changed or replaced meanwhile: reload the page']; await press(document.querySelector('#app'), 'Pause the internet of Kids'); GOT.length = 0; await press(dialog(), '1 hour'); await flush();
        assert.match(said(), /This profile was changed or replaced meanwhile\./); assert.ok(dialog()); assert.ok(GOT.includes('/api/profiles'));
        """)

    def test_the_end_of_a_pause_goes_by_the_blockers_clock(self):
        self.run_page(self.FAMILY + r"""
        const ends = (now, city, p = {bedtimes: []}, word = 'Pause the internet of Kids') => { home1({}, {now}, aProfile(p)); CF.tz = TZ.find(z => z[2].split(' ')[0] === city)[1]; HI = aHist([]); draw(); press(document.querySelector('#app'), word); return inside(dialog(), 'button').slice(0, 4).map(text) };
        // This browser is on UTC, the blocker nine hours ahead: 00:30 there.
        const Z = ends('2026-12-31 00:30', 'Asia/Tokyo'); assert.deepEqual(Z, ['30 minutesuntil 1:00 AM', '1 houruntil 1:30 AM', '2 hoursuntil 2:30 AM', 'Until morninguntil 7:00 AM']); await press(dialog(), 'Until morning'); await flush(); assert.equal(SENT[0][1].minutes, 390);
        // The night to the 28th of March 2027 has an hour less in Berlin, the one to the 31st of October an hour more.
        for (const [at1, now, minutes] of [[RealDate.UTC(2027, 2, 27, 22), '2027-03-27 23:00', 420], [RealDate.UTC(2027, 9, 30, 21), '2027-10-30 23:00', 540], [RealDate.UTC(2027, 5, 1, 5), '2027-06-01 07:00', 1440], [RealDate.UTC(2027, 5, 1, 4, 59), '2027-06-01 06:59', 1]]) {
          NOW = at1; assert.equal(ends(now, 'Europe/Berlin')[3], 'Until morninguntil 7:00 AM'); await press(dialog(), 'Until morning'); await flush(); assert.equal(SENT[0][1].minutes, minutes, now) }
        // A pause that ends in a bedtime doesn't bring the internet back.
        NOW = RealDate.UTC(2026, 11, 30, 19); const T = [[3], [4]].map(days => ends('2026-12-30 19:00', 'UTC', {bedtimes: [{days, from: '20:30', to: '08:00'}]}));
        assert.deepEqual(T[0], ['30 minutesuntil 7:30 PM', '1 houruntil 8:00 PM', '2 hoursuntil 9:00 PM, then bedtime', 'Until morninguntil 7:00 AM, then bedtime']); assert.deepEqual(T[1].filter(t => /bedtime/.test(t)), []);
        assert.ok(ends('2026-12-30 19:00', 'UTC', {bedtimes: [{days: [3], from: '19:15', to: '19:15'}]}).every(t => /then bedtime$/.test(t)));
        // With the seconds, which the blocker's "now" doesn't have: read at 18:59:50, and it is 19:00:20 now.
        const at2 = RealDate.UTC(2026, 11, 30, 18, 59, 50), late2 = hi => { NOW = at2; ends('2026-12-30 18:59', 'UTC', {bedtimes: [{days: [3], from: '20:00', to: '21:00'}]}); if (hi) HI = {...aHist([]), now: (at2 + 3 * 6e4) / 1000, _at: NOW}; NOW += 30e3; dialog().close(); press(document.querySelector('#app'), 'Pause the internet of Kids'); return text(inside(dialog(), 'button')[1]) };
        assert.equal(late2(), '1 houruntil 8:00 PM, then bedtime');
        // A browser clock that is far off, or doesn't fit to the minute the blocker said: that minute counts.
        assert.equal(late2(1), '1 houruntil 8:00 PM, then bedtime'); NOW = at2; S = {...S, now: '2026-12-30 18:57', _at: NOW}; HI = null; assert.equal(wallTi(wall()), '6:57 PM'); S.now = '2026-12-30 19:02'; assert.equal(wallTi(wall()), '7:02 PM');
        NOW = RealDate.UTC(2026, 11, 30, 19);
        // Not more than a week.
        const late1 = {state: 'bedtime', bedtime: {until: NOW / 1000 + 10080 * 60 - 3 * 3600, untilText: 'Wed 16:00'}}; assert.deepEqual(ends('2026-12-30 19:00', 'UTC', {bedtimes: [], ...late1}, 'Keep off longer: Kids').map(t => t.split(' longer')[0]), ['1 hour', '2 hours', 'Until I resume it', 'Cancel']);
        // Without an end.
        ends('2026-12-30 19:00', 'UTC', {state: 'bedtime', bedtime: {}}, 'Keep off longer: Kids'); assert.match(text(dialog()), /This bedtime never ends\. If you change it, a pause still goes on\./);
        """)

    def test_bedtimes_that_are_easily_misread(self):
        self.run_page(self.FAMILY + r"""
        const b = (days, from, to) => ({days, from, to}), all = [0, 1, 2, 3, 4, 5, 6];
        for (const [x, words1, note1] of [
          [b([6], '21:00', '07:00'), 'Sat, 9:00 PM to 7:00 AM', null], [b([6], '05:00', '07:00'), 'Sat, 5:00 AM to 7:00 AM', null],
          [b([0], '01:00', '06:00'), 'Night from Sat to Sun, 1:00 AM to 6:00 AM', 'It starts after midnight. For Sunday this is the night from Saturday to Sunday.'],
          [b([0, 6], '00:00', '06:00'), 'Nights, Fri and Sat, 12:00 AM to 6:00 AM', 'It starts after midnight. For Saturday this is the night from Friday to Saturday.'], [b(all, '04:59', '06:00'), 'Every night, 4:59 AM to 6:00 AM', /^It starts after midnight/],
          [b([1], '21:00', '21:00'), 'Mon, 24 hours from 9:00 PM', 'Start and end are the same: 24 hours without internet.'], [b(all, '21:00', '21:00'), 'Every day, 24 hours from 9:00 PM', /on every day: this bedtime never ends\./],
          [b([], '01:00', '02:00'), null, null], [b([1], '', '02:00'), null, null],
        ]) { if (words1) assert.equal(bedWords(x), words1); if (note1 instanceof RegExp) assert.match(bedNote(x), note1); else assert.equal(bedNote(x), note1) }
        home1({}, {}, aProfile({bedtimes: [b([0], '01:00', '06:00')]})); press(document.querySelector('#app'), 'Edit the profile Kids'); assert.match(text(dialog()), /this is the night from Saturday to Sunday/);
        """)

    def test_a_new_profile_needs_only_a_name(self):
        self.run_page(self.FAMILY + r"""
        home1(); press(document.querySelector('#app'), 'New profile'); assert.ok(inside(dialog(), 'details').every(d => !('open' in d.at))); assert.match(text(dialog()), /harder, not impossible/);
        await save('Create'); assert.match(text(dialog()), /Give the profile a name/); assert.deepEqual(SENT, []);
        dialog().querySelector('#fn').value = 'x'.repeat(33); await save('Create'); assert.match(text(dialog()), /up to 32 characters/);
        dialog().querySelector('#fn').value = ' Teens '; await save('Create'); assert.deepEqual(sent(), [{name: 'Teens', services: [], safeSearch: false, youtube: 'any', bedtimes: [], allow: [], block: []}]); assert.ok(!dialog()); assert.match(said(), /“Teens” is ready/);
        // With everything. What is chosen stands next to each part.
        home1(); press(document.querySelector('#app'), 'New profile'); const d = dialog(); d.querySelector('#fn').value = 'Teens';
        tick('Xbox', true); assert.match(text(d), /servicesXbox.*Minecraft Education/); tick('YouTube', true); tick('Xbox', false); assert.doesNotMatch(text(d), /Minecraft Education/);
        press(d, 'Add a bedtime'); assert.match(text(d), /BedtimesSun to Thu, 9:00 PM to 7:00 AM/); press(d, 'Sunday'); press(d, 'Add another'); assert.match(text(d), /BedtimesMon to Thu, 9:00 PM to 7:00 AM; Fri and Sat, 10:00 PM to 7:00 AM/); press(d, 'Remove bedtime 2');
        press(d, 'Safe search'); inside(d, 'select').find(s => s.at['aria-label'] === 'YouTube').onchange({target: {value: 'strict'}}); assert.match(text(d), /Safe search on, YouTube strictly filtered/);
        tick('Laptop', true); tick('Sam', true); assert.match(text(d), /SamNow in “Kids”/); tick('Sam', false); tick('192.168.1.20', true); assert.match(text(d), /192\.168\.1\.20: private Wi-Fi address/);
        const i = d.querySelector('#fs'); i.value = 'nonsense'; press(d, 'Block'); assert.match(text(d), /Enter a web address/); i.value = 'https://Games.example/x'; press(d, 'Block'); assert.equal(i.value, ''); i.value = 'games.example'; press(d, 'Allow'); i.value = 'a.example'; press(d, 'Block');
        i.value = 'left.example'; await save('Create'); assert.deepEqual(sent(), []); assert.match(text(d), /Choose “Block” or “Allow” for this site/); i.value = '';
        await save('Create'); assert.deepEqual(sent(), [{name: 'Teens', services: ['youtube'], safeSearch: true, youtube: 'strict', bedtimes: [{days: [1, 2, 3, 4], from: '21:00', to: '07:00'}], allow: ['games.example'], block: ['a.example'], devices: ['aa:bb:cc:dd:ee:31', '192.168.1.20']}]);
        // A bedtime without an evening is none.
        home1({}, {}, aProfile({bedtimes: [{days: [1], from: '21:00', to: '07:00'}]})); press(document.querySelector('#app'), 'Edit the profile Kids'); press(dialog(), 'Monday'); assert.match(text(dialog()), /Bedtimesnot complete/); await save(); assert.deepEqual(sent(), []); assert.match(said(), /at least one day/);
        for (const [x, w] of [[[0, 1, 2, 3, 4, 5, 6], 'Every day'], [[0, 6], 'Sat and Sun'], [[0, 5, 6], 'Fri to Sun'], [[1, 3], 'Mon and Wed'], [[1], 'Mon'], [[0, 1, 3], 'Mon, Wed, and Sun']]) assert.equal(dayWords(x), w);
        """)

    def test_an_edit_sends_only_what_was_changed(self):
        self.run_page(self.FAMILY + r"""
        const edit1 = (...a) => { home1(...a); press(document.querySelector('#app'), 'Edit the profile Kids'); return dialog() };
        edit1(); await save(); assert.deepEqual(sent(), [{id: 1, was: 'Kids'}]);
        let d = edit1(); d.querySelector('#fn').value = 'Children'; tick('Xbox', true); await save(); assert.deepEqual(sent(), [{name: 'Children', services: ['tiktok', 'xbox'], id: 1, was: 'Kids'}]);
        // Own sites go together or not at all.
        d = edit1(); press(d, 'Remove school.example'); await save(); assert.deepEqual(sent(), [{allow: [], block: [], id: 1, was: 'Kids'}]);
        // Devices: put into the list that is there by then, so one that was added elsewhere stays.
        d = edit1(); tick('Sam', false); tick('Laptop', true); GET['/api/profiles'] = () => someProfiles({}, aProfile({devices: ['aa:bb:cc:dd:ee:12', '192.168.1.20', 'aa:bb:cc:dd:ee:99']}));
        await save(); assert.deepEqual(sent(), [{devices: ['192.168.1.20', 'aa:bb:cc:dd:ee:99', 'aa:bb:cc:dd:ee:31'], id: 1, was: 'Kids'}]);
        // An address that another device has by now: nothing is sent.
        const other = [C[0], {...C[1], profile: undefined}, C[2]]; d = edit1({}, {clients: other}, aProfile({devices: []})); tick('192.168.1.20', true); GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({clients: [C[0], {...C[1], mac: 'aa:00:00:00:00:77'}], family: {profiles: 1}});
        await save(); assert.deepEqual(sent(), []); assert.match(said(), /Another device may have this address now/); assert.ok(dialog());
        // A stored device that the list doesn't have is shown by its address and can be taken out.
        d = edit1({}, {}, aProfile({devices: ['02:00:00:00:00:77']})); assert.match(text(d), /02:00:00:00:00:77: private Wi-Fi address/); tick('02:00', false); await save(); assert.deepEqual(sent()[0].devices, []);
        // Closing changes nothing in the list on the page.
        d = edit1(); press(d, 'Remove school.example'); press(d, 'Remove bedtime 1'); press(d, 'Cancel'); assert.equal(PR.profiles[0].allow.length, 1); assert.equal(PR.profiles[0].bedtimes.length, 1); assert.deepEqual(SENT, []);
        """)

    def test_two_browsers_change_a_profile(self):
        self.run_page(self.FAMILY + r"""
        const open1 = (...a) => { home1(...a); press(document.querySelector('#app'), 'Edit the profile Kids'); return dialog() }, there = (...p) => (GET['/api/profiles'] = () => someProfiles(p.length ? {} : {profiles: []}, ...p));
        // The same part was changed there: nothing is sent, and it says what is different.
        let d = open1(); tick('Xbox', true); there(aProfile({services: ['tiktok', 'youtube'], bedtimes: []})); await save(); assert.deepEqual(SENT, []); assert.ok(dialog());
        assert.match(text(d), /“Kids” was changed elsewhere in the meantime\. There: YouTube is blocked; there are no bedtimes\. Nothing was saved\. Save again to replace that/); assert.equal(said(), ''); assert.equal(document.activeElement, d.querySelector('h2')); assert.doesNotMatch(text(d), /back to Everyone|Save as a new/);
        await save(); assert.deepEqual(sent().map(j => [j.id, j.was, j.services, j.bedtimes.length]), [[1, 'Kids', ['tiktok', 'xbox'], 1]]); assert.ok(!dialog());
        // Changed once more after that: asked again.
        d = open1(); tick('Xbox', true); there(aProfile({services: []})); await save(); there(aProfile({services: [], safeSearch: false})); await save(); assert.deepEqual(SENT, []); assert.match(text(d), /There: safe search is off\. Nothing/); await save(); assert.equal(sent().length, 1);
        // A device that was added there after the question would lose its limits: asked again too.
        d = open1(); tick('Xbox', true); there(aProfile({services: []})); await save(); there(aProfile({services: [], devices: ['aa:bb:cc:dd:ee:12', '192.168.1.20', 'aa:bb:cc:dd:ee:31']})); await save(); assert.deepEqual(SENT, []); assert.match(text(d), /There: Laptop was added\. Nothing.*If you replace it, Laptop goes back to Everyone/);
        // Each difference by its name, a site that changed sides only once, and many of them in short.
        const base = {services: ['tiktok'], youtube: 'any', safeSearch: false, allow: ['a.example', 'b.example'], block: ['c.example'], bedtimes: []};
        for (const [o, t, more = ''] of [
          [{services: ['xbox', 'youtube']}, 'YouTube and Xbox are blocked; TikTok isn’t blocked any more'], [{youtube: 'strict'}, 'YouTube is strictly filtered'], [{safeSearch: true}, 'safe search is on'], [{helpPause: true}, 'its devices may pause ad blocking on the help page'],
          [{allow: ['b.example'], block: ['a.example', 'c.example']}, 'a.example is blocked'], [{block: []}, 'c.example isn’t blocked any more'], [{allow: ['a.example']}, 'b.example isn’t allowed any more'], [{allow: ['a.example', 'b.example', ...'defghi'].map(x => x)}, 'd, e, f, g, and 2 more are allowed'],
          [{bedtimes: [{days: [0, 1, 2, 3, 4], from: '21:00', to: '07:00'}]}, 'bedtime: Sun to Thu, 9:00 PM to 7:00 AM'], [{bedtimes: [{days: [0, 1, 2, 3, 4], from: '21:00', to: '07:00'}, {days: [6], from: '01:00', to: '07:00'}]}, 'bedtimes: Sun to Thu, 9:00 PM to 7:00 AM and Night from Fri to Sat, 1:00 AM to 7:00 AM'],
          [{devices: ['192.168.1.31']}, 'Laptop was added; Sam and 192.168.1.20 were removed', ' If you replace it, Laptop goes back to Everyone, without limits.'], [{devices: ['192.168.1.12', '192.168.1.20']}, ''],
        ]) { d = open1({}, {}, aProfile(base)); tick('Xbox', true); reply = () => { there(aProfile({...base, ...o})); return [409, 'this profile was changed or replaced meanwhile: reload the page'] }; await save(); assert.equal(text(d.querySelector('.nx')), '“Kids” was changed elsewhere in the meantime.' + (t && ` There: ${t}.`) + ' Nothing was saved. Save again to replace that with what is shown here.' + more) }
        // Another part, or the same in another order: no question.
        for (const o of [{youtube: 'strict'}, {devices: ['aa:bb:cc:dd:ee:12']}]) { open1(); tick('Xbox', true); there(aProfile(o)); await save(); assert.deepEqual(sent(), [{services: ['tiktok', 'xbox'], id: 1, was: 'Kids'}]) }
        open1({}, {}, aProfile({services: ['tiktok', 'xbox']})); tick('YouTube', true); there(aProfile({services: ['xbox', 'tiktok']})); await save(); assert.equal(sent().length, 1);
        // Renamed, with a device in common: replacing is the first choice, and it says who loses the limits.
        d = open1(); d.querySelector('#fn').value = 'Mine'; tick('Xbox', true); there(aProfile({name: 'Theirs', devices: ['aa:bb:cc:dd:ee:12', 'aa:bb:cc:dd:ee:31']})); await save(); assert.deepEqual(SENT, []);
        assert.match(text(d), /This profile is “Theirs” now\. Someone renamed it, or it is another profile\. Nothing was saved\. If you replace it, Laptop goes back to Everyone, without limits\./); assert.match(text(d), /servicesTikTok and Xbox/); assert.equal(d.querySelector('#fn').value, 'Mine');
        assert.deepEqual(words(d).slice(-3), ['Cancel', 'Replace “Theirs”', 'Save as a new profile']); assert.ok(button(d, 'Replace').at.class.includes('main')); assert.ok(!words(d).includes('Delete this profile'));
        tick('Laptop', true); assert.doesNotMatch(text(d), /back to Everyone/); tick('Laptop', false);
        await save('Replace'); let j = sent()[0]; assert.equal(j.was, 'Theirs'); assert.equal(j.id, 1); assert.equal(j.name, 'Mine'); assert.equal(j.bedtimes.length, 1); assert.deepEqual(j.devices.sort(), ['192.168.1.20', 'aa:bb:cc:dd:ee:12']);
        // Changed once more under its new name: still another profile.
        d = open1(); tick('Xbox', true); there(aProfile({name: 'Theirs'})); await save(); there(aProfile({name: 'Theirs', services: []})); await save('Replace'); assert.deepEqual(SENT, []); assert.match(text(d), /This profile is “Theirs” now/); assert.deepEqual(words(d).slice(-2), ['Replace “Theirs”', 'Save as a new profile']);
        // Nothing in common: its number was used again. A new one is the first choice.
        d = open1(); tick('Xbox', true); there(aProfile({name: 'Guests', devices: ['aa:bb:cc:dd:ee:31']})); await save(); assert.deepEqual(words(d).slice(-3), ['Cancel', 'Save as a new profile', 'Replace “Guests”']); assert.ok(button(d, 'Save as').at.class.includes('main'));
        await save('Save as'); j = sent()[0]; assert.ok(!('id' in j) && !('was' in j)); assert.equal(j.name, 'Kids'); assert.deepEqual(j.devices.sort(), ['192.168.1.20', 'aa:bb:cc:dd:ee:12']); assert.match(said(), /“Kids” is ready/);
        // Deleted: as a new one, and there is nothing to delete.
        d = open1(); there(); await save(); assert.deepEqual(SENT, []); assert.match(text(d), /was deleted elsewhere\. Nothing was saved\. Save again to create it anew/); assert.ok(!words(d).includes('Delete this profile'));
        await save('Create'); j = sent()[0]; assert.ok(!('id' in j) && !('was' in j)); assert.deepEqual(j.devices.sort(), ['192.168.1.20', 'aa:bb:cc:dd:ee:12']); assert.equal(j.name, 'Kids');
        // Changed between the look and the save.
        d = open1(); tick('Xbox', true); reply = () => { there(aProfile({name: 'Theirs'})); return [409, 'this profile was changed or replaced meanwhile: reload the page'] }; await save(); assert.equal(SENT.length, 1); assert.match(text(d), /This profile is “Theirs” now/);
        // The same, but the list can't be read again: only the reason, and nothing about how it is there.
        d = open1(); tick('Xbox', true); reply = () => { GET['/api/profiles'] = () => 503; return [409, 'this profile was changed or replaced meanwhile: reload the page'] }; await save(); assert.equal(dialog(), d); assert.doesNotMatch(text(d.querySelector('form')), /elsewhere/); assert.match(said(), /changed or replaced meanwhile/);
        // A name that is taken is another 409: only the reason.
        d = open1(); reply = () => [409, 'there is already a profile with this name']; await save(); assert.match(said(), /There is already a profile with this name/); assert.doesNotMatch(text(d), /elsewhere|now\./);
        // Unticked by its address, and stored by its hardware address meanwhile: it is out all the same.
        const known1 = [C[0], {...C[1], key: 'mac', profile: 1}, C[2]]; d = open1({}, {clients: known1}); tick('192.168.1.20', false); there(aProfile({devices: ['aa:bb:cc:dd:ee:12', '02:bb:cc:dd:ee:20']})); await save(); assert.deepEqual(sent()[0].devices, ['aa:bb:cc:dd:ee:12']);
        // Stored twice: one device, and both go.
        d = open1({}, {}, aProfile({devices: ['192.168.1.12', 'aa:bb:cc:dd:ee:12']})); assert.equal(text(card1(1)).match(/Sam/g).length, 1); assert.match(text(d), /DevicesSam[^,]*Sam/); tick('Sam', false); assert.match(text(d), /DevicesNone yet/); await save(); assert.deepEqual(sent()[0].devices, []);
        // Deleting counts what is there now, and the way back leads to the form.
        d = open1(); tick('Xbox', true); there(aProfile({devices: ['aa:bb:cc:dd:ee:12', '192.168.1.20', '192.168.1.31']})); await press(d, 'Delete this profile'); assert.match(text(dialog()), /Delete “Kids”\?3 devices go back to Everyone, without limits/); assert.equal(text(document.activeElement), 'Cancel'); assert.deepEqual(SENT, []);
        press(dialog(), 'Cancel'); assert.equal(dialog(), d); assert.match(text(d), /servicesTikTok and Xbox/);
        await press(d, 'Delete this profile'); reply = () => [200, 'x']; await press(dialog(), 'Delete'); await flush(); assert.deepEqual(SENT, [['/api/profiles/remove', {id: 1, was: 'Kids'}]]); assert.ok(!dialog()); assert.match(said(), /“Kids” is deleted/);
        for (const gone of [[], [aProfile({name: 'Theirs'})]]) { d = open1(); there(...gone); await press(d, 'Delete this profile'); assert.equal(dialog(), d); assert.match(said(), /“Kids” was renamed or deleted elsewhere/); assert.deepEqual(SENT, []) }
        """)

    def test_a_device_is_not_pulled_out_of_another_profile(self):
        self.run_page(self.FAMILY + r"""
        // "strict" has these devices on the blocker now, and Kids and Guests what is left.
        const SAM = 'aa:bb:cc:dd:ee:12', LAP = 'aa:bb:cc:dd:ee:31', strict = (...devices) => [aProfile({devices: [SAM, '192.168.1.20'].filter(x => !devices.includes(x))}), aProfile({id: 2, name: 'Guests', services: [], bedtimes: [], devices: []}), aProfile({id: 3, name: 'Strict', devices})];
        const now1 = (P, more = {}) => { GET['/api/profiles'] = () => someProfiles({}, ...P); GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({family: {profiles: P.length}, clients: C.map(c => ({...c, profile: (P.find(p => p.devices.includes(c.mac) || p.devices.includes(c.ip)) || {}).id})), ...more}) };
        const open1 = (w = 'Edit the profile Kids') => { home1({}, {}, ...strict()); press(document.querySelector('#app'), w); return dialog() }, top1 = d => text(d.querySelector('.nx')), line = (d, w) => text(inside(d, 'label').find(x => text(x).startsWith(w)));
        // The form: nothing is sent, it says where the device is, and saving again is the decision.
        let d = open1(); tick('Laptop', true); now1(strict(LAP)); await save(); assert.deepEqual(SENT, []); assert.equal(top1(d), 'Laptop is in “Strict” now. Nothing was saved. Save again to move it to “Kids”.'); assert.match(line(d, 'Laptop'), /Now in “Strict”$/); assert.equal(said(), ''); assert.equal(document.activeElement, d.querySelector('h2'));
        press(d, 'Cancel'); assert.match(text(dialog()), /Drop your changes/); press(dialog(), 'Keep editing');
        await save(); assert.deepEqual(sent(), [{devices: [SAM, '192.168.1.20', LAP], id: 1, was: 'Kids'}]); assert.ok(!dialog());
        // Moved once more after that: asked again.
        d = open1(); tick('Laptop', true); now1(strict(LAP)); await save(); const P2 = strict(); P2[1].devices = [LAP]; now1(P2); await save(); assert.deepEqual(SENT, []); assert.match(top1(d), /^Laptop is in “Guests” now\./);
        // Shown before as in that profile, or put into this one meanwhile: no question.
        home1({}, {clients: C.map(c => c.name === 'Laptop' ? {...c, profile: 3} : c)}, ...strict(LAP)); press(document.querySelector('#app'), 'Edit the profile Kids'); assert.match(line(dialog(), 'Laptop'), /Now in “Strict”$/); tick('Laptop', true); now1(strict(LAP)); await save(); assert.equal(sent().length, 1);
        d = open1(); tick('Laptop', true); const P3 = strict(); P3[0].devices.push(LAP); now1(P3); await save(); assert.equal(sent().length, 1);
        // A new profile, with two devices from two places.
        d = open1('New profile'); d.querySelector('#fn').value = 'Mine'; tick('Laptop', true); tick('Sam', true); const P4 = strict(LAP); P4[0].devices = []; P4[1].devices = [SAM]; now1(P4); await save('Create'); assert.deepEqual(SENT, []); assert.match(top1(d), /in “Strict” now/); assert.match(top1(d), /Sam is in “Guests” now/); assert.match(top1(d), /Save again to move them to “Mine”\.$/); await save('Create'); assert.equal(sent()[0].devices.length, 2);
        // It left the profile that was shown.
        home1({}, {clients: C.map(c => c.name === 'Laptop' ? {...c, profile: 3} : c)}, ...strict(LAP)); press(document.querySelector('#app'), 'Edit the profile Kids'); tick('Laptop', true); now1(strict()); await save(); assert.match(top1(dialog()), /^Laptop is in no profile now\./);
        // Only a limit is changed: devices that somebody moved stay where they are.
        d = open1(); tick('Xbox', true); now1(strict(SAM)); await save(); assert.deepEqual(sent(), [{services: ['tiktok', 'xbox'], id: 1, was: 'Kids'}]);
        d = open1(); tick('Laptop', true); now1(strict(SAM)); await save(); assert.deepEqual(sent(), [{devices: ['192.168.1.20', LAP], id: 1, was: 'Kids'}]);
        // After a clash: who leaves another profile is in the note, and the next save is the decision.
        d = open1(); tick('Xbox', true); const P5 = strict(SAM); P5[0].services = []; now1(P5); await save(); assert.deepEqual(SENT, []); assert.match(top1(d), /TikTok isn’t blocked any more; Sam was removed\..* Then Sam leaves “Strict”\.$/); assert.match(line(d, 'Sam'), /Now in “Strict”$/); tick('Sam', false); assert.doesNotMatch(top1(d), /leaves/); tick('Sam', true); await save(); assert.equal(sent()[0].devices.length, 2);
        // Moved after the note: asked again.
        d = open1(); tick('Xbox', true); const P6 = strict(); P6[0].services = []; now1(P6); await save(); assert.doesNotMatch(top1(d), /leaves/); const P7 = strict(LAP); P7[0].services = []; now1(P7); tick('Laptop', true); await save(); assert.deepEqual(SENT, []); assert.match(top1(d), /Laptop is in “Strict” now\./);
        // As a new profile: the shared devices leave the one that has the number now.
        d = open1(); tick('Xbox', true); const P8 = strict(); P8[0].name = 'Teens'; now1(P8); await save(); assert.match(top1(d), /This profile is “Teens” now.* If you save a new one, .*Sam.* leave “Teens”\.$/);
        const P10 = strict(SAM); P10[0].name = 'Teens'; now1(P10); await save('Save as'); assert.deepEqual(SENT, []); assert.match(top1(d), /“Teens” now.* Sam is in “Strict” now\. Nothing was saved\. Save again to move it to “Kids”\..* Then Sam leaves “Strict”\.$/); await save('Save as'); assert.equal(sent()[0].devices.length, 2);
        // Deleted, and its devices are elsewhere.
        d = open1(); now1(strict(SAM).slice(1)); await save(); assert.match(top1(d), /was deleted elsewhere.* Then Sam leaves “Strict”\.$/);
        // The device list: what was chosen there, for a device that is somewhere else by now.
        const sel1 = () => inside(document.querySelector('#app'), 'select').find(x => /^Profile of/.test(x.at['aria-label'])), move = async v => { sel1().onchange({target: {value: v}}); await flush() };
        st.dopen = '192.168.1.31'; reply = () => [200, 'ok']; home1({}, {}, ...strict()); now1(strict(LAP)); await move('2'); assert.deepEqual(SENT, []); assert.match(said(), /Laptop is in “Strict” now\. Nothing was changed\. Choose again to move it\./); assert.equal(inside(sel1(), 'option').find(o => o.hasAttribute('selected')).at.value, '3');
        await move('2'); assert.deepEqual(SENT.map(x => x[1]), [{device: LAP, id: '2', was: 'Guests'}]);
        for (const [P, v] of [[strict(), '2'], [strict(LAP), '3']]) { home1({}, {}, ...strict()); now1(P); await move(v); assert.equal(SENT.length, 1, v) }
        home1({}, {}, ...strict()); GET['/api/profiles'] = () => 503; await move('2'); assert.deepEqual(SENT, []);
        // The page and the blocker see it differently, as after a restart: asked once at most, then it is done.
        const odd1 = (P, clients) => { now1(P, {clients}); HI = null };
        for (const [P, clients, v, asks] of [[strict(LAP), [C[0], C[1], {...C[2], profile: 0}], '2', 0], [strict(LAP), [C[0], C[1], {...C[2], key: 'ip', profile: 0}], '2', 0], [strict(), [C[0], C[1], {...C[2], profile: 3}], '2', 1], [strict(LAP), [C[0], C[1], {...C[2], profile: 9}], '2', 0]]) {
          home1({}, {}, ...strict()); odd1(P, clients); for (let i = 0; i < asks; i++) { await move(v); assert.deepEqual(SENT, []) } await move(v); assert.equal(SENT.length, 1, JSON.stringify(clients[2])) }
        // Not in the list of clients: the profile that has it is shown, so it isn't asked about.
        S.clients = [C[0]]; PR = someProfiles({}, ...strict(LAP)); assert.equal(listed({ip: '192.168.1.31', mac: LAP, key: 'mac'}).name, 'Strict'); assert.equal(listed({ip: '192.168.1.77', mac: ''}), undefined);
        // The form, for a device the blocker hasn't seen since its restart, and after a clash.
        for (const same of [1, 0]) {
          d = open1(); tick('Laptop', true); if (!same) tick('Xbox', true); const P = strict(LAP); if (!same) P[0].services = []; odd1(P, [C[0], C[1]]); await save(); assert.deepEqual(SENT, []); assert.match(top1(d), same ? /is in “Strict” now/ : /leaves “Strict”/); await save(); assert.equal(sent().length, 1, 'same ' + same); assert.ok(!dialog()) }
        // In two profiles, by each of its addresses: the one that counts on the blocker.
        for (const [profile, name] of [[1, 'Kids'], [2, 'Guests'], [0, 'Kids']]) { const P = strict(); P[1].devices = ['192.168.1.12']; home1({}, {clients: [{...C[0], profile}]}, ...P); assert.equal(place({xs: [SAM], d: devices().list[0]}).name, name) }
        // Unticked again: nothing would be moved, so nothing is said about it. Of two only one is left.
        d = open1(); tick('Laptop', true); now1(strict(LAP)); await save(); tick('Laptop', false); assert.doesNotMatch(text(d), /Save again|now\./); tick('Laptop', true); assert.match(top1(d), /Laptop is in “Strict” now\..*move it/); tick('Laptop', false); press(d, 'Cancel'); assert.ok(!dialog());
        d = open1('New profile'); d.querySelector('#fn').value = 'Mine'; tick('Laptop', true); tick('Sam', true); now1(P4); await save('Create'); assert.match(top1(d), /move them/); tick('Sam', false); assert.equal(top1(d), 'Laptop is in “Strict” now. Nothing was saved. Save again to move it to “Mine”.');
        // The number is another profile's by now: the name counts too, and so does the number of a new one with that name.
        for (const b of [{id: 1, name: 'B'}, {id: 2, name: 'A'}, undefined]) assert.ok(!samePl({id: 1, name: 'A'}, b) && !samePl(b, {id: 1, name: 'A'}));
        const P11 = strict(); P11[1].name = 'Others'; P11[1].devices = [LAP]; const guests = strict(); guests[1].devices = [LAP]; const inG = C.map(c => c.name === 'Laptop' ? {...c, profile: 2} : c);
        home1({}, {clients: inG}, ...guests); now1(P11); await move('3'); assert.deepEqual(SENT, []); assert.match(said(), /Laptop is in “Others” now/); await move('3'); assert.equal(SENT.length, 1);
        home1({}, {clients: inG}, ...guests); press(document.querySelector('#app'), 'Edit the profile Kids'); tick('Laptop', true); now1(P11); await save(); assert.deepEqual(SENT, []); assert.match(top1(dialog()), /^Laptop is in “Others” now/); await save(); assert.equal(sent().length, 1);
        // Deleting: a device that came in while the question was open keeps its limits.
        d = open1(); await press(d, 'Delete this profile'); const P9 = strict(); P9[0].devices.push(LAP); now1(P9); await press(dialog(), 'Delete'); await flush(); assert.deepEqual(SENT, []); assert.match(said(), /“Kids” was changed elsewhere in the meantime\. Nothing was deleted/);
        // Resuming ends the pause that was shown, not a longer one.
        const paused = pause => aProfile({state: 'paused', pause});
        for (const [a, b, t] of [[{until: 9, untilText: '16:00'}, {until: 99, untilText: '22:00'}, 'is paused until 10:00 PM'], [{until: 9, untilText: '16:00'}, {}, 'is paused until you resume it'], [{}, undefined, 'isn’t paused any more']]) {
          home1({}, {}, paused(a)); now1([b ? paused(b) : aProfile()]); await press(document.querySelector('#app'), 'Resume the internet of Kids'); await flush(); assert.deepEqual(SENT, []); assert.equal(document.querySelector('.tst span').textContent, `“Kids” ${t}. Nothing was changed.`) }
        home1({}, {}, paused({})); GET['/api/profiles'] = () => 503; await press(document.querySelector('#app'), 'Resume the internet of Kids'); await flush(); assert.deepEqual(SENT, []);
        """)

    def test_a_form_with_changes_is_not_lost_by_accident(self):
        self.run_page(self.FAMILY + r"""
        const open1 = () => { home1(); press(document.querySelector('#app'), 'Edit the profile Kids'); return dialog() }, key1 = (d, key = 'Escape') => { let kept = 0; d.onkeydown({key, preventDefault: () => (kept = 1)}); return kept }, beside = d => d.onclick({target: d});
        // Nothing changed: every way out is open, also when a tick was taken back.
        let d = open1(); assert.equal(key1(d), 0); beside(d); assert.ok(!dialog()); d = open1(); tick('Xbox', true); tick('Xbox', false); tick('Sam', false); tick('Sam', true); press(d, 'Cancel'); assert.ok(!dialog());
        const ways = {box: () => tick('Xbox', true), device: () => tick('Laptop', true), out: () => tick('Sam', false), name: d => (d.querySelector('#fn').value = 'X'), site: d => (d.querySelector('#fs').value = 'a.b'), day: d => press(d, 'Sunday'), search: d => press(d, 'Safe search')};
        for (const k in ways) {
          d = open1(); ways[k](d); beside(d); assert.equal(dialog(), d, k); assert.equal(key1(d, 'a'), 0); assert.equal(key1(d), 1); assert.match(text(dialog()), /Drop your changes\?/); assert.equal(text(document.activeElement), 'Keep editing');
          assert.equal(key1(d), 1); assert.equal(document.querySelectorAll('dialog[open]').length, 2); press(dialog(), 'Keep editing'); assert.equal(dialog(), d);
          press(d, 'Cancel'); await press(dialog(), 'Drop them'); assert.ok(!dialog(), k); assert.deepEqual(SENT, []);
        }
        // While it is saved nothing is asked, and nothing is left over afterwards.
        for (const way of [d => assert.equal(key1(d), 1), d => press(d, 'Cancel'), beside]) { d = open1(); tick('Xbox', true); let go1; const held = new Promise(r => (go1 = r)); GET['/api/profiles'] = async () => (await held, someProfiles()); const s1 = save(); await flush(); way(d); assert.equal(dialog(), d); go1(); await s1; assert.ok(!dialog()); assert.equal(said(), 'Saved') }
        // Refused: it can be left again.
        d = open1(); tick('Xbox', true); reply = () => [507, 'x']; await save(); press(d, 'Cancel'); assert.match(text(dialog()), /Drop your changes/); d.close(); assert.ok(!dialog());
        // The title that a screen reader reads belongs to the dialog.
        d = open1(); assert.equal(d.querySelector('h2').id, d.at['aria-labelledby']); tick('Xbox', true); press(d, 'Cancel'); assert.notEqual(dialog().at['aria-labelledby'], d.at['aria-labelledby']);
        // The list is gone for a while after a new login: the form still draws.
        d = open1(); for (const p of [null, {err: 503}]) { PR = p; draw(); assert.match(text(d), /TikTok/) }
        """)

    def test_a_list_that_was_refused_is_not_taken_for_a_new_one(self):
        self.run_page(self.FAMILY + r"""
        home1(); assert.ok(await sure('live', 'prof')); GET['/api/profiles'] = () => 503; assert.ok(!(await sure('live', 'prof'))); assert.match(said(), /can’t say right now how things are, so nothing was changed/); assert.ok(!st.busy && !st.lost);
        // Nothing is sent from the old list, and what is typed stays.
        home1(); press(document.querySelector('#app'), 'Edit the profile Kids'); tick('Laptop', true); GET['/api/profiles'] = () => 503; await save(); assert.deepEqual(sent(), []); assert.ok(dialog());
        // It is there again.
        GET['/api/profiles'] = () => someProfiles(); await save(); assert.equal(sent().length, 1); assert.ok(!dialog());
        // The long answer has the short one in it.
        home1(); REFUSED.add('live'); assert.ok(await fresh('full', 'live'));
        """)

    def test_a_profile_is_sent_as_json_and_a_form_as_a_form(self):
        self.run_page(r"""
        let H, body; globalThis.XMLHttpRequest = class { open() { H = {}; } setRequestHeader(k, v) { H[k] = v } getResponseHeader() {} send(b) { body = b; this.status = 200; this.responseText = 'ok'; this.onload() } };
        assert.ok((await realPost('/api/profiles', '{"name":"Kids"}')).ok); assert.deepEqual(H, {'X-Requested-With': 'adblock', 'Content-Type': 'application/json'}); assert.equal(body, '{"name":"Kids"}');
        await realPost('/api/profiles/pause', {id: 1}); assert.deepEqual(H, {'X-Requested-With': 'adblock'}); assert.equal(String(body), 'id=1');
        // A refusal without a word is still an answer.
        const say = async (status, text = '') => { globalThis.XMLHttpRequest.prototype.send = function () { this.status = status; this.responseText = text; this.onload() }; return plain((await realPost('/x')).text) };
        assert.match(await say(413), /more than the blocker can take at once\./); assert.match(await say(500), /The blocker refused this without a reason \(error 500\)\./); assert.equal(await say(409, 'no'), 'No.'); assert.match(await say(0), /didn’t answer/);
        assert.equal((await realPost('/x')).status, 0); assert.match(plain(new Refused(500, '').message), /error 500/);
        """)

    def test_a_device_moves_to_a_profile(self):
        self.run_page(self.FAMILY + r"""
        const move = async (ip, v) => { const s = inside(document.querySelector('#app'), 'select').find(x => /^Profile of/.test(x.at['aria-label'])); assert.ok(s, ip); s.onchange({target: {value: v}}); await flush() };
        for (const [ip, v, data] of [['192.168.1.12', '2', {device: 'aa:bb:cc:dd:ee:12', id: '2', was: 'Guests'}], ['192.168.1.12', '0', {device: 'aa:bb:cc:dd:ee:12', id: '0'}], ['192.168.1.20', '2', {device: '192.168.1.20', id: '2', was: 'Guests'}]]) {
          st.dopen = ip; home1(); reply = () => [200, 'the device now belongs to Guests']; await move(ip, v); assert.deepEqual(SENT, [['/api/profiles/device', data]]); assert.match(said(), /The device now belongs to Guests\./);
        }
        // The number of the chosen profile means another one by now: only what was shown is meant.
        st.dopen = '192.168.1.12'; home1(); reply = () => [409, 'x']; const sel1 = inside(document.querySelector('#app'), 'select').find(x => /^Profile of/.test(x.at['aria-label'])), on1 = sel1.onchange; PR = someProfiles({}, aProfile(), aProfile({id: 2, name: 'Others'})); on1({target: {value: '2'}}); await flush(); assert.equal(SENT[0][1].was, 'Guests');
        home1(); await moveTo({ip: '192.168.1.12', mac: 'aa:bb:cc:dd:ee:12'}, '7'); await flush(); assert.deepEqual(SENT, []);
        // The own device into a profile without internet: asked first.
        const off1 = aProfile({state: 'paused', pause: {}, devices: []}); st.dopen = '192.168.1.31'; home1({}, {}, off1); await move('192.168.1.31', '1'); assert.deepEqual(SENT, []); assert.match(text(dialog()), /device you’re using\. “Kids” has no internet now: Paused until you resume it\./); await press(dialog(), 'Move it'); await flush(); assert.equal(SENT.length, 1);
        home1({}, {}, off1); press(document.querySelector('#app'), 'Edit the profile Kids'); tick('Laptop', true); assert.match(text(dialog()), /device you’re using\. It loses internet: Paused/); st.dopen = '192.168.1.20';
        // Someone else has the address by now.
        home1(); GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({clients: [{...C[1], mac: 'aa:00:00:00:00:77'}], family: {profiles: 2}}); await move('192.168.1.20', '2'); assert.deepEqual(SENT, []); assert.match(said(), /Another device may have this address now/);
        // The hardware address turns out to stand for several devices: by its address then.
        st.dopen = '192.168.1.12'; home1(); reply = (p, d) => { if (!d.device.includes(':')) return [200, 'ok']; GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({clients: [{...C[0], key: 'ip'}], family: {profiles: 2}}); return [400, 'several devices share this hardware address (a repeater?): use the IP address'] };
        await move('192.168.1.12', '2'); assert.deepEqual(SENT.map(x => x[1].device), ['aa:bb:cc:dd:ee:12', '192.168.1.12']);
        """)

    def test_why_names_the_profile(self):
        self.run_page(self.FAMILY + r"""
        home1(); at('activity'); const w = y => ({id: 'x', r: {n: 'a.example', ip: '192.168.1.12', o: /bedtime|pause/.test(y.by) ? 'c' : /allow/.test(y.by) ? 's' : 'q', t: NOW}, data: {profile: 'Kids', profileId: 1, outcome: 'blocked', ...y}});
        for (const [y, t] of [
          [{by: 'bedtime', until: 1, untilText: '07:00'}, 'Bedtime of Kids until 7:00 AM.'], [{by: 'bedtime'}, 'Bedtime of Kids.'],
          [{by: 'profile_pause', untilText: '22:00', then: {untilText: '07:00'}}, 'The internet of Kids is paused until 10:00 PM, then bedtime until 7:00 AM.'], [{by: 'profile_pause'}, 'The internet of Kids is paused.'],
          [{by: 'profile_block', rule: 'example'}, 'The profile Kids blocks example, which covers every name under it.'], [{by: 'profile_allow', rule: 'a.example', outcome: 'forwarded'}, 'The profile Kids allows a.example.'],
          [{by: 'service', service: 'Instagram, Facebook and Messenger'}, 'Blocked for Kids: Instagram, Facebook and Messenger.'],
          [{by: 'safe_search', outcome: 'rewritten'}, 'Kids gets it with safe search.'], [{by: 'safe_search'}, 'It has no safe search, so it is blocked for Kids.'],
          [{by: 'private_relay'}, 'Apple’s Private Relay is off for Kids, because lookups would get past the limits.'],
        ]) { assert.equal(text(because(w(y))), t); const a = words([whyActs(w(y))].flat().filter(Boolean)); assert.deepEqual(a, y.by === 'private_relay' ? [] : ['Go to profiles'], y.by) }
        assert.match(text(because(w({by: 'none', outcome: 'forwarded', bansIncomplete: true}))), /Not on any list.* A pause may be missing or on the wrong device, because the saved pauses can’t be read\./);
        // The reason of then has gone: first what the log knows, then what holds now, and nothing to press.
        const all1 = (o, y) => { const x = {id: 'x', r: {n: 'a.example', ip: '192.168.1.12', o, t: NOW}, data: {profile: 'Kids', ...y}}, t = why(x); assert.deepEqual(words(t), ['Close'], o + y.by); return text(t.querySelector('.say')) };
        for (const [o, y, t] of [
          ['c', {by: 'none', outcome: 'forwarded'}, 'There was a bedtime or pause then. It would get an answer now.'], ['q', {by: 'none', outcome: 'forwarded'}, 'A limit of its profile blocked it then. It would get an answer now.'],
          ['q', {by: 'blocklist', outcome: 'blocked'}, 'A limit of its profile blocked it then. Now: This name is on your blocklist.'], ['c', {by: 'blocklist', outcome: 'blocked'}, 'There was a bedtime or pause then. Now: This name is on your blocklist.'],
          ['q', {by: 'bedtime', outcome: 'blocked', untilText: '07:00'}, 'A limit of its profile blocked it then. Now: Bedtime of Kids until 7:00 AM.'], ['c', {by: 'service', service: 'TikTok', outcome: 'blocked'}, 'There was a bedtime or pause then. Now: Blocked for Kids: TikTok.'],
          ['q', {by: 'paused', outcome: 'forwarded'}, 'A limit of its profile blocked it then. Blocking is off right now, so every name gets an answer.'],
          ['q', {by: 'allow', outcome: 'forwarded'}, 'A limit of its profile blocked it then. Now: You always allow a.example. It would get an answer now.'],
        ]) assert.equal(all1(o, y), t);
        assert.equal(text(why({id: 'x', r: {n: 'a.example', ip: '192.168.1.12', o: 'b', t: NOW}, data: {by: 'paused', outcome: 'forwarded'}}).querySelector('.say')), 'Blocking is off right now, so every name gets an answer.');
        assert.match(text(because(w({by: 'none', outcome: 'forwarded', profilesIncomplete: true}))), /Not on any list.*Limits of this device may be missing, because the saved profiles can’t be read\./);
        // In the list: one word for each, and "Let through" has none of the blocked ones.
        const rec = (name, outcome, by, i) => ({seq: i, name, client: '192.168.1.12', outcome, by, ageMs: i, ms: 1});
        const R = stamped({records: [rec('a.example', 'blocked', 'closed', 1), rec('b.example', 'blocked', 'profile', 2), rec('c.example', 'rewritten', 'profile', 3), rec('d.example', 'blocked', undefined, 4), rec('e.example', 'forwarded', undefined, 5)]});
        assert.deepEqual(group(R).map(g => OUT[g.o][2]), ['Bedtime or pause', 'Blocked by profile', 'Safe search', 'Blocked', 'Sent on']);
        LG.rows = R; st.flt = 'ok'; assert.deepEqual(shown().map(g => g.n), ['c.example', 'e.example']); st.flt = 'all';
        // A bedtime isn't news on Home.
        at('home'); JB = R; const t = text(justBlocked('all')); assert.doesNotMatch(t, /a\.example/); assert.match(t, /b\.example/);
        // Pausing blocking leaves the limits.
        S.family = {profiles: 1}; pauseBox(); assert.match(text(dialog()), /Bedtimes and limits of profiles stay on/); dialog().close(); S.family = {profiles: 0}; pauseBox(); assert.doesNotMatch(text(dialog()), /profiles/); dialog().close();
        for (const [c, b] of [['bans_incomplete', 'Restart'], ['rewrites_incomplete', 'Show'], ['profiles_incomplete', 'Restart']]) assert.equal(text(fixBtn(c, issWords(c)[2])), b);
        // What these buttons do.
        for (const c of ['bans_incomplete', 'profiles_incomplete']) { fixBtn(c, 'Restart').onclick({preventDefault() {}}); assert.match(text(dialog()), /Restart/); dialog().close() }
        at('home'); S.rewrites = {max: 64, items: [], incomplete: true}; fixBtn('rewrites_incomplete', 'Show').onclick({preventDefault() {}}); assert.equal(st.v, 'blocking'); assert.match(text(document.activeElement), /^Some of your redirects couldn’t be read/); assert.equal(El.shown, document.activeElement);
        for (const c of ['profiles_incomplete']) { S.storage = 'unreadable'; HL = {issues: [c]}; assert.ok(!issues().includes(c)); S.storage = 'ok'; assert.ok(issues().includes(c)) }
        at('settings'); draw(); assert.match(page(), /device names, pauses and profiles\. No passwords/); restore('re'); assert.match(text(dialog()), /replaces what is here:.*pauses and profiles/);
        """)

    def test_a_server_that_waits_to_be_tried_again(self):
        self.run_page(r"""
        const u = (name, state, retryDue) => ({name, encrypted: true, state, ok: 5, failed: 9, latencyMs: 0, ...(retryDue !== undefined && {retryDue})});
        for (const [U, pills, down] of [
          [[u('a', 'up'), u('b', 'down', true), u('c', 'unknown', false)], ['Works', 'In reserve', 'In reserve'], 0],
          [[u('a', 'up'), u('b', 'down', false), u('c', 'down', true)], ['Works', 'No answer', 'In reserve'], 1],
          // In an outage it isn't in reserve. Nor does older firmware say it.
          [[u('a', 'down', true), u('b', 'down', false)], ['No answer', 'No answer'], 2], [[u('a', 'up'), u('b', 'down')], ['Works', 'No answer'], 1], [[u('a', 'degraded'), u('b', 'down', true)], ['In reserve', 'No answer'], 1],
        ]) {
          at('settings'); S.upstreams = U; draw(); assert.equal(U.filter(isDown).length, down); connections('cn'); const d = document.querySelectorAll('dialog[open]').at(-1);
          assert.deepEqual(inside(d, 'li').map(l => /(Works|No answer|In reserve)$/.exec(text(l))[0]), pills); d.close();
          assert.equal((/(\d) of \d not answering/.exec(text(document.querySelector('#app'))) || [0, '0'])[1], String(down)); }
        assert.deepEqual(issWords('dns_slow')[0], 'Lookups were slow in the last few minutes.');
        """)

    HELP = FAMILY + r"""
        const aRequest = (o = {}) => ({id: 1, name: 'shop.example', ip: '192.168.1.12', mac: 'aa:bb:cc:dd:ee:12', ago: 120, state: 'waiting', outcome: 'blocked', by: 'blocklist', ...o});
        const HELPS = {on: true, waiting: 1}, items = () => inside(document.querySelector('#app'), 'li').filter(l => l.parentElement.at.class === 'rq'), acts1 = l => inside(l, 'button').map(text);
        // The page is opened with these requests.
        const helps = async (asks, s = {}, paused = []) => { home1({}, {help: {...HELPS, waiting: asks.filter(waits).length}, ...s}); HP = null; RQ.clear(); REFUSED.clear(); draw(); GET['/api/help'] = () => ({on: true, max: 16, asks, paused}); CF = {...aConfig(), help: true, rebind: false}; openHelp(); await fresh('help'); waited(); return page() };
        const next = async (asks, paused = []) => { GET['/api/help'] = () => ({on: true, max: 16, asks, paused}); await fresh('help') };
        const helpSent = () => SENT.filter(x => x[0] === '/api/help/answer').map(x => x[1]);
    """

    def test_a_request_while_an_hour_runs_and_nobody_sees_where_it_leads(self):
        self.run_page(self.HELP + r"""
        const row1 = async (rebind, d, s, o) => { const R = {block: [], allow: [], allowUntil: [{d, s}]}; await helps([aRequest({outcome: 'forwarded', by: 'allow_until', noAnswer: true, ...o})], {rules: R}); CF = {...aConfig(), help: true, rebind}; S._at = Date.now(); draw(); return items()[0] };
        // Neither rule: the server refuses both. How long it is open is said.
        for (const rebind of [true, undefined]) for (const d of ['shop.example', 'example']) { const li = await row1(rebind, d, 1500); assert.deepEqual(acts1(li), ['Tell them to try again', 'No']); assert.match(text(li), /Open for 25 minutes more\. The blocker can’t see right now where this name leads, so it can’t be allowed for good\. Answer when that time is over\./) }
        assert.match(text(await row1(true, 'op.example', 1500)), /Open for a while already\. The blocker can’t see/);
        // As before without the protection, or if the blocker sees where it leads.
        assert.deepEqual(acts1(await row1(false, 'shop.example', 1500)), ['Always allow', 'Tell them to try again', 'No']);
        assert.deepEqual(acts1(await row1(true, 'shop.example', 1500, {noAnswer: undefined})), ['Always allow', 'Tell them to try again', 'No']);
        """)

    def test_a_request_that_may_point_into_the_home(self):
        self.run_page(self.HELP + r"""
        // The blocker can't say where the name leads. on: names that point home are refused; then a rule would open that too.
        const N = o => aRequest({outcome: 'forwarded', by: 'none', noAnswer: true, ...o}), L = document.querySelectorAll.bind(document), clear1 = () => { for (const d of L('dialog')) if (!d.open) d.remove() };
        const RISK = /can’t see right now where shop\.example leads\. If you allow it, it may also point to devices in your home for this hour\. Only allow it if you know this site\./;
        const open1 = async (rebind, s) => { for (const d of L('dialog')) d.remove(); quiet(); await helps([N()], s); GET['/api/config'] = () => aConfig({help: true, rebind}); CF = {...aConfig(), help: true, rebind}; draw(); waited(); quiet(); return items()[0] };
        for (const rebind of [true, undefined]) {
          const li = await open1(rebind); assert.deepEqual(acts1(li), ['Allow for 1 hour', 'Tell them to try again', 'No'], String(rebind));
          assert.match(text(li), /may also open the way to devices in your home/); assert.doesNotMatch(text(li), /isn’t blocked|what blocks this/);
          await press(li, 'Allow for 1 hour'); await flush(); assert.deepEqual(SENT, []); assert.match(text(dialog()), RISK);
          assert.equal(text(document.activeElement), 'Cancel'); assert.ok(button(dialog(), 'Cancel').classList.has('main')); assert.ok(!button(dialog(), 'Allow for 1 hour').classList.has('main'));
          reply = () => [200, 'shop.example is allowed for 1 h']; await press(dialog(), 'Allow for 1 hour'); await flush(); assert.deepEqual(helpSent().map(x => x.answer), ['hour']);
        }
        // The settings couldn't be read at all.
        let li = await open1(false); CF = null; draw(); assert.deepEqual(acts1(items()[0]), ['Allow for 1 hour', 'Tell them to try again', 'No']); await press(items()[0], 'Allow for 1 hour'); await flush(); assert.deepEqual(SENT, []); assert.match(text(dialog()), RISK);
        // Off: both, and an hour at once.
        li = await open1(false); assert.deepEqual(acts1(li), ['Allow for 1 hour', 'Always allow', 'Tell them to try again', 'No']); assert.doesNotMatch(text(li), /devices in your home/);
        reply = () => [200, 'ok']; await press(li, 'Allow for 1 hour'); await flush(); assert.ok(!dialog()); assert.deepEqual(helpSent().map(x => x.answer), ['hour']);
        li = await open1(false); reply = () => [200, 'ok']; press(li, 'Always allow'); await press(dialog(), 'Always allow'); await flush(); assert.deepEqual(helpSent().map(x => x.answer), ['always']);
        // Switched on elsewhere since this page read it: asked first, and never for good.
        for (const how of ['Allow for 1 hour', 'Always allow']) { li = await open1(false); GET['/api/config'] = () => aConfig({help: true, rebind: true}); press(li, how); if (dialog()) press(dialog(), how); await flush(); clear1(); assert.deepEqual(SENT, [], how); assert.match(text(dialog()), RISK, how) }
        // It can't be read again: nothing is sent.
        li = await open1(false); GET['/api/config'] = () => 503; await press(li, 'Allow for 1 hour'); await flush(); assert.deepEqual(SENT, []); assert.match(said(), /nothing was changed/);
        // "No" needs none of that. A name on the list is as before.
        li = await open1(true); reply = () => [200, 'ok']; await press(li, 'No'); await flush(); assert.deepEqual(helpSent().map(x => x.answer), ['no']);
        await helps([aRequest()]); CF = {...aConfig(), help: true, rebind: true}; draw(); assert.deepEqual(acts1(items()[0]), ['Allow for 1 hour', 'Always allow', 'No']);
        """)

    def test_requests_of_the_help_page(self):
        self.run_page(self.HELP + r"""
        // What is offered, and why. Only what the blocker would do.
        for (const [o, s, say1, buttons] of [
          [{}, {}, /Asked by Sam, 2 minutes ago.*Allowing it holds for everyone at home, and for everything below this name\./, ['Allow for 1 hour', 'Always allow', 'No']],
          // It may lead to a blocked name: a rule may help, and nothing more is promised.
          [{outcome: 'forwarded', by: 'none', noAnswer: true}, {}, /It isn’t clear right now what blocks this\. Allowing helps if the name leads to a blocked one\. Allowing it holds for everyone.*See what Sam was refused/, ['Allow for 1 hour', 'Always allow', 'Tell them to try again', 'No']],
          [{outcome: 'forwarded', by: 'none', noAnswer: true, limited: true}, {}, /The limits of “Kids” block it/, ['Change them', 'Tell them to try again', 'No']], [{outcome: 'forwarded', by: 'paused', noAnswer: true}, {}, /Nothing blocks this name itself/, ['Tell them to try again', 'No']],
          [{by: 'block'}, {}, /You blocked this yourself\. Look under Blocking/, ['Tell them to try again', 'No']],
          // The blocklist has it too, but a rule would not help against the limits.
          [{limited: true}, {}, /The limits of “Kids” block it\. Change them/, ['Change them', 'Tell them to try again', 'No']], [{by: 'service', limited: true}, {}, /The limits of “Kids” block it\. Change them/, ['Change them', 'Tell them to try again', 'No']],
          // Asked again while the hour runs.
          [{outcome: 'forwarded', by: 'allow_until'}, {}, /Open for a while already\. Allowing it holds for everyone at home/, ['Always allow', 'Tell them to try again', 'No']], [{outcome: 'forwarded', by: 'allow_until'}, {rulesState: {allowIncomplete: true}}, /Open for a while/, ['Tell them to try again', 'No']],
          [{outcome: 'forwarded', by: 'allow_until', limited: true}, {}, /The limits of “Kids”/, ['Change them', 'Tell them to try again', 'No']], [{outcome: 'forwarded', by: 'allow_until'}, {rulesState: {blockIncomplete: true}}, /Nothing can be allowed now/, ['Tell them to try again', 'No']],
          [{outcome: 'forwarded', by: 'none'}, {}, /Nothing blocks this name itself right now, but perhaps something it needs or leads to\. See what Sam was refused/, ['Tell them to try again', 'No']],
          [{outcome: 'forwarded', by: 'none'}, {storage: 'unreadable'}, /can’t read its storage, so nothing is blocked/, ['Tell them to try again', 'No']], [{}, {storage: 'unreadable'}, /can’t read its storage/, ['Tell them to try again', 'No']],
          [{}, {rulesState: {blockIncomplete: true}}, /Nothing can be allowed now, because some sites you blocked couldn’t be read\. Look under Blocking/, ['Tell them to try again', 'No']],
          [{}, {rulesState: {allowIncomplete: true}}, /for everyone/, ['Allow for 1 hour', 'No']], [{}, {rulesState: {timedIncomplete: true}}, /for everyone/, ['Always allow', 'No']], [{}, {rulesState: {allowIncomplete: true, timedIncomplete: true}}, /for everyone/, ['Tell them to try again', 'No']],
          // Another device has the address by now: no name that would be wrong.
          [{mac: 'aa:bb:cc:dd:ee:77'}, {}, /Asked by 192\.168\.1\.12,/, ['Allow for 1 hour', 'Always allow', 'No']], [{ip: '192.168.1.99'}, {}, /Asked by Sam,/, ['Allow for 1 hour', 'Always allow', 'No']], [{mac: ''}, {}, /Asked by 192\.168\.1\.12, 2 minutes/, ['Allow for 1 hour', 'Always allow', 'No']], [{ip: '192.168.1.20', mac: '02:bb:cc:dd:ee:21'}, {}, /Asked by 192\.168\.1\.20, a device without a name, 2 minutes/, ['Allow for 1 hour', 'Always allow', 'No']], [{ip: '192.168.1.20', mac: '02:bb:cc:dd:ee:20'}, {}, /Asked by 192\.168\.1\.20, 2 minutes/, ['Allow for 1 hour', 'Always allow', 'No']], [{mac: 'aa:bb:cc:dd:ee:77'}, {devicesIncomplete: true}, /Asked by 192\.168\.1\.12, 2 minutes/, ['Allow for 1 hour', 'Always allow', 'No']], [{ip: '192.168.1.99', mac: ''}, {}, /Asked by 192\.168\.1\.99, a device without a name,/, ['Allow for 1 hour', 'Always allow', 'No']],
        ]) { await helps([aRequest(o)], s); assert.equal(items().length, 1); assert.match(text(items()[0]), say1); assert.deepEqual(acts1(items()[0]), buttons, JSON.stringify([o, s])) }
        await helps([aRequest({outcome: 'forwarded', by: 'none'})]); CF.qlog = 'anon'; draw(); assert.match(text(items()[0]), /Look in Activity for what was refused/);
        await helps([aRequest({limited: true})]); press(items()[0], 'Change them'); assert.match(text(dialog()), /Edit “Kids”/); dialog().close();
        // Nobody asks: no card. The page is off, or older firmware: nothing is asked for either.
        assert.doesNotMatch(await helps([]), /Requests/); assert.doesNotMatch(await helps([aRequest({state: 'no'})]), /Requests/); assert.equal(wants('home').help, 0); assert.equal(wants('devices').help, 20);
        for (const help of [undefined, {on: false, waiting: 0}]) { await helps([aRequest()], {help}); assert.doesNotMatch(page(), /Requests/); assert.equal(wants('devices').help, 0) }
        // The list was read before, and is refused now: not "1 waiting" in the menu and nothing here.
        await helps([]); S.help.waiting = 1; GET['/api/help'] = () => 503; GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({help: HELPS, clients: C}); await fresh('help'); assert.match(page(), /Requests.*can’t be shown right now/);
        // No answer yet, or none that helps.
        home1({}, {help: HELPS}); RQ.clear(); REFUSED.clear(); HP = null; draw(); assert.ok(document.querySelector('.wait')); GET['/api/help'] = () => 503; await fresh('help'); assert.match(page(), /Requests.*can’t be shown right now/); assert.ok(!st.busy);
        // The number in the menu, on every page.
        const bdg = () => inside(document.querySelector('#app'), '.bdg').map(text); await helps([aRequest(), aRequest({id: 2})]); assert.deepEqual(bdg(), ['2 waiting']); st.v = 'home'; draw(); assert.deepEqual(bdg(), ['2 waiting']); S.help.waiting = 0; draw(); assert.deepEqual(bdg(), []);
        // Gone after signing out.
        await helps([aRequest()]); forget(); assert.equal(HP, null); assert.equal(RQ.size, 0);
        """)

    def test_answering_a_request(self):
        self.run_page(self.HELP + r"""
        const done1 = state => { GET['/api/help'] = () => ({on: true, asks: [aRequest({state, ...(state === 'hour' && {left: 3600})}), aRequest({id: 2, name: 'b.example'})], paused: []}) };
        for (const [word, o, how, reply1, said1, line] of [
          ['Allow for 1 hour', {}, 'hour', 'shop.example is allowed for 1 h', /^Allowed for 1 hour$/, /Allowed until 4:30 PM/], ['No', {}, 'no', 'answered', /^Answered: no$/, /Answered: no/], ['Tell them to try again', {by: 'block'}, 'done', 'answered', /^Answered: try again$/, /Answered: try again/],
          ['Allow for 1 hour', {}, 'hour', 'rule set, but Sam is banned: every name stays blocked for it', /Rule set, but Sam is paused/, /Allowed until/],
          ['Allow for 1 hour', {}, 'hour', 'shop.example is allowed for 1 h; your own block rule shop.example was off after a failed start, and this goes over it', /your own block rule shop\.example was off after a failed start, and this goes over it/, /Allowed until/],
        ]) {
          await helps([aRequest(o), aRequest({id: 2, name: 'b.example'})]); quiet(); reply = () => (done1(how), [200, reply1]); await press(items()[0], word); await flush();
          assert.deepEqual(helpSent(), [{id: 1, name: 'shop.example', answer: how}]); assert.match(document.querySelector('.tst span').textContent, said1);
          // It stays where it is, without buttons, and the focus is on it.
          assert.equal(items().length, 2); assert.match(text(items()[0]), line); assert.deepEqual(acts1(items()[0]), []); assert.equal(document.activeElement, items()[0]); assert.ok(acts1(items()[1]).length);
        }
        // "Always" is asked once more, names the site, and Cancel has the focus.
        await helps([aRequest({name: 'a.b.paypal.evil.example'})]); await press(items()[0], 'Always allow'); assert.deepEqual(SENT, []); assert.match(text(dialog()), /Always allow this site\?a\.b\.paypal\.evil\.example and everything below it, for everyone at home\./); assert.equal(text(document.activeElement), 'Cancel');
        press(dialog(), 'Cancel'); assert.deepEqual(SENT, []); await press(items()[0], 'Always allow'); await press(dialog(), 'Always allow'); await flush(); assert.equal(helpSent()[0].answer, 'always'); assert.ok(!dialog());
        // Refused: the reason in full, and the request goes on waiting.
        for (const [r, t] of [[[409, 'You blocked something below this site yourself, and a rule for the site would open it. Look under Blocking.'], /You blocked something below this site yourself/], [[507, 'the storage can\'t be read; nothing changed'], /storage can't be read/], [[409, 'You blocked this yourself. Look under Blocking.'], /You blocked this yourself/], [[404, 'this request is over: load the list again'], /^This request is over\.$/]]) {
          await helps([aRequest()]); quiet(); reply = () => r; await press(items()[0], 'Allow for 1 hour'); await flush(); assert.match(document.querySelector('.tst span').textContent, t); assert.ok(acts1(items()[0]).length); }
        // Not answered, whatever was refused: it doesn't say so, and the buttons stay.
        for (const r of [[404, 'this request is over: load the list again'], [0, ''], [507, 'x']]) for (const w of ['No', 'Allow for 1 hour']) { await helps([aRequest()]); quiet(); reply = () => r; await press(items()[0], w); await flush(); assert.doesNotMatch(document.querySelector('.tst span').textContent, /Answered|Allowed/, w + r[0]); assert.ok(acts1(items()[0]).length) }
        // The first choice only when nothing blocks it any more.
        for (const [o, main1] of [[{by: 'block'}, 0], [{limited: true}, 0], [{outcome: 'forwarded', by: 'allow_until'}, 0], [{outcome: 'forwarded', by: 'none'}, 1]]) { await helps([aRequest(o)]); assert.equal(button(items()[0], 'Tell them').at.class.includes('main'), !!main1, JSON.stringify(o)) }
        // After a failed start the list didn't know that the owner blocked it. The refusal says so, and the row does then.
        await helps([aRequest()]); quiet(); reply = () => { GET['/api/help'] = () => ({on: true, asks: [aRequest({by: 'block'})], paused: []}); return [409, 'You blocked this yourself. Change it under Blocking.'] };
        await press(items()[0], 'Allow for 1 hour'); await flush(); assert.match(document.querySelector('.tst span').textContent, /^You blocked this yourself\. Change it under Blocking\.$/); assert.match(text(items()[0]), /You blocked this yourself\. Look under Blocking/); assert.deepEqual(acts1(items()[0]), ['Tell them to try again', 'No']);
        // Clearing.
        await helps([aRequest()]); assert.ok(!words().includes('Clear the requests'));
        for (const [w, d] of [['Only devices', {unknown: 1}], ['All requests', {}]]) { await helps([aRequest(), aRequest({id: 2})]); press(document.querySelector('#app'), 'Clear the requests'); assert.deepEqual(SENT, []); GET['/api/help'] = () => ({on: true, asks: [], paused: []}); reply = () => [200, w === 'All requests' ? 'all requests are gone' : 'the requests of devices without a name from you or a profile are gone']; await press(dialog(), w); await flush(); assert.match(said(), w === 'All requests' ? /All requests are gone\./ : /The requests of devices without a name from you or a profile are gone\./); assert.equal(document.activeElement.at['data-k'], 'rq'); assert.deepEqual(SENT, [['/api/help/clear', d]]); assert.ok(!dialog()); assert.equal(items().length, 2); assert.match(text(items()[1]), /No longer waiting/) }
        """)

    def test_requests_do_not_move_under_a_finger(self):
        self.run_page(self.HELP + r"""
        const names = () => items().map(l => text(l.querySelector('.n')));
        const a = aRequest({name: 'a.example'}), b = aRequest({id: 2, name: 'b.example'}), c = aRequest({id: 3, name: 'c.example'});
        await helps([a, b]); items().forEach(l => (l.offsetHeight = 150)); draw(); await next([b, c]); items()[0].offsetHeight = 60; assert.deepEqual(names(), ['a.example', 'b.example', 'c.example']); assert.match(text(items()[0]), /No longer waiting/);
        assert.equal(items()[0].at.style, 'min-height:150px'); await next([b, c]); assert.equal(items()[0].at.style, 'min-height:150px'); assert.equal(items()[1].at.style, 'min-height:150px');
        // Answered elsewhere, and one that was never seen waiting.
        await next([{...b, state: 'no'}, c, aRequest({id: 4, name: 'd.example', state: 'always'})]); assert.deepEqual(names(), ['a.example', 'b.example', 'c.example']); assert.match(text(items()[1]), /Answered: no/);
        // The page is opened again: only what waits.
        see('devices')(); assert.deepEqual(names(), ['c.example']); await flush();
        // After a restart the numbers begin again: another request is another row.
        await next([aRequest({id: 3, name: 'x.example'})]); assert.deepEqual(names(), ['c.example', 'x.example']);
        // Buttons that turned into others do nothing for a second.
        await helps([aRequest({by: 'block'})]); await next([aRequest()]); assert.deepEqual(acts1(items()[0]).slice(0, 1), ['Allow for 1 hour']); const quick = (i, w) => { const b = button(items()[i], w); return b.onclick({currentTarget: b}) }; await quick(0, 'Allow for 1 hour'); assert.deepEqual(SENT, []); NOW += 1100; await quick(0, 'Allow for 1 hour'); assert.equal(helpSent().length, 1);
        // A layout: each line of a row is 40 high, and its buttons stand at its end.
        const lines = l => 40 * (1 + inside(l, 'button').length), low = l => Math.max(lines(l), parseFloat(l.style.minHeight ?? (l.at.style || '').split(':')[1]) || 0), li1 = b => b.closest('li');
        const lay = on => { for (const [k, get] of [['offsetHeight', function () { return this.nodeName === 'LI' ? low(this) : 0 }], ['offsetTop', function () { if (this.nodeName !== 'BUTTON' || !this.closest('.rq')) return 60 + items().reduce((s, l) => s + low(l), 0); const L = items(), i = L.indexOf(li1(this)); return L.slice(0, i + 1).reduce((s, l) => s + low(l), 0) - 40 * (inside(L[i], 'button').length - inside(L[i], 'button').indexOf(this)) }]]) on ? Object.defineProperty(El.prototype, k, {get, configurable: true}) : delete El.prototype[k] };
        lay(1); const spots = i => inside(items()[i], 'button').map(b => [text(b), b.offsetTop]), tap = async (i, w) => { SENT.length = 0; await quick(i, w); await flush(); return helpSent().length };
        // The row above gets smaller: nothing moves, but its own buttons are others now, so all of them rest for a second.
        const B1 = [aRequest(), aRequest({id: 2, name: 'b.example'})]; await helps(B1); const at0 = spots(1); assert.equal(await tap(1, 'No'), 1);
        for (const o of [{by: 'block'}, {outcome: 'forwarded', by: 'none'}, {limited: true}, {state: 'no'}, {by: 'allow_until', outcome: 'forwarded'}]) { await helps(B1); await next([aRequest(o), B1[1]]); assert.deepEqual(spots(1), at0, JSON.stringify(o)) }
        // It gets larger: the ones below move, and "No" lies where another button was.
        await helps([aRequest({by: 'block'}), B1[1]]); const at1 = spots(1); await next(B1); assert.notDeepEqual(spots(1), at1); assert.equal(await tap(1, 'No'), 0); assert.equal(await tap(0, 'Allow for 1 hour'), 0); NOW += 1100; assert.equal(await tap(1, 'No'), 1);
        // Everything that changes the buttons counts, not only what the request says.
        for (const s of [{storage: 'unreadable'}, {rulesState: {blockIncomplete: true}}, {rulesState: {allowIncomplete: true}}, {rulesState: {timedIncomplete: true}}]) {
          await helps([aRequest()], s); S = {...S, storage: 'ok', rulesState: {}}; draw(); assert.equal(await tap(0, 'No'), 0, JSON.stringify(s)); NOW += 1100;
          await helps([aRequest()]); S = {...S, ...s}; draw(); // "No" stays where it is, but what took the place of another button rests
          const w = acts1(items()[0])[0]; if (!(s.rulesState || {}).timedIncomplete) assert.equal(await tap(0, w), 0, JSON.stringify(s)); assert.equal(await tap(0, 'No'), 1) }
        // Nothing changed, or a row only lost its buttons: no rest.
        await helps(B1); await next(B1); assert.equal(await tap(1, 'No'), 1); await helps(B1); await next([aRequest({state: 'no'}), B1[1]]); assert.equal(await tap(1, 'No'), 1);
        // Heights are fractions: a place that is only rounded another way hasn't moved.
        await helps(B1); let off = 0; const top1 = Object.getOwnPropertyDescriptor(El.prototype, 'offsetTop').get; Object.defineProperty(El.prototype, 'offsetTop', {get() { return top1.call(this) + off }, configurable: true}); for (const [d, n] of [[1, 1], [0, 1], [12, 0]]) { off = d; draw(); assert.equal(await tap(1, 'No'), n, 'moved by ' + d) } NOW += 1100;
        // Whatever moved it, also without a drawing (another button that grows, a font, a message above): the press looks for itself.
        await helps(B1); off = 90; assert.equal(await tap(1, 'No'), 0); assert.equal(said(), MOVED); assert.equal(document.querySelectorAll('.tst').length, 1); const told = document.querySelector('.tst'); assert.equal(await tap(0, 'No'), 0); assert.ok(document.querySelector('.tst') === told); NOW += 1100; assert.equal(await tap(1, 'No'), 1);
        // An error that is there isn't taken away for it. Scrolling doesn't count, but a page that got too short does.
        await helps(B1); toast('Refused', null, 1); off = 0; assert.equal(await tap(1, 'No'), 0); assert.equal(said(), 'Refused' + MOVED); assert.equal(await tap(1, 'No'), 0); assert.equal(said(), 'Refused' + MOVED);
        // It is below the error, goes sooner than others, and what is said next takes the place of both.
        const soft1 = document.querySelectorAll('.tst')[1]; assert.equal(soft1.at.role, undefined); const last1 = ms => [...DONE].filter(t => t.ms === ms).at(-1).fn(); last1(3000); last1(260); assert.equal(said(), 'Refused');
        toast('Saved'); assert.equal(said(), 'Saved'); NOW -= 1; steady(scrollY + 9); assert.equal(await tap(1, 'No'), 0); assert.equal(said(), MOVED); quiet();
        // Moved long ago without a drawing: the page has seen that by itself, so the first press counts.
        await helps(B1); off = 55; NOW += 250; last1(250); NOW += 1100; assert.equal(await tap(1, 'No'), 1); off = 0; await helps(B1); scrollY = 300; assert.equal(await tap(1, 'No'), 1); await helps(B1); steady(301); assert.equal(await tap(1, 'No'), 1); waited(); steady(380); assert.equal(await tap(1, 'No'), 0); scrollY = 0;
        // Also when it is the drawing that made it too short, and when it moved to the side.
        await helps(B1); scrollY = 300; const marks1 = marks; marks = () => (scrollY = 200, marks1()); draw(); marks = marks1; assert.equal(await tap(1, 'No'), 0); scrollY = 0;
        await helps(B1); const rect1 = El.prototype.getBoundingClientRect; El.prototype.getBoundingClientRect = function () { const r = rect1.call(this); return {...r, left: r.left + 40, right: r.right + 40} }; assert.equal(await tap(1, 'No'), 0); El.prototype.getBoundingClientRect = rect1;
        // The same place and key, but it does something else now: "Pause" became "Resume". One that nobody has seen standing has just come.
        await helps([]); quiet(); const dev1 = () => inside(document.querySelector('#app'), 'button').find(b => b.at['data-k'] === 'p192.168.1.31'), banned = async () => { const b = dev1(); SENT.length = 0; b.onclick({currentTarget: b}); await flush(); return SENT.length };
        assert.match(dev1().at['aria-label'], /^Pause /); S = {...S, clients: S.clients.map(c => ({...c, banned: true}))}; draw(); assert.match(dev1().at['aria-label'], /^Resume /); assert.equal(await banned(), 0); assert.equal(said(), MOVED); NOW += 1100; assert.ok(await banned() > 0);
        await helps([]); let ran = 0; calm(() => ran++)({currentTarget: h('button', {'data-k': 'zz'})}); assert.equal(ran, 0);
        // A drawing that fails while an answer is under way doesn't stop the next answers.
        await helps(B1); const settle1 = settle; settle = async () => { throw Error('drawing') }; await quick(0, 'No').catch(() => 0); settle = settle1; await helps(B1); assert.equal(await tap(1, 'No'), 1);
        // One answer at a time, and only the ring is shown meanwhile, so nothing grows. The second tap on the button itself says nothing.
        await helps(B1); quiet(); let go2; const post1 = post; post = (...a) => new Promise(ok => (go2 = ok)).then(() => post1(...a)); const first = quick(0, 'No'), no1 = button(items()[0], ''); assert.equal(text(inside(items()[0], 'button').at(-1)), ''); assert.equal(inside(items()[0], 'button').at(-1).at['aria-label'], 'Say no: shop.example'); inside(items()[0], 'button').at(-1).onclick({currentTarget: inside(items()[0], 'button').at(-1)}); assert.equal(said(), '');
        for (const w of ['Allow for 1 hour', 'No']) await quick(1, w); assert.equal(said(), WAIT1); post = post1; go2(); await first; await flush(); assert.deepEqual(helpSent(), [{id: 1, name: 'shop.example', answer: 'no'}]); assert.equal(await tap(1, 'No'), 1);
        // The first request comes, or the page is opened while one waits: a finger may be on its way to what was there.
        await helps([]); await next([aRequest()]); assert.equal(await tap(0, 'Allow for 1 hour'), 0); NOW += 1100; assert.equal(await tap(0, 'Allow for 1 hour'), 1);
        await helps([aRequest()]); see('settings')(); await flush(); see('devices')(); assert.equal(items().length, 1); assert.equal(await tap(0, 'Allow for 1 hour'), 0); NOW += 1100; assert.equal(await tap(0, 'Allow for 1 hour'), 1);
        // The card comes, grows or goes: what sends at once below it rests too. What asks first doesn't.
        const below = () => [[/^Resume the internet of Kids$/, 1], [/^Pause .*20$/, 1], [/^Pause the internet of Tablets$/, 0]].map(([l, n]) => { const b = inside(page1(), 'button').find(x => l.test(x.at['aria-label'])); assert.ok(b, String(l)); return [b, n] });
        const page1 = () => document.querySelector('#app'), sentBy = async b => { SENT.length = 0; b.onclick({currentTarget: b}); await flush(); await flush(); const n = SENT.length + (dialog() ? 100 : 0); if (dialog()) dialog().close(); return n };
        const PK = {id: 1, name: 'Kids', state: 'paused', pause: {until: 0}}, there = async asks => { await helps(asks); PR.profiles = [{...PR.profiles[0], ...PK}, {...PR.profiles[0], id: 2, name: 'Tablets', state: 'open', pause: null, bedtime: null}]; GET['/api/profiles'] = () => PR; draw(); waited() };
        for (const [from, to] of [[[], [aRequest()]], [[aRequest()], B1], [[aRequest({by: 'block'})], [aRequest()]]]) for (const i of [0, 1]) {
          await there(from); await next(to); assert.equal(await sentBy(below()[i][0]), 0, from.length + ' ' + i); assert.equal(await sentBy(below()[2][0]), 100); NOW += 1100; assert.ok(await sentBy(below()[i][0]) > 0, 'later ' + i) }
        await there(B1); RQ.clear(); S.help.waiting = 0; draw(); assert.equal(await sentBy(below()[0][0]), 0); NOW += 1100; assert.ok(await sentBy(below()[0][0]) > 0);
        // Nothing of it changed: no rest.
        await there(B1); draw(); assert.ok(await sentBy(below()[0][0]) > 0);
        // Another width: measured anew.
        await helps(B1); await next([aRequest({by: 'block'}), B1[1]]); const tall = items()[0].offsetHeight; innerWidth = 800; refit(); assert.ok(items()[0].offsetHeight < tall); innerWidth = 390; lay(0);
        // The question "Always allow this site?" has no rest, as it was opened on purpose. It closes when the request is over.
        for (const [r, asks, open2] of [[[409, 'this request has been answered already'], [aRequest({state: 'no'})], 0], [[404, 'this request is over: load the list again'], 503, 0], [[409, 'You blocked something below this site yourself.'], [aRequest()], 1], [[0, ''], [aRequest()], 1]]) {
          await helps([aRequest()]); await press(items()[0], 'Always allow'); SPOT.forEach(s => (s.t = NOW)); reply = () => { GET['/api/help'] = () => asks === 503 ? 503 : ({on: true, asks, paused: []}); return r }; await press(dialog(), 'Always allow'); await flush(); assert.equal(helpSent().length, 1); assert.equal(!!dialog(), !!open2, r[1]); if (dialog()) dialog().close() }
        // The focus was on a button of a request that somebody else answered: it is on the row.
        await helps([aRequest(), aRequest({id: 2, name: 'b.example'})]); button(items()[0], 'No').focus(); const gone1 = El.prototype.remove; El.prototype.remove = function () { gone1.call(this); if (document.activeElement && !document.activeElement.isConnected) document.activeElement = document.body }; await next([aRequest({state: 'always'}), aRequest({id: 2, name: 'b.example'})]); El.prototype.remove = gone1; assert.equal(document.activeElement, items()[0]);
        // A copy that fades out isn't a row.
        await helps([aRequest()]); const ghost = h('div', {inert: ''}, h('ul', {class: 'rq'}, h('li', {'data-id': 'old'}, h('div', {class: 'acts'}, h('button', {'data-k': 'x'}, 'No'))))); document.body.append(ghost); draw(); assert.equal(await tap(0, 'No'), 1); ghost.remove();
        // The same number and name from another device is another request.
        await helps([aRequest()]); await next([aRequest({ip: '192.168.1.20', mac: ''})]); assert.equal(items().length, 2); assert.match(text(items()[0]), /No longer waiting/);
        // The card doesn't come while a device is open or the page is read further down.
        await helps([]); assert.equal(wants('devices').help, 20); st.dopen = '192.168.1.12'; assert.equal(wants('devices').help, 0); st.dopen = ''; scrollY = 700; assert.equal(wants('devices').help, 0); scrollY = 0; const at2 = document.activeElement; document.activeElement = {id: 'dq'}; assert.equal(wants('devices').help, 0); document.activeElement = at2; assert.equal(wants('devices').help, 20); await helps([aRequest()]); scrollY = 700; assert.equal(wants('devices').help, 20); scrollY = 0;
        """)

    def test_a_device_that_paused_ad_blocking_for_itself(self):
        self.run_page(self.HELP + r"""
        const P = [{ip: '192.168.1.31', mac: 'aa:bb:cc:dd:ee:31', left: 240}];
        assert.match(await helps([], {}, P), /Laptop this deviceAd blocking paused until 3:34 PM\. No lookups/); assert.equal((page().match(/Ad blocking paused/g) || []).length, 1); assert.ok(!words().some(w => /^(pause|resume|end|stop) ad/i.test(w)));
        assert.doesNotMatch(await helps([], {}, [{...P[0], mac: 'aa:bb:cc:dd:ee:78'}]), /Ad blocking paused/); await helps([], {clients: C.map(c => ({...c, banned: true}))}, P); assert.doesNotMatch(page(), /Ad blocking paused/); assert.match(page(), /Internet paused/);
        await helps([], {}, P); NOW += 241e3; draw(); assert.doesNotMatch(page(), /Ad blocking paused/);
        const w = y => ({id: 'x', r: {n: 'a.example', ip: '192.168.1.31', o: 's', t: NOW}, data: {by: 'device_pause', outcome: 'forwarded', secondsLeft: 200, next: {by: 'blocklist', outcome: 'blocked'}, ...y}});
        assert.equal(text(because(w({}))), 'Ad blocking is paused for this device, from the help page, for 4 more minutes. After that this name is blocked again.'); assert.match(text(because(w({secondsLeft: 20, next: null}))), /for 1 more minute\.$/); assert.ok(!whyActs(w({})));
        """)

    def test_the_switch_of_the_help_page(self):
        self.run_page(self.HELP + r"""
        const at1 = (help, waiting = 0) => { quiet(); at('settings'); S.help = {on: !!help, waiting}; if (help !== undefined) CF.help = help; GET['/api/stats'] = () => aStats({help: S.help}); draw(); return page() }, sw = () => button(document.querySelector('#app'), 'Help page');
        assert.doesNotMatch(at1(undefined), /Help page/); assert.match(at1(false), /Help pagePeople at home can open it without the password/); assert.doesNotMatch(page(), /\/help/); assert.match(at1(true), /s3adblock\.local\/help or 192\.168\.1\.53\/helpNobody is asking for anything\./); assert.match(at1(true, 2), /2 requests are waiting/);
        at1(false); await press(sw()); assert.deepEqual(SENT, [['/api/config', {help: 1}]]); assert.equal(CF.help, true);
        at1(false); reply = () => [403, 'set a dashboard password first']; await press(sw()); assert.equal(CF.help, false); assert.match(said(), /Set a dashboard password first\./);
        at1(true); await press(sw()); assert.deepEqual(SENT, [['/api/config', {help: 0}]]); at1(true, 1); press(sw()); assert.deepEqual(SENT, []); assert.match(text(dialog()), /requests that are waiting are forgotten/); await press(dialog(), 'Switch off'); await flush(); assert.deepEqual(SENT, [['/api/config', {help: 0}]]); assert.equal(CF.help, false);
        // What was shown before is gone, also when it is switched on again.
        at1(true); HP = {on: true, asks: [], paused: [], at: NOW}; RQ.set('x', aRequest()); GET['/api/stats'] = () => aStats({help: {on: false, waiting: 0}}); await press(sw()); await flush(); assert.equal(HP, null); assert.equal(RQ.size, 0);
        // The blocker's own word counts: changed in another browser, or the answer got lost.
        const isOn = () => sw().at['aria-checked']; at1(true); S.help.on = false; draw(); assert.equal(isOn(), 'false'); assert.doesNotMatch(page(), /\/help/); at1(false); S.help.on = true; draw(); assert.equal(isOn(), 'true');
        at1(false); reply = () => [0, '']; await press(sw()); await flush(); assert.equal(isOn(), 'false'); GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({help: {on: true, waiting: 0}}); await fresh('full'); assert.equal(isOn(), 'true');
        at1(false); reply = () => { GET['/api/stats'] = () => aStats({help: {on: true, waiting: 0}}); return [507, 'x'] }; await press(sw()); await flush(); assert.equal(isOn(), 'true');
        // In a profile: only sent when it was changed, and never to firmware that doesn't know it.
        const open1 = (help, o) => { home1({}, {help}, aProfile(o)); press(document.querySelector('#app'), 'Edit the profile Kids'); return dialog() };
        let d = open1({on: false, waiting: 0}, {helpPause: false}); assert.match(text(d), /Help pageMay not pause ad blocking.*The help page is off/); press(d, 'May pause ad blocking for 5 minutes'); assert.match(text(d), /Help pageMay pause ad blocking/); await save(); assert.deepEqual(sent(), [{helpPause: true, id: 1, was: 'Kids'}]);
        d = open1(undefined, {}); assert.doesNotMatch(text(d), /Help page/); tick('Xbox', true); await save(); assert.ok(!('helpPause' in sent()[0])); d = open1({on: true, waiting: 0}, {helpPause: true}); assert.doesNotMatch(text(d), /help page is off/); tick('Xbox', true); await save(); assert.ok(!('helpPause' in sent()[0]));
        """)

    def test_pauses_that_cannot_be_read_completely(self):
        self.run_page(self.FAMILY + r"""
        const off = {clients: C.map((c, i) => ({...c, banned: !i})), bansIncomplete: true}; home1({}, off);
        assert.match(page(), /Some pauses couldn’t be read, so a device you paused may be online again\./); assert.ok(!words().some(w => /^(Pause|Resume) the internet of (Sam|Laptop|192)/.test(w))); assert.ok(words().includes('Pause the internet of Kids'));
        press(document.body, 'Start again'); assert.deepEqual(SENT, []); assert.match(text(dialog()), /shown as paused here stay paused\. All others are online/); assert.equal(text(document.activeElement), 'Cancel');
        reply = () => [200, 'started again with the bans that could be read; the rest is lost']; await press(dialog(), 'Start again'); await flush(); assert.deepEqual(SENT, [['/api/bans/reset', {}]]); assert.match(said(), /Look through your devices: pause again what is missing, and resume what is paused by mistake\./);
        home1({}, off); press(document.body, 'Start again'); reply = () => [200, 'the saved bans could be read completely this time; none is lost']; await press(dialog(), 'Start again'); await flush(); assert.match(said(), /The saved pauses could be read completely this time; none is lost\./);
        const w = {id: 'x', r: {n: 'a.example', ip: '192.168.1.12', o: 'p', t: NOW}, data: {by: 'ban', outcome: 'banned'}}; assert.deepEqual(words([whyActs(w)]), ['Go to Devices']); S.bansIncomplete = false; assert.deepEqual(words([whyActs(w)]), ['Resume Sam']);
        assert.doesNotMatch(home1({}, {bansIncomplete: true, storage: 'unreadable'}), /Some pauses/); assert.doesNotMatch(home1(), /Some pauses/); assert.ok(words().includes('Pause the internet of Sam'));
        """)

    def test_a_list_read_from_flash_is_not_a_missing_one(self):
        self.run_page(r"""
        const to = (v, bl) => { quiet(); if (dialog()) dialog().close(); at(v); S = {...aStats(), _at: NOW}; Object.assign(S.blocklist, bl); HL = {issues: ['blocklist_on_flash']}; draw(); return text(document.querySelector('#app')) };
        for (const v of ['home', 'settings']) {
          const t = to(v, {entries: 700000, inMemory: false});
          assert.match(t, /The blocklist is read from flash, so answers take longer\./, v); assert.match(t, /Restart the blocker to load it into memory\./, v);
          assert.doesNotMatch(t, /No blocklist|Almost nothing/, v);
        }
        assert.match(to('home', {entries: 700000, inMemory: false}), /700,000names are turned away\./);
        fixBtn('blocklist_on_flash', issWords('blocklist_on_flash')[2]).onclick({preventDefault() {}}); assert.match(text(dialog()), /Restart/); assert.deepEqual(SENT, []); dialog().close();
        """)

    def test_storage_that_cannot_be_read_is_one_message(self):
        self.run_page(r"""
        const all = {skipped: true, blockIncomplete: true, allowIncomplete: true, timedIncomplete: true}, codes = ['blocklist_empty', 'blocklist_stale', 'rules_off', 'rules_incomplete', 'storage_unreadable', 'wifi_weak'];
        const to = (v, storage) => { quiet(); if (dialog()) dialog().close(); at(v); S = {...aStats(), _at: NOW, storage, rulesState: all, devicesIncomplete: true, rewrites: {max: 64, items: [], incomplete: true}}; HL = {issues: codes}; draw(); return text(document.querySelector('#app')) };
        for (const [storage, words, not] of [['unreadable', /Nothing was erased\. Unplug the blocker for a few seconds first/, /defective/], ['broken', /Erasing it failed too, so its memory is probably defective/, /Nothing was erased/]]) {
          for (const v of ['home', 'activity', 'devices', 'blocking', 'settings']) {
            const t = to(v, storage); assert.equal(t.split('can’t read its storage').length, 2, v); assert.match(t, words); assert.doesNotMatch(t, not); assert.match(t, /redirects are off, and any limits and bedtimes of profiles\./);
            assert.doesNotMatch(t, /couldn’t be read|switched off after|No blocklist loaded|Blocking is on/, v); assert.deepEqual(issues(), ['storage_unreadable', 'wifi_weak']);
          }
        }
        assert.match(to('home', 'broken'), /Nothing is blocked/);
        // Fine, and firmware that doesn't say: as before, whatever the older list of problems has.
        for (const ok of ['ok', undefined]) { assert.doesNotMatch(to('blocking', ok), /can’t read its storage/); assert.match(to('blocking', ok), /switched off after/); assert.ok(!issues().includes('storage_unreadable')); assert.ok(issues().includes('blocklist_empty')) }
        // Erasing is only asked for after a question that names what is lost.
        const go = async (...a) => { to('blocking', 'unreadable'); reply = () => a; press(document.body, 'Start empty'); assert.deepEqual(SENT, []); assert.match(text(dialog()), /Unplug the blocker for a few seconds first\..*still can’t be read.*blocklist, own sites, pauses, redirects, profiles, device names and history are lost/); assert.equal(text(document.activeElement), 'Cancel'); assert.ok(!button(dialog(), 'Restart').at.disabled); assert.equal(text(button(dialog(), 'Restart')), 'Restart and erase'); await press(dialog(), 'Restart and erase'); await flush(); assert.deepEqual(SENT, [['/api/storage/reset', undefined]]) };
        await go(200, 'restarting; if the storage still can\'t be read, it starts empty'); assert.equal(st.ph, 'rst'); assert.ok(!dialog());
        await go(409, 'the storage works; nothing was erased'); assert.equal(st.ph, 'in'); assert.ok(!dialog()); assert.match(said(), /The storage works; nothing was erased\./);
        await go(500, 'could not save the request; nothing changed'); assert.ok(dialog()); assert.match(said(), /Could not save the request/);
        """)

    def test_without_storage_nothing_is_offered_that_is_refused(self):
        self.run_page(r"""
        const words = () => inside(document.querySelector('#app'), 'button').map(b => b.at['aria-label'] || text(b)), page = () => text(document.querySelector('#app'));
        const to = (v, o) => { quiet(); if (dialog()) dialog().close(); at(v); S = {...aStats(o), _at: NOW}; HL = {issues: [], fsUsedPct: 34}; draw() };
        const none = {blocklist: {...aStats().blocklist, entries: 0}};
        for (const storage of ['unreadable', 'broken']) {
          const o = {...none, storage, clients: [{ip: '192.168.1.20', mac: '', blocked: 0, allowed: 9, banned: false, seen: true}]};
          to('blocking', o); assert.ok(!inside(document.querySelector('#app'), 'input').length); assert.deepEqual(words().filter(w => /Choose|Update now|Block|Allow|Add|Remove|Edit/.test(w)), []);
          assert.match(page(), /can’t be read or changed until the storage works again/); assert.doesNotMatch(page(), /None yet|turned away|Updated|used|Never/);
          // The time is a setting: that still works, without the address.
          await press(document.body, 'Change when the list is updated'); await flush(); GET['/api/stats'] = () => aStats(o); let d = dialog(); GET['/api/stats'] = null;
          to('blocking', o); GET['/api/stats'] = () => aStats(o); await press(document.body, 'Change when the list is updated'); await flush(); d = dialog();
          assert.deepEqual(inside(d, 'input').map(i => i.id), ['bt']); assert.match(text(d), /can’t be changed until the storage works again/);
          const F = inside(d, 'form')[0], i = inside(d, 'input')[0]; i.value = '03:00'; await F.onsubmit({preventDefault() {}, currentTarget: F, submitter: button(d, 'Save')}); await flush(); assert.deepEqual(SENT, [['/api/blocklist/settings', {t: '03:00'}]]);
          to('settings', o); assert.match(page(), /Backup and restoreNot possible while the storage can’t be read/); assert.ok(!words().some(w => /Save file|Restore/.test(w))); assert.doesNotMatch(page(), /Storage free/);
          to('home', o); assert.match(page(), /NoneNo blocklist is loaded, because the storage can’t be read\./); assert.doesNotMatch(page(), /% used|turned away|Updated|Next try/); assert.ok(!words().includes('Pause') && !words().includes('A site isn’t working'));
          st.dopen = '192.168.1.20'; to('devices', o); assert.match(page(), /pauses are off/); assert.deepEqual(words().filter(w => /Pause|Name /.test(w)), []); st.dopen = '';
          to('activity', o); const w = y => ({id: 'x', r: {n: 'a.example', ip: '', o: 'f', t: NOW}, data: y});
          assert.equal(whyActs(w({by: 'none', outcome: 'forwarded'})), undefined); assert.equal(whyActs(w({by: 'none', rulesOff: true, outcome: 'forwarded'})), undefined); assert.match(text(because(w({by: 'none', rulesOff: true}))), /can’t read its storage/); assert.ok(button(whyActs(w({by: 'paused'})), 'Turn blocking on'));
          GET = {};
        }
        // Everything is there again.
        to('settings', {}); assert.match(page(), /Storage free66%/); assert.ok(words().includes('Save file') && words().includes('Restore a backup'));
        to('home', {}); assert.match(page(), /34% used/); assert.ok(words().includes('Pause'));
        // A list that isn't there with storage that works: no time of an update that brought nothing.
        to('home', none); assert.match(page(), /No blocklist is loaded\. Next try/); assert.doesNotMatch(page(), /turned away|Updated/); to('blocking', none); assert.match(page(), /Newest versionNo blocklist is loaded\./); assert.ok(words().includes('Update now'));
        // DNS isn't running: the storage is fine, but no name is turned away and a pause changes nothing.
        to('home', {dnsRunning: false}); assert.match(page(), /names are on it/); assert.match(page(), /34% used/); assert.ok(!words().includes('Pause')); to('blocking', {dnsRunning: false}); assert.ok(words().includes('Choose a blocklist'));
        """)

    def test_damaged_lists_are_not_offered_for_changes(self):
        self.run_page(r"""
        const app = () => document.querySelector('#app'), off = t => { const b = button(app(), t); return !b || !!b.disabled };
        const to = p => { quiet(); at('blocking'); S = {...aStats({rules: {block: ['b.example'], allow: ['a.example'], allowUntil: [{d: 't.example', s: 600}]}}), _at: NOW, rulesState: p}; draw() };
        for (const [p, gone] of [[{}, []], [{blockIncomplete: true}, ['Block', 'Remove b.example']], [{allowIncomplete: true}, ['Allow', 'Remove a.example']], [{timedIncomplete: true}, ['Remove t.example']],
          [{blockIncomplete: true, allowIncomplete: true}, ['Block', 'Allow', 'Remove b.example', 'Remove a.example']]]) {
          to(p); for (const w of ['Block', 'Allow', 'Remove b.example', 'Remove a.example', 'Remove t.example']) assert.equal(off(w), gone.includes(w), JSON.stringify(p) + w);
          // The same from a lookup.
          at('activity'); S.rulesState = p; const w = y => { const a = [whyActs({id: 'x', r: {n: 'x.example', ip: '', o: 'b', t: NOW}, data: {outcome: 'blocked', ...y}})].flat().filter(Boolean); return a.map(text).join() };
          assert.equal(w({by: 'none'}), p.blockIncomplete ? 'Go to Blocking' : 'Block this name'); assert.equal(w({by: 'block', rule: 'x.example'}), p.blockIncomplete ? 'Go to Blocking' : 'Stop blocking it');
          assert.equal(w({by: 'allow', rule: 'x.example'}), p.allowIncomplete ? 'Go to Blocking' : 'Stop allowing it'); assert.equal(w({by: 'allow_until', rule: 'x.example'}), p.timedIncomplete ? 'Go to Blocking' : 'Stop allowing it');
          assert.equal(w({by: 'blocklist'}), [!p.timedIncomplete && 'Allow for 1 hour', !p.allowIncomplete && 'Always allow'].filter(Boolean).join()); S.rulesState = {allowIncomplete: true, timedIncomplete: true}; assert.equal(w({by: 'blocklist'}), 'Go to Blocking');
        }
        // An empty list isn't "none yet" if a part of it can't be read.
        const empty = p => { at('blocking'); S.rulesState = p; draw(); return /None yet/.test(text(app())) };
        assert.ok(empty({})); for (const p of [{skipped: true}, {blockIncomplete: true}, {allowIncomplete: true}, {timedIncomplete: true}]) assert.ok(!empty(p), JSON.stringify(p));
        """)

    def test_a_blocker_that_does_not_answer_lookups_says_so_everywhere(self):
        self.run_page(r"""
        const to = (v, o) => { quiet(); at(v); S = {...aStats(), _at: NOW, ...o}; HL = {issues: ['dns_down']}; draw(); return text(document.querySelector('#app')) };
        for (const v of ['home', 'activity', 'devices', 'blocking', 'settings']) assert.equal(to(v, {dnsRunning: false}).split('isn’t answering lookups').length, 2, v);
        assert.match(to('home', {dnsRunning: false}), /Not answering/); assert.doesNotMatch(to('home', {dnsRunning: false}), /Blocking is on/);
        // It runs again: the statistics know first. Older firmware says nothing.
        for (const o of [{dnsRunning: true}, {}]) assert.doesNotMatch(to('home', o), /isn’t answering/);
        // Both at once: Home shows the worse one, the other pages both.
        const two = {dnsRunning: false, storage: 'unreadable'}; assert.match(to('home', two), /isn’t answering.*1 more in Settings/); assert.match(to('devices', two), /isn’t answering.*can’t read its storage/);
        to('home', two); press(document.body, 'Restart'); assert.match(text(dialog()), /Restart the blocker\?/); assert.deepEqual(SENT, []);
        """)

    def test_a_refused_update_is_said_as_the_blocker_says_it(self):
        self.run_page(r"""
        const image = new Uint8Array(40); image[0] = 0xe9; image.set([0x32, 0x54, 0xcd, 0xab], 32);
        for (const [code, answer, words] of [
          [400, 'This file isn\'t an update for this board. Choose firmware-esp32s3-….bin. Nothing changed.', 'Choose firmware-esp32s3-….bin. Nothing changed.'],
          [400, 'Send one file at a time. Nothing changed.', 'Send one file at a time.'], [507, 'Couldn\'t write the update. Your current version keeps running.', 'Your current version keeps running.'],
          [408, 'the upload took longer than 5 minutes; nothing changed', 'The upload took longer than 5 minutes; nothing changed.']]) {
          at('settings'); reply = (p, d, progress) => { progress(100, 100); return [code, answer] };
          await sendUpdate(new File([image], 'firmware-esp32s3-v1.3.0.bin')); assert.equal(st.ph, 'refused'); assert.ok(text(G.refused()).includes(words), words);
        }
        """)

    def test_a_backup_that_changes_the_list_says_so_first(self):
        self.run_page(self.LISTS + r"""
        const OWN = {source: 'uploaded', from: ''};
        const back = async (o, file, r) => {
          await pick(o); dialog().close(); at('settings'); if (r) reply = r; S = aStats({blocklist: list(o)}); restore('re');
          const t = typeof file === 'string' ? file : JSON.stringify(file);
          inside(dialog(), 'input')[0].onchange({target: {files: [new File([t], 'b.json')]}}); await flush();
        };
        const sent = [['/api/settings/import', 'file']], bl = url => ({blocklist: {url, time: '02:00'}});
        // Another address: named before anything is sent. An uploaded file is replaced by it.
        for (const [o, url, shown, verb] of [[{}, X, X, 'Restore'], [{}, 'https://l.example/x.bin', 'https://l.example/x.bin', 'Restore'], [{url: X}, '', L, 'Restore'], [OWN, X, X, 'Replace my file']]) {
          await back(o, bl(url)); assert.deepEqual(SENT, []); const t = text(dialog()); assert.ok(t.includes('The blocklist then comes from ' + shown), t);
          assert.equal(/This replaces your own file\. To go back to it, upload it again/.test(t), o === OWN); assert.equal(text(document.activeElement), 'Cancel');
          await press(dialog(), verb); await flush(); assert.deepEqual(SENT, sent);
        }
        await back({url: X}, bl(OLDLIST)); assert.ok(text(dialog()).includes('comes from ' + L)); assert.deepEqual(SENT, []);
        await press(dialog(), 'Cancel'); assert.deepEqual(SENT, []); assert.ok(!dialog());
        // A file with only a time leaves the address as it is.
        await back({url: X}, {blocklist: {time: '02:00'}}); assert.deepEqual(SENT, sent);
        // The same address loads nothing, so an uploaded file stays. The same without the blocklist.
        for (const [o, f] of [[{}, bl(L)], [{}, bl('')], [OWN, bl(L)], [OWN, bl(OLDLIST)], [OWN, {rules: {}}]]) { await back(o, f); assert.deepEqual(SENT, sent) }
        // What came of it is said, and what is left to do stays until it is closed.
        for (const [t, said1, stays] of [['imported settings', /^$/, 0], ['imported settings (2 unknown entries skipped)', /2 unknown entries skipped/, 0], ['imported 1 profile; aa:bb:cc:dd:ee:01 shares its hardware address with others: give it a profile on the Devices page', /aa:bb:cc:dd:ee:01 shares its hardware address/, 1],
          ['imported 1 profile; aa:bb:cc:dd:ee:01 and 2 more share their hardware address with others: give them a profile on the Devices page', /and 2 more share their hardware address/, 1]]) {
          quiet(); await back({}, {rules: {}}, () => [200, t]); assert.match(said(), said1); assert.equal(!!document.querySelector('.tst[role=alert]'), !!stays); quiet();
        }
        // Uploaded in another browser since; and if that can't be read, nothing is sent.
        await pick({}); dialog().close(); GET['/api/stats'] = () => aStats({blocklist: list(OWN)}); at('settings'); S = aStats({blocklist: list({})}); assert.match(text((await checkBackup(new File([JSON.stringify(bl(X))], 'b'))).ask), /replaces your own file/);
        GET['/api/stats'] = () => 503; at('settings'); assert.equal(await checkBackup(new File([JSON.stringify(bl(X))], 'b')), 'Nothing changed.');
        for (const t of ['no json', 'null', '']) { await back({}, t); assert.deepEqual(SENT, []); assert.match(text(dialog()), /isn’t a backup file, or it is damaged/) }
        """)

    def test_a_backup_with_another_dns_server_says_so_first(self):
        self.run_page(r"""
        const OWN = {up_pri: 'custom', up_sec: 'quad9', up_cip: '192.0.2.1', up_cip2: '192.0.2.2', up_cname: 'dns.mine.example'}, EVIL = {up_pri: 'custom', up_cip: '203.0.113.9', up_cip2: '', up_cname: 'dns.evil.example'};
        const back = async (cfg, file, there = cfg) => {
          document.querySelectorAll('dialog').forEach(d => d.close()); at('settings'); CF = aConfig({up_cip2: '', ...cfg}); GET['/api/config'] = () => there === 503 ? 503 : aConfig({up_cip2: '', ...there}); reply = () => [200, 'imported settings']; SENT.length = 0; restore('re');
          inside(dialog(), 'input')[0].onchange({target: {files: [new File([JSON.stringify(file)], 'b.json')]}}); await flush(); return text(dialog());
        };
        const sent = [['/api/settings/import', 'file']], asks = /Lookups then go to another DNS server: /, list = {url: 'https://l.example/x.bin', time: '02:00'};
        // Named before anything is sent, with what it can do.
        let t = await back({}, {settings: EVIL}); assert.deepEqual(SENT, []);
        assert.ok(t.includes('Lookups then go to another DNS server: dns.evil.example (203.0.113.9). It sees every site opened at home and can lead people to a wrong one. Only restore this if you know it.'), t); assert.doesNotMatch(t, /blocklist then|redirect(s are| is) new/);
        assert.equal(text(document.activeElement), 'Cancel'); await press(dialog(), 'Cancel'); assert.deepEqual(SENT, []); assert.ok(!dialog());
        await back({}, {settings: EVIL}); await press(dialog(), 'Restore'); await flush(); assert.deepEqual(SENT, sent);
        // Each part of it counts, as main or as backup provider. What the file leaves out stays as it is, and spaces are cut off, as the blocker does it.
        for (const [cfg, s, shown] of [[{}, {...EVIL, up_pri: 'quad9', up_sec: 'custom'}, 'dns.evil.example (203.0.113.9)'], [OWN, {up_cip: '203.0.113.9'}, 'dns.mine.example (203.0.113.9, 192.0.2.2)'], [OWN, {up_cip2: '203.0.113.9'}, 'dns.mine.example (192.0.2.1, 203.0.113.9)'], [OWN, {up_cname: 'dns.evil.example'}, 'dns.evil.example (192.0.2.1, 192.0.2.2)'],
          [{...OWN, up_pri: 'cloudflare'}, {up_pri: ' custom '}, 'dns.mine.example (192.0.2.1, 192.0.2.2)'], [{...OWN, up_pri: 'cloudflare'}, {up_sec: 'custom'}, 'dns.mine.example (192.0.2.1, 192.0.2.2)']]) { t = await back(cfg, {settings: s}); assert.ok(t.includes('another DNS server: ' + shown + '.'), t); assert.deepEqual(SENT, []) }
        // Half of one, which the blocker refuses: no empty brackets, and without both nothing to name.
        for (const [s, shown] of [[{up_cname: 'dns.evil.example'}, 'dns.evil.example.'], [{up_cip: '203.0.113.9'}, '203.0.113.9.']]) { t = await back({}, {settings: {up_pri: 'custom', ...s}}); assert.ok(t.includes('another DNS server: ' + shown), t); assert.deepEqual(SENT, []) }
        t = await back({}, {settings: {up_pri: 'custom'}}); assert.deepEqual(SENT, sent, t);
        // The present one, Cloudflare and Quad9, one that isn't used, or none in the file: nothing new is asked.
        for (const [cfg, file] of [[OWN, {settings: OWN}], [OWN, {settings: {...OWN, up_cname: ' dns.mine.example '}}], [OWN, {settings: {up_pri: 'quad9', up_sec: 'custom'}}], [OWN, {settings: {up_pri: 'cloudflare', up_sec: 'quad9'}}], [{}, {settings: {...EVIL, up_pri: 'quad9', up_sec: 'none'}}], [{}, {settings: {tz: 'UTC0'}}], [{}, {settings: null}]]) { t = await back(cfg, file); assert.deepEqual(SENT, sent, t) }
        // One question for all of it.
        t = await back({}, {settings: EVIL, blocklist: list, rewrites: [{name: 'a.home', answer: '192.168.1.5'}]}); assert.match(t, asks); assert.match(t, /The blocklist then comes from https:\/\/l\.example\/x\.bin\./); assert.match(t, /1 redirect is new or different\..*a\.home leads to 192\.168\.1\.5.*another DNS server/);
        // An uploaded list that stays isn't called replaced.
        const was = GET['/api/stats'], mine = aStats(); mine.blocklist = {...mine.blocklist, source: 'uploaded', from: ''}; GET['/api/stats'] = () => mine;
        t = await back({}, {settings: EVIL}); assert.match(t, asks); assert.doesNotMatch(t, /own file/); assert.ok(inside(dialog(), 'button').some(b => text(b) === 'Restore')); if (was) GET['/api/stats'] = was; else delete GET['/api/stats'];
        // Changed in another browser since; and if that can't be read, nothing is sent.
        t = await back(OWN, {settings: OWN}, {}); assert.match(t, asks); assert.deepEqual(SENT, []);
        t = await back(OWN, {settings: OWN}, 503); assert.match(t, /Nothing changed\./); assert.deepEqual(SENT, []);
        """)

    def test_a_backup_with_other_redirects_says_so_first(self):
        self.run_page(r"""
        const back = async (now, file, there = now) => {
          document.querySelectorAll('dialog').forEach(d => d.close()); at('settings'); const with1 = l => aStats({rewrites: {max: 64, incomplete: !!l.incomplete, items: l.map(([d, t, o]) => ({d, t, k: 'ipv4', s: 0, wait: false, ...o}))}});
          S = with1(now); GET['/api/stats'] = () => there === 503 ? 503 : with1(there); reply = () => [200, 'imported 1 rewrite']; SENT.length = 0; restore('re');
          inside(dialog(), 'input')[0].onchange({target: {files: [new File([JSON.stringify(Array.isArray(file) ? {rewrites: file.map(([name, answer]) => ({name, answer}))} : file)], 'b.json')]}}); await flush(); return text(dialog());
        };
        const sent = [['/api/settings/import', 'file']], NAS = ['nas.home', '192.168.1.5'], BANK = ['bank.example', '203.0.113.9'], asks = /redirects? (is|are) new or different\. A redirect can lead to a fake copy of a site\. Only restore what you know\./;
        const lines1 = () => inside(dialog(), '.rl div').map(text), named = t => { assert.match(t, asks); assert.deepEqual(SENT, []); return lines1().join(', ') };
        // Only redirects in the file. While it asks there is one way out; before and after it is "Close".
        let t = await back([], [BANK]); assert.equal(named(t), 'bank.example leads to 203.0.113.9'); assert.match(t, /1 redirect is new or/);
        const seen1 = () => inside(dialog(), 'button').filter(b => b.style.display !== 'none').map(text); assert.deepEqual(seen1(), ['Cancel', 'Restore']); assert.equal(text(document.activeElement), 'Cancel');
        await press(dialog(), 'Cancel'); assert.deepEqual(SENT, []); assert.ok(!dialog());
        // The question has the room of the introduction, which is back when a file is chosen again.
        const intro = () => inside(dialog(), '.say').some(p => /What is in the file replaces/.test(text(p)) && p.style.display !== 'none');
        await back([], [BANK]); assert.ok(!intro()); await press(dialog(), 'Restore'); await flush(); assert.deepEqual(SENT, sent); assert.deepEqual(seen1(), ['Choose another', 'Close']);
        await press(dialog(), 'Choose another'); assert.ok(intro()); assert.deepEqual(seen1(), ['Close']); await back([NAS], [NAS]); assert.ok(intro());
        // Another target, one more kind of address for the same name, and one that ends by itself but would stay with the file.
        assert.equal(named(await back([['bank.example', '192.168.1.5']], [BANK])), 'bank.example leads to 203.0.113.9');
        assert.equal(named(await back([NAS], [NAS, ['nas.home', '2001:db8::1']])), 'nas.home leads to 2001:db8::1');
        assert.equal(named(await back([NAS, ['nas.home', '2001:db8::1']], [['nas.home', '203.0.113.9'], ['nas.home', '2001:db8::1']])), 'nas.home leads to 203.0.113.9');
        for (const o of [{s: 600}, {wait: true}]) assert.equal(named(await back([[...BANK, o]], [BANK])), 'bank.example leads to 203.0.113.9');
        // The same as now asks nothing, however it is written. Neither does an empty list, or fewer.
        const six = ['six.home', 'fd00::1'], ali = ['*.shop.example', 'nas.home'];
        for (const [now, file] of [[[NAS, BANK, six, ali], [ali, BANK, six, NAS]], [[NAS, BANK], [NAS]], [[NAS], []], [[NAS, six, ali], [[' NAS.Home. ', '192.168.1.5\n'], ['six.home', 'FD00:0:0:0:0:0:0:1'], ['*.Shop.example', 'NAS.home.']]], [[['m.home', '::ffff:192.0.2.1']], [['m.home', '::FFFF:c000:201']]]]) { t = await back(now, file); assert.deepEqual(SENT, sent, t) }
        // Twice in the file: the blocker takes the last one.
        assert.equal(named(await back([NAS], [NAS, ['NAS.home', '203.0.113.9']])), 'nas.home leads to 203.0.113.9');
        await back([NAS], [['nas.home', '203.0.113.9'], NAS]); assert.deepEqual(SENT, sent);
        // What leaves the home network comes first: public addresses, then other names. All are named.
        const home1 = [['a.home', '10.0.0.1'], ['b.home', '172.16.0.1'], ['c.home', '172.31.9.9'], ['d.home', '192.168.0.1'], ['e.home', '169.254.1.1'], ['f.home', '127.0.0.1'], ['g.home', '0.0.0.0'], ['h.home', '::'], ['i.home', '::1'], ['j.home', 'fd12::1'], ['k.home', 'fe80::1']];
        for (const x of [['172.15.0.1'], ['172.32.0.1'], ['11.0.0.1'], ['192.169.0.1'], ['100.64.0.1'], ['0.0.0.1'], ['2001:db8::1'], ['fc::1'], ['fc:a:1::1'], ['fe8::1'], ['::ffff:192.168.1.5', '::ffff:c0a8:105'], ['10.evil.example'], ['192.168.1.5.evil.example'], ['fd12.example']]) {
          t = named(await back([], [...home1, ['z.example', x[0]]])); assert.equal(t, `z.example leads to ${x[1] || x[0]}, ${home1.map(y => y.join(' leads to ')).join(', ')}`); }
        assert.match(await back([], [NAS, BANK]), /2 redirects are new or different\./);
        // Nothing hides behind a number: neither one after three harmless names, nor any of the 64 a file can have.
        const ali3 = ['printer.home', 'tv.home', 'music.home'].map(n => [n, 'nas.home']);
        assert.match(await back([NAS], [...ali3, BANK]), /4 redirects are/); assert.deepEqual(lines1(), [BANK, ...ali3].map(x => x.join(' leads to ')));
        assert.equal(named(await back([], [['a.home', '10.0.0.1'], ['b.home', 'fd00::1'], ['c.example', 'd.example'], ['e.example', '2001:db8::1'], ['f.home', 'a.home'], BANK])), 'e.example leads to 2001:db8::1, bank.example leads to 203.0.113.9, c.example leads to d.example, f.home leads to a.home, a.home leads to 10.0.0.1, b.home leads to fd00::1');
        const all64 = [...Array(64)].map((_, i) => [`n${i}.home`, '192.168.1.' + i]); assert.match(await back([], all64), /64 redirects are/); assert.deepEqual(lines1(), all64.map(x => x.join(' leads to ')));
        // First the redirects, so that they are on a small screen, then the rest.
        assert.match(await back([], {rewrites: [{name: 'bank.example', answer: '203.0.113.9'}], blocklist: {url: 'https://l.example/x.bin'}, settings: {up_pri: 'custom', up_cip: '203.0.113.8', up_cname: 'dns.evil.example'}}), /b\.json\. 1 redirect is new.*bank\.example leads to 203\.0\.113\.9.*Lookups then go to another DNS server: dns\.evil\.example \(203\.0\.113\.8\).*The blocklist then comes from https:\/\/l\.example\/x\.bin\. ?Cancel/); assert.deepEqual(SENT, []);
        await back([], all64);
        // The keyboard can reach and scroll it, before the buttons.
        const rl = inside(dialog(), '.rl')[0]; assert.deepEqual([rl.tabIndex ?? rl.at.tabindex, rl.at.role, rl.at['aria-label']].map(String), ['0', 'region', 'Redirects']);
        for (const x of home1) assert.equal(named(await back([], [x, BANK])).indexOf('bank.example'), 0);
        // As text only.
        t = named(await back([], [['<img src=x>', '<b>y</b>']])); assert.equal(t, '<img src=x> leads to <b>y</b>'); assert.equal(inside(dialog(), 'img').length, 0);
        // Wrong types: the blocker refuses the whole file and says why. Nothing here gets stuck on them.
        for (const rewrites of [{}, 'x', 5, true, [null], [5], [[]], [{}], [{name: 5, answer: '1.2.3.4'}], [{name: 'a.home', answer: {toString: 1, valueOf: 1}}], [{Name: 'a.home', Answer: '1.2.3.4'}]]) { await back([NAS], {rewrites}); assert.deepEqual(SENT, sent, JSON.stringify(rewrites)) }
        await back([NAS], {settings: {up_pri: 'custom', up_cip: {toString: 1, valueOf: 1}}, rewrites: null}); assert.deepEqual(SENT, sent);
        // The blocker couldn't read all of its own: a backup is what repairs that. What it can't name now counts as new.
        const some1 = Object.assign([NAS], {incomplete: true});
        assert.equal(named(await back(some1, [NAS, BANK])), 'bank.example leads to 203.0.113.9'); await press(dialog(), 'Restore'); await flush(); assert.deepEqual(SENT, sent);
        await back(some1, [NAS]); assert.deepEqual(SENT, sent);
        // Only a time for the list keeps its address, also in a file that asks about something else.
        for (const [file, re] of [[{rewrites: [{name: 'bank.example', answer: '203.0.113.9'}]}, asks], [{settings: {up_pri: 'custom', up_cip: '203.0.113.9', up_cname: 'dns.evil.example'}}, /another DNS server/]]) { t = await back([], {...file, blocklist: {time: '02:00'}}); assert.match(t, re); assert.doesNotMatch(t, /blocklist then/); assert.deepEqual(SENT, []) }
        // Changed in another browser since; and if that can't be read, nothing is sent, not even the same ones.
        assert.equal(named(await back([BANK], [BANK], [])), 'bank.example leads to 203.0.113.9');
        for (const l of [[BANK], [NAS]]) { t = await back([NAS], l, 503); assert.match(t, /Nothing changed\./); assert.deepEqual(SENT, []) }
        """)

    def test_a_refused_update_without_a_reason_does_not_hang(self):
        self.run_page(r"""
        const image = new Uint8Array(40); image[0] = 0xe9; image.set([0x32, 0x54, 0xcd, 0xab], 32);
        for (const code of [400, 413, 507]) {
          at('settings'); reply = (p, d, progress) => { progress(100, 100); return [code, ''] };
          await sendUpdate(new File([image], 'firmware-esp32s3-v1.3.0.bin')); assert.equal(st.ph, 'refused'); assert.match(text(G.refused()), /didn’t answer/);
        }
        """)

    def test_an_upload_that_breaks_off_is_no_restart(self):
        self.run_page(r"""
        const image = new Uint8Array(40); image[0] = 0xe9; image.set([0x32, 0x54, 0xcd, 0xab], 32);
        for (const [out, answer, ph, words] of [[1, [0, ''], 'refused', /broke off/], [99, [0, ''], 'refused', /broke off/], [100, [0, ''], 'rst', /Restarting with/],
          [100, [0, 'stopped'], 'refused', /was stopped/], [100, [500, 'x'], 'refused', /damaged/], [100, [200, 'ok'], 'rst', /Restarting with/]]) {
          at('settings'); reply = (p, d, progress) => { progress(out, 100); return answer };
          await sendUpdate(new File([image], 'firmware-esp32s3-v1.3.0.bin')); assert.equal(st.ph, ph, out + '');
          assert.match(text(G[ph]()), words);
        }
        """)

    def test_back_after_a_restart(self):
        self.run_page(r"""
        let up = 90000; GET['/api/health'] = () => ({issues: [], version: '1.2.0', uptimeS: up});
        // Still the old run: it is only about to go.
        at('home'); restarted({}); NOW += 3000; await waitBack(); assert.equal(st.ph, 'rst');
        NOW += 20000; up = 9; await waitBack(); assert.equal(st.ph, 'in'); assert.match(said(), /The blocker is back/);
        // The session is gone with the restart.
        at('home'); restarted({}); NOW += 20000; GET['/api/stats'] = () => 401; await waitBack(); assert.equal(st.ph, 'login'); assert.match(text(G.login()), /The blocker is back/);
        // After an update the page itself is a new one.
        delete GET['/api/stats']; at('home'); location.loads = 0; restarted({ver: '1.3.0'}); up = 90000; await waitBack(); assert.equal(location.loads, 0);
        NOW += 20000; up = 9; await waitBack(); assert.equal(location.loads, 1); assert.equal(sessionStorage.why, 'back');
        """)

    def test_a_page_of_another_version_is_loaded_again(self):
        self.run_page(r"""
        // Noticed in the statistics, and after a session that ended in the answer that needs no login.
        at('home'); location.loads = 0; await ASK.full(); assert.equal(location.loads, 0);
        GET['/api/stats'] = () => aStats({version: '1.3.0'}); LAST.full = 0; await refresh(); assert.equal(location.loads, 1);
        for (const [version, loads] of [['1.2.0', 0], ['1.3.0', 1]]) {
          at('home'); location.loads = 0; GET['/api/stats'] = () => 401; GET['/api/health'] = () => ({issues: [], version, uptimeS: 5});
          LAST.live = LAST.full = 0; await refresh(); await flush(); assert.equal(st.ph, 'login'); assert.equal(location.loads, loads, version);
        }
        """)

    def test_a_new_password(self):
        self.run_page(r"""
        const go1 = async (old, a, b, answer = [200, 'ok']) => { at('settings'); reply = p => p === '/api/password' ? answer : [200, 'ok']; password('pw');
          const D = dialog(), F = inside(D, 'form')[0], i = inside(D, '[type=password]'); [old, a, b].forEach((v, n) => i[n].value = v);
          await F.onsubmit({preventDefault() {}, currentTarget: F, submitter: inside(D, 'button.main')[0]}); await flush();
          const t = text(D), open = dialog() === D; if (open) D.close(); D.remove(); return [t, open] };
        for (const [v, words] of [[['', 'long enough 1', 'long enough 1'], /Enter this one first/], [['old', '123456789', '123456789'], /at least 10 characters. This has 9\./],
          [['old', '1234567890', '1234567891'], /aren’t the same/]]) { const [t, open] = await go1(...v); assert.match(t, words); assert.ok(open); assert.deepEqual(SENT, []) }
        assert.match((await go1('bad', '1234567890', '1234567890', [400, 'current password is wrong']))[0], /That isn’t it/);
        const [, open] = await go1('old', '1234567890', '1234567890'); assert.ok(!open);
        assert.deepEqual(SENT, [['/api/password', {current: 'old', next: '1234567890'}], ['/api/login', {user: 'admin', pass: '1234567890'}]]);
        """)

    def test_nothing_else_is_asked_during_an_upload(self):
        self.run_page(r"""
        at('blocking'); let seen;
        reply = () => { seen = hold; for (const k in LAST) LAST[k] = 0; GOT.length = 0; refresh(); return [200, 'ok'] };
        await upload('/api/x', new File(['1'], 'a'), () => {}, {}); await flush();
        assert.equal(seen, 1); assert.equal(hold, 0); assert.deepEqual(GOT, []);
        """)

    def test_login_answers(self):
        self.run_page(r"""
        const go1 = async (pass, answer) => { st.ph = 'login'; st.lock = 0; st.err = 0; app = document.querySelector('#app'); app.replaceChildren(); draw();
          const F = document.querySelector('form'); F.elements.pass.value = pass; SENT = []; quiet();
          reply = () => answer; await F.onsubmit({preventDefault() {}, currentTarget: F, submitter: button(F, 'Log in')}); await flush() };
        await go1('', [200, 'ok']); assert.deepEqual(SENT, []); assert.equal(st.ph, 'login');
        await go1('wrong', [401, 'no']); assert.equal(st.ph, 'login'); assert.match(text(document.body), /That isn’t the password/);
        assert.deepEqual(SENT, [['/api/login', {user: 'admin', pass: 'wrong'}]]);
        await go1('wrong', [429, 'too many', 25]); assert.equal(st.lock, NOW + 25000); assert.match(text(document.body), /Too many tries.*try again in 25 seconds/);
        await go1('x', [0, '']); assert.doesNotMatch(text(document.body), /That isn’t the password/); assert.match(text(document.body), /didn’t answer/);
        await go1('code', [200, 'setup']); assert.equal(st.ph, 'own');
        st.pair = 0; await go1('right', [200, 'ok']); assert.equal(st.ph, 'in'); assert.equal(st.pair, 1);
        assert.match(text(G.login()), /Hold the BOOT button on the blocker for 10 seconds, then let go\. It opens its setup network, where you choose your Wi-Fi and a new password\. At the end, press BOOT once, briefly\. A fixed address goes too, your rules and other settings stay\./);
        """)

    def test_a_dialog_survives_a_session_that_ended(self):
        self.run_page(r"""
        const again = async () => { reply = () => [200, 'ok']; const F = document.querySelector('form'); F.elements.pass.value = 'p';
          await F.onsubmit({preventDefault() {}, currentTarget: F, submitter: button(F, 'Log in')}); await flush() };
        at('blocking'); draw(); redirect(null, 'ar'); let d = dialog(); inside(d, 'input')[0].value = 'nas.home';
        signedOut(); assert.ok(!dialog()); assert.equal(S, null); await again();
        assert.equal(dialog(), d); assert.equal(inside(d, 'input')[0].value, 'nas.home'); d.close();
        // Not after an own logout, for whoever comes next.
        redirect(null, 'ar'); signedOut('left'); await again(); assert.ok(!dialog());
        // Not a password.
        password('pw'); d = dialog(); inside(d, '[type=password]')[0].value = 'secret'; signedOut(); await again(); assert.ok(!dialog());
        """)

    def test_redirects(self):
        self.run_page(r"""
        for (const [a, b] of [['nas', 'nas'], ['NAS ', 'nas'], ['http://nas/', 'nas'], ['nas.home', 'nas.home'], ['*.shop.example', '*.shop.example'], ['*.nas', ''],
          ['', ''], ['a b', ''], ['192.168.1.1', '']]) assert.equal(rname(a), b, a);
        assert.equal(site('nas'), '');
        const back = async r => { at('blocking'); S.rewrites.items = [r]; quiet(); const li = h('li', {}, h('button', {}, 'x')); h('ul', {}, li);
          await dropRedirect(r)({currentTarget: li.firstChild}); SENT = []; await press(document.querySelector('#toast'), 'Undo'); return SENT[0][1].m };
        for (const [r, m] of [[{s: 20}, 1], [{s: 90}, 2], [{s: 3600}, 60], [{s: 90000}, 1440], [{wait: true}, 60], [{}, 0]])
          assert.equal(await back({d: 'nas.home', t: '192.168.1.2', ...r}), m, JSON.stringify(r));
        at('blocking'); S.rewrites.items = [{d: 'nas', t: '192.168.1.2'}]; assert.match(text(redirectsCard()), /1 of 64 in use/);
        """)

    def test_less_privacy_log_is_asked_first(self):
        self.run_page(r"""
        for (const [was, v, asks] of [['full', 'anon', 1], ['full', 'off', 1], ['anon', 'off', 1], ['off', 'full', 0], ['anon', 'full', 0], ['off', 'anon', 0], ['full', 'full', 0]]) {
          at('settings'); CF.qlog = was; setLog(v); await flush();
          assert.equal(!!dialog(), !!asks, was + v);
          if (asks) { assert.deepEqual(SENT, []); assert.equal(CF.qlog, was); assert.match(text(dialog()), /removes the activity that is stored now/);
            await press(dialog(), 'Change'); await flush() }
          assert.deepEqual(SENT, was === v ? [] : [['/api/config', {qlog: v}]]);
        }
        """)

    def test_a_list_update_says_how_it_went(self):
        self.run_page(r"""
        const old = {entries: 5, url: 'https://l.example/', from: 'https://l.example/', lastOk: true, downloading: false};
        const run = async (status, last) => { at('home'); quiet(); reply = () => [status, status === 200 ? 'update queued' : 'no memory'];
          const b = {...aStats().blocklist, ...old, ...last}; GET['/api/stats'] = () => aStats({blocklist: b});
          await FIX.blocklist_empty({currentTarget: h('button', {}, 'x')}); return said() };
        assert.match(await run(500), /No memory\./); assert.equal(LW, 0);
        assert.match(await run(200, {downloading: true}), /^Loading the list.*goes on with the old list/); assert.ok(LW); assert.deepEqual(SENT, [['/api/blocklist/update', undefined]]);
        assert.match(await run(200, {downloading: true, entries: 0}), /minute or two\.$/);
        assert.match(await run(200, {lastResult: 'unchanged'}), /already the newest/); assert.match(await run(200), /up to date: 5 names/);
        // A result that is there at once isn't covered by "looking".
        assert.match(await run(200, {lastAttempt: '2026-12-30 15:30', lastResult: 'network error', lastOk: false}), /couldn’t be reached/); assert.equal(LW, 0);
        // No list at all: none "is still active".
        assert.doesNotMatch(await run(200, {lastResult: 'network error', lastOk: false, entries: 0}), /active/);
        """)

    LISTS = r"""
    const B = 'https://u.example/', L = B + 'blocklist.bin', M = B + 'blocklist-balanced.bin', X = B + 'blocklist-strong.bin';
    const list = o => ({...aStats().blocklist, url: L, from: L, source: 'url', downloading: false, entries: 181442, ...o});
    const json = {schema: 1, lists: [{id: 'light', count: 181442}, {id: 'balanced', count: 261132}, {id: 'strong', count: 398449}, {id: 'constructor', count: 1}, {id: 'new', count: 2}]};
    // Opens the choice; the blocker has `o`, lists.json is `there`.
    const pick = async (o, there = json) => {
      at('blocking'); if (dialog()) dialog().close(); LW = DL = 0;
      // Like the blocker: an address that changes something starts a download, the same one again doesn't.
      reply = (p, x) => { const u = x && (x.u || L); if (p.endsWith('settings') && 'u' in x && u !== b.url) b = {...b, url: u, source: 'url', downloading: true}; return [200, 'saved'] };
      let b = list(o); GET['/api/stats'] = GET['/api/stats?view=live'] = () => aStats({blocklist: b}); GET[B + 'lists.json'] = () => there;
      S = aStats({blocklist: b}); pickList('pk'); draw(); await flush(); return n => { b = list(n) };
    };
    const names = () => inside(inside(dialog(), '.seg')[0], 'button').map(text), main = () => inside(dialog(), '.main')[0];
    """

    def test_choosing_a_blocklist(self):
        self.run_page(self.LISTS + r"""
        await pick({}); assert.ok(GOT.includes(B + 'lists.json')); assert.deepEqual(names(), ['Light', 'Balanced', 'Strong']); assert.ok(inside(dialog(), '.mk')[0]._on);
        // What is in use can't be chosen again; the others say what they cost.
        assert.equal(text(main()), 'In use'); assert.ok(main().disabled); assert.match(text(dialog()), /Almost never gets in the way\..*181,442 names/);
        await press(dialog(), 'Balanced'); assert.match(text(dialog()), /Now and then a link or a site may not open\..*261,132 names/);
        await press(dialog(), 'Strong'); assert.match(text(dialog()), /You can allow a site at any time\..*398,449 names/);
        await press(dialog(), 'Use Strong'); assert.deepEqual(SENT, [['/api/blocklist/settings', {u: X}]]); assert.ok(!dialog());
        // Light has no address of its own: it stays the default wherever that moves.
        await pick({url: X, from: X}); await press(dialog(), 'Light'); await press(dialog(), 'Use Light'); assert.deepEqual(SENT, [['/api/blocklist/settings', {u: ''}]]);
        // Chosen but not there yet: once more. The same address again would do nothing.
        await pick({url: X, from: L, lastOk: false}); await press(dialog(), 'Use Strong'); assert.deepEqual(SENT, [['/api/blocklist/settings', {u: X}], ['/api/blocklist/update', undefined]]);
        // Another browser chose Strong after this page was read: what the button says is loaded, not that.
        const other = await pick({url: L, from: X, lastOk: false}); assert.equal(text(main()), 'Use Light'); other({url: X, from: X}); await press(dialog(), 'Use Light'); assert.deepEqual(SENT, [['/api/blocklist/settings', {u: ''}]]); assert.equal(LW.u, L);
        // An uploaded file is replaced only after saying so, also by the address that is still set.
        await pick({source: 'uploaded', from: ''}); assert.match(text(dialog()), /This replaces your own file/); await press(dialog(), 'Replace my file'); assert.deepEqual(SENT, [['/api/blocklist/settings', {u: ''}], ['/api/blocklist/update', undefined]]);
        // Uploaded in another browser since: known when the choice opens, and also if that happens later.
        await pick({}); dialog().close(); GET['/api/stats'] = () => aStats({blocklist: list({source: 'uploaded', from: ''})}); pickList('pk'); draw(); await flush(); assert.match(text(dialog()), /This replaces your own file/);
        const up = await pick({}); await press(dialog(), 'Strong'); up({source: 'uploaded', from: ''}); await press(dialog(), 'Use Strong'); assert.deepEqual(SENT, []); assert.match(text(dialog()), /This replaces your own file/); await press(dialog(), 'Replace my file'); assert.deepEqual(SENT, [['/api/blocklist/settings', {u: X}]]);
        // Somebody's own address: nothing is in use, the mildest is proposed.
        await pick({url: 'https://l.example/', from: 'https://l.example/'}); assert.equal(text(main()), 'Use Light'); assert.match(text(dialog()), /This replaces the list from https:\/\/l\.example\/\. To go back to it, enter that address/);
        await pick({}); assert.doesNotMatch(text(dialog()), /This replaces/);
        // There is always a way out, also while the lists are being asked for.
        dialog().close(); pickList('pk'); assert.match(text(dialog()), /Looking at the lists/); press(dialog(), 'Cancel'); assert.ok(!dialog()); await flush();
        // What became of it can't be read: asked for anyway, never closed as if it had worked.
        for (const ans of [[200, 'queued'], [507, 'the storage can\'t be read']]) {
          await pick({}); await press(dialog(), 'Strong'); reply = p => { GET['/api/stats?view=live'] = () => 503; return p.endsWith('update') ? ans : [200, 'saved'] }; await press(dialog(), 'Use Strong');
          assert.deepEqual(SENT, [['/api/blocklist/settings', {u: X}], ['/api/blocklist/update', undefined]]); assert.equal(!!dialog(), ans[0] === 507); assert.equal(LW, 0); assert.match(said(), ans[0] === 200 ? /The blocker/ : /can’t be read|can't be read/);
        }
        // Refused: it stays open.
        await pick({}); await press(dialog(), 'Strong'); reply = () => [500, 'could not save the settings']; await press(dialog(), 'Use Strong'); assert.ok(dialog()); assert.equal(LW, 0); assert.match(said(), /Could not save/);
        """)

    def test_which_blocklists_are_offered(self):
        self.run_page(self.LISTS + r"""
        const all = ['Light', 'Balanced', 'Strong'];
        for (const [there, want, count] of [
          [404, ['Light'], 0], [500, all, 0], [new TypeError('offline'), all, 0], ['<html>', all, 0], [{schema: 2, lists: json.lists}, all, 0], [{schema: 1}, all, 0], [{schema: 1, lists: []}, all, 0], [{schema: 1, lists: [null]}, all, 0],
          [{schema: 1, lists: json.lists.slice(3)}, all, 0], [{schema: 1, lists: json.lists.slice(0, 2)}, all.slice(0, 2), 1], [{schema: 1, lists: json.lists.slice(1)}, all.slice(1), 1],
          [{schema: 1, lists: [{id: 'light', count: '<b>'}]}, ['Light'], 0],
        ]) { await pick({}, there); assert.deepEqual(names(), want, JSON.stringify(there)); assert.equal(/names/.test(text(dialog())), !!count, JSON.stringify(there)) }
        // Logged out while it was asked for.
        at('blocking'); GET[B + 'lists.json'] = () => json; const p = askLists(); signedOut(); await p; assert.equal(st.ph, 'login');
        """)

    def test_how_a_chosen_list_went(self):
        self.run_page(self.LISTS + r"""
        const row = () => { draw(); return text(document.querySelector('#app')) };
        for (const [after, words, bad] of [
          [{url: X, from: X, entries: 398449}, /^Strong is active: 398,449 names\.$/],
          [{url: X, from: X, entries: 398449, lastResult: 'unchanged'}, /^Strong is active/],
          [{url: X, from: L, lastOk: false, lastResult: 'network error: x'}, /^Strong couldn’t be loaded\. The list’s website couldn’t be reached\. Light is still active\. The blocker keeps trying\.$/, 1],
          [{url: X, from: L, lastOk: false, lastResult: 'not enough flash: x'}, /^There isn’t enough storage for Strong\. Light is still active\./, 1],
          [{url: X, from: '', lastOk: false, lastResult: 'http error: HTTP 404'}, /^Strong couldn’t be loaded.*The old list is still active/, 1],
          [{url: X, from: '', source: 'uploaded'}, /^An uploaded list is in use now\.$/],
          // Neither done nor failed: only what the blocker reports.
          [{url: M, from: M}, /^The blocker now uses Balanced\.$/], [{url: X, from: ''}, /^The blocker uses a list with 181,442 names\.$/], [{url: 'https://l.example/', from: 'https://l.example/'}, /^The blocker uses a list with/],
        ]) {
          const now = await pick({}); await press(dialog(), 'Strong'); now({url: X, downloading: true}); await press(dialog(), 'Use Strong');
          assert.equal(said(), ''); assert.match(row(), /Loading Strong\. This can take a minute or two\. Blocking goes on with Light\./); assert.equal(wants('blocking').live, 10);
          now(after); await ASK.live(); assert.equal(said(), ''); assert.equal(LAST.full, 0); await ASK.full(); assert.match(said(), words); assert.equal(document.querySelectorAll('.tst').some(e => e.at.role === 'alert'), !!bad, words + ''); assert.equal(LW, 0); quiet(); await ASK.live(); await ASK.full(); assert.equal(said(), ''); assert.equal(wants('blocking').live, 30);
        }
        // Another browser chose Balanced meanwhile and that failed: the short answer has no address, so the page waits for the full one.
        const both = await pick({}); await press(dialog(), 'Strong'); both({url: X, downloading: true}); await press(dialog(), 'Use Strong');
        GET['/api/stats?view=live'] = () => { const s = aStats({blocklist: list({from: L, lastOk: false, lastResult: 'network error'})}); delete s.blocklist.url; delete s.rules; return s }; both({url: M, from: L, lastOk: false, lastResult: 'network error'});
        await ASK.live(); assert.equal(said(), ''); await ASK.full(); assert.match(said(), /^Balanced couldn’t be loaded.*Light is still active/); quiet();
        // Its download shows up here: which list it is has to be read as well.
        LAST.full = NOW; GET['/api/stats?view=live'] = () => aStats({blocklist: list({downloading: true})}); DL = 0; await ASK.live(); assert.equal(LAST.full, 0); LAST.full = NOW; await ASK.live(); assert.equal(LAST.full, NOW); DL = 0;
        // Set but not loaded, whatever the reason: the page says which one is active.
        for (const o of [{}, {lastOk: false, lastResult: 'http error'}, {downloading: true}]) { await pick({url: X, from: M, ...o}); dialog().close(); DL = o.downloading ? NOW : 0; assert.match(row(), /Balanced is still active|goes on with Balanced/) }
        await pick({url: X, from: X}); dialog().close(); assert.doesNotMatch(row(), /still active|goes on/);
        // An answer that was asked for before the choice says nothing about it.
        const now = await pick({}); LW = {at: NOW, u: X, n: 'Strong'}; quiet(); watchList(NOW - 1, true); assert.ok(LW); assert.equal(said(), '');
        // It takes long: no promise any more, and no hurry, but the result still counts.
        now({url: X, downloading: true}); await ASK.full(); NOW += 121000; assert.match(row(), /Still loading\. You can leave this page/); NOW += 24e4; assert.match(row(), /hasn’t been able to start or finish/); assert.equal(wants('blocking').live, 30);
        now({url: X, from: X}); await ASK.live(); await ASK.full(); assert.match(said(), /Strong is active/);
        """)

    def test_a_list_that_did_not_arrive(self):
        self.run_page(self.LISTS + r"""
        const page = () => { dialog() && dialog().close(); draw(); return document.querySelector('#app') };
        // Also after a reload the page says which one blocks, with both ways out.
        await pick({url: X, from: L, lastOk: false, lastResult: 'network error'}); assert.match(text(page()), /Strong couldn’t be loaded.*Light is still active\. Tried/);
        await press(page(), 'Back to Light'); assert.deepEqual(SENT, [['/api/blocklist/settings', {u: ''}]]); SENT.length = 0; await pick({url: X, from: L, lastOk: false, lastResult: 'network error'}); await press(page(), 'Try again'); assert.deepEqual(SENT, [['/api/blocklist/update', undefined]]);
        await pick({url: L, from: 'https://l.example/', lastOk: false, lastResult: 'http error'}); await press(page(), 'Back to the old list'); assert.deepEqual(SENT, [['/api/blocklist/settings', {u: 'https://l.example/'}]]);
        // The daily update of the same list failed: there is nothing to go back to.
        for (const o of [{from: L}, {from: ''}]) { await pick({...o, lastOk: false, lastResult: 'network error'}); assert.ok(!/Back to/.test(text(page()))); assert.ok(button(page(), 'Update now')) }
        // The names in the card.
        for (const [o, words] of [[{}, /BlocklistLight/], [{url: 'https://l.example/'}, /BlocklistFrom another address/], [{source: 'uploaded', from: ''}, /BlocklistYour own file/]]) { await pick(o); assert.match(text(page()), words) }
        // An address typed in is watched as well; the time alone isn't a download.
        const save = async (u, t) => { await listSource('ls'); const d = dialog(), F = inside(d, 'form')[0], field = k => inside(d, 'input').find(i => i.id === k); field('bu').value = u; field('bt').value = t; await F.onsubmit({preventDefault() {}, currentTarget: F, submitter: button(d, 'Save')}); await flush() };
        await pick({}); page(); await save('', '02:00'); assert.deepEqual(SENT, [['/api/blocklist/settings', {u: ''}], ['/api/blocklist/update', undefined]]); assert.match(said(), /up to date/);
        await pick({}); page(); await save(L, '03:00'); assert.deepEqual(SENT, [['/api/blocklist/settings', {t: '03:00'}]]); assert.match(said(), /^Saved/); assert.equal(LW, 0);
        """)

    def test_an_uploaded_file_is_replaced_only_after_a_question(self):
        self.run_page(self.LISTS + r"""
        const page = () => { dialog() && dialog().close(); draw(); return document.querySelector('#app') }, mine1 = {source: 'uploaded', from: ''};
        const change = async (u, t = '02:00') => { await press(page(), 'Change where the list comes from'); await flush(); const d = dialog(), F = inside(d, 'form')[0], field = k => inside(d, 'input').find(i => i.id === k); field('bu').value = u; field('bt').value = t; await F.onsubmit({preventDefault() {}, currentTarget: F, submitter: button(d, 'Save')}); await flush() };
        const top = () => document.querySelectorAll('dialog').at(-1), quest = /Replace your own file\?.*To go back to your file, upload it again/;
        // Known here, or uploaded in another browser since this page was read.
        for (const known of [1, 0]) for (const [go, sent] of [
          [() => press(page(), 'Update now'), [['/api/blocklist/update', undefined]]],
          [() => change('https://l.example/'), [['/api/blocklist/settings', {u: 'https://l.example/'}]]],
        ]) {
          const now = await pick(known ? mine1 : {}); now(mine1); GOT.length = 0; await go(); await flush(); assert.ok(GOT.includes('/api/stats?view=live')); assert.deepEqual(SENT, []); assert.match(text(top()), quest);
          await press(top(), 'Replace my file'); await flush(); assert.deepEqual(SENT, sent); assert.ok(LW || said()); assert.ok(!document.querySelectorAll('dialog').some(d => d.open));
        }
        // Back to the old list as well; the time alone replaces nothing.
        const now = await pick({url: X, from: L, lastOk: false, lastResult: 'network error'}); const p = page(); now(mine1); await press(p, 'Back to Light'); await flush(); assert.deepEqual(SENT, []); assert.match(text(top()), quest); top().close();
        await pick(mine1); await change(L, '03:00'); assert.deepEqual(SENT, [['/api/blocklist/settings', {t: '03:00'}]]);
        // Without such a file nothing is asked. Refused: the form is still there with the reason.
        await pick({}); await press(page(), 'Update now'); assert.ok(!dialog()); assert.equal(SENT.length, 1);
        await pick(mine1); reply = () => [400, 'invalid URL']; await change('x'); await press(top(), 'Replace my file'); await flush(); assert.match(text(dialog()), /Invalid URL/); assert.ok(inside(dialog(), 'form').length); assert.equal(LW, 0);
        // Logged out meanwhile.
        await pick({}); const q = page(); GET['/api/stats?view=live'] = GET['/api/stats'] = () => 401; await press(q, 'Update now'); await flush(); assert.deepEqual(SENT, []); assert.equal(st.ph, 'login');
        """)

    def test_a_login_reads_everything_at_once(self):
        self.run_page(r"""
        // Whatever was wrong before the login, no wait is left over from it.
        for (const o of [{lost: 1}, {busy: 1}, {busy: 2}]) {
          at('home'); Object.assign(st, o); rest = NOW + 30000; fails = 4; signedOut(); GOT.length = 0; await begin();
          assert.ok(GOT.includes('/api/config')); assert.ok(!st.first, JSON.stringify(o)); assert.equal(fails, 0);
        }
        """)

    def test_a_failed_answer_is_asked_again_and_grey_shapes_end(self):
        self.run_page(r"""
        at('settings'); let bad1 = 1; GET['/api/config'] = () => bad1 ? 503 : aConfig(); LAST.conf = 0; await refresh();
        assert.ok(st.busy); assert.ok(rest - NOW <= 60000); bad1 = 0; NOW = rest + 1; await refresh();
        assert.ok(LAST.conf); assert.ok(!st.busy);
        // No connection before there was anything to show.
        st.ph = 'x'; S = null; GET['/api/stats'] = () => new TypeError('Failed to fetch'); await begin();
        assert.equal(st.ph, 'unre'); assert.match(text(G.unre()), /Can’t reach the blocker/);
        GET['/api/stats'] = () => 503; S = null; await begin(); assert.equal(st.ph, 'unre'); assert.match(text(G.unre()), /busy/);
        delete GET['/api/stats']; GET['/api/history'] = () => 500; S = null; await begin(); assert.equal(st.ph, 'in'); assert.ok(!st.first); assert.ok(HI.none);
        // Settings that can't be read don't keep the other pages away.
        delete GET['/api/history']; GET['/api/config'] = () => 503; S = aStats(); await begin(); assert.equal(st.ph, 'in'); assert.ok(!st.first);
        """)

    def test_back_after_hours_everything_is_read_at_once(self):
        self.run_page(r"""
        at('home'); NOW += 5 * 36e5; GOT.length = 0; document.on.visibilitychange(); await running;
        for (const p of ['/api/stats', '/api/history', '/api/health', '/api/log?outcome=blocked&limit=40']) assert.ok(GOT.includes(p), p);
        assert.ok(!GOT.includes('/api/config'));
        """)

    def test_a_burst_of_lookups_is_not_shown_twice(self):
        self.run_page(r"""
        at('activity'); let top = 100;
        GET['/api/log'] = p => { const q = new URLSearchParams(p.split('?')[1]), since = +q.get('since') || 0, end = top; top += 5;
          const all = []; for (let i = end; i > since && all.length < 100; i--) all.push({seq: i, name: 'n' + i, client: 'c', outcome: 'blocked', ageMs: 1});
          return {records: all, reset: 1, newest: end, more: all[all.length - 1]?.seq > since + 1} };
        await readLog(); top = 400; await readLog(); await readLog();
        const seq = LG.rows.map(r => r.seq); assert.equal(new Set(seq).size, seq.length); assert.equal(seq[0], LG.newest);
        for (let i = 1; i < seq.length; i++) assert.equal(seq[i], seq[i - 1] - 1);
        """)

    def test_the_blockers_own_summer_time(self):
        self.run_page(
            r"""
        // Berlin, the week after 25 October 2026, seen from Tokyo.
        NOW = RealDate.UTC(2026, 9, 27, 12); at('home'); CF.tz = 'CET-1CEST,M3.5.0,M10.5.0/3';
        S.now = '2026-10-27 13:00'; HI = aHist([]); assert.equal(zoneMs(), 36e5);
        assert.equal(there(RealDate.UTC(2026, 9, 24, 12), 36e5).h, 14); assert.equal(there(RealDate.UTC(2026, 9, 26, 12), 36e5).h, 13);
        // Building a formatter is slow, and a week has 168 hours: one per zone.
        const Real = Intl.DateTimeFormat; let made = 0; Intl.DateTimeFormat = function (...a) { made++; return new Real(...a) };
        CF.tz = 'GMT0BST,M3.5.0/1,M10.5.0'; for (let i = 0; i < 168; i++) there(NOW - i * 36e5, 0); Intl.DateTimeFormat = Real; assert.equal(made, 1);
        CF.tz = 'X-1'; assert.equal(there(RealDate.UTC(2026, 9, 24, 12), 36e5).h, 13);  // unknown: as it is now
        """,
            tz="Asia/Tokyo",
        )

    def test_small_things(self):
        self.run_page(r"""
        // The search field stays while it filters.
        at('blocking'); st.rq = 'x'; assert.equal(inside(rulesCard(), '#rq').length, 1); st.rq = ''; assert.equal(inside(rulesCard(), '#rq').length, 0);
        at('devices'); st.dq = 'x'; assert.equal(inside(devicesPage(), '#dq').length, 1);
        // Also when it is emptied, until the focus leaves it.
        document.activeElement = {id: 'rq'}; assert.equal(inside(rulesCard(), '#rq').length, 1); st.dq = ''; assert.equal(inside(devicesPage(), '#dq').length, 0);
        document.activeElement = {id: 'dq'}; assert.equal(inside(devicesPage(), '#dq').length, 1); document.activeElement = document.body;
        // The title names the page; the current page clicked again empties its search.
        page('activity'); assert.equal(document.title, 'Activity – S3 AdBlock'); S.blocking = false; page('home'); assert.equal(document.title, 'Paused, S3 AdBlock');
        page('activity'); await flush(); const q = document.querySelector('#sq'); q.value = 'abc'; st.q = 'abc'; page('activity'); assert.equal(document.querySelector('#sq').value, '');
        // Lookups per minute and the way they go out.
        at('home'); BASE = null; await ASK.full(); NOW += 30000; GET['/api/stats'] = () => aStats({dns: {...aStats().dns, queries: 1006}}); await ASK.full();
        assert.equal(RATE, 12); HI = aHist([[0, 100, 3]]); M = days(HI, zoneMs()); assert.match(text(bars()), /Right now 12 a minute/);
        assert.match(text(providerCard()), /Encrypted, via Cloudflare/);
        assert.equal(topCard(), null);
        """)

    def test_testing_the_providers(self):
        self.run_page(r"""
        // Refused is not started: the button stays.
        for (const [answer, on] of [[[200, 'testing every upstream'], true], [[409, 'an upstream test is already running'], false], [[0, ''], false]]) {
          quiet(); at('settings'); GET['/api/stats'] = () => ({...aStats(), upstreamTest: false}); connections(); reply = () => answer; await press(dialog(), 'Test all'); await flush();
          assert.equal(!!S.upstreamTest, on, answer[0] + ''); assert.equal(!!button(dialog(), 'Testing…'), on, answer[0] + ''); dialog().close();
        }
        """)

    def test_messages_stay_in_places_that_never_move(self):
        self.run_page(r"""
        const fixed = document.querySelector('#toast'); toast('one'); assert.equal(text(fixed), 'one');
        const d = sheet('T', 'x', () => null); toast('two'); assert.equal(fixed.parentElement, document.body);
        assert.match(text(d), /two/); assert.equal(text(fixed), ''); d.close(); assert.equal(text(fixed), 'two');
        """)

    def test_a_lookup_opened_beside_the_list_gets_the_focus(self):
        self.run_page(r"""
        innerWidth = 1280; at('activity'); GET['/api/why'] = () => ({by: 'none', outcome: 'forwarded'});
        LG.rows = [{seq: 1, name: 'a.example', client: '1.2.3.4', outcome: 'forwarded', at: NOW, ms: 1}]; Object.assign(LG, {key: logKey(), reset: 1}); draw();
        const g = shown()[0]; openRow(g.id, g); assert.equal(document.activeElement.nodeName, 'H2'); assert.equal(text(document.activeElement), 'a.example');
        """)


if __name__ == "__main__":
    unittest.main()
