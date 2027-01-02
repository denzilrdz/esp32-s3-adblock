"""What the script of the dashboard (src/web/page/*.js) does, run in Node without a browser:
asking and polling, texts, time and days, the rules' notices, changes that aren't saved yet.
How it is built, served and kept from running foreign code: test_web_pages.py.
"""

import hashlib
import json
import os
import re
import shutil
import subprocess
import unittest

from web_page import PAGE

# A document that holds just enough to build elements and look at them.
FAKE_DOM = r"""
const assert = require('node:assert/strict');
class El {
  constructor(tag) { Object.assign(this, {tag, kids: [], at: {}, dataset: {}, style: {}}) }
  append(...k) { this.kids.push(...k) }
  setAttribute(k, v) { this.at[k] = String(v) }
  addEventListener() {}
  get textContent() { return this.kids.map(k => typeof k === 'object' ? k.textContent : String(k)).join('') }
}
let onVisibility;
const document = {hidden: false, createElement: t => new El(t), createElementNS: (_, t) => new El(t),
  createTextNode: String, addEventListener: (_, fn) => onVisibility = fn, querySelector: () => null,
  querySelectorAll: () => []};
const all = (e, tag) => [e].flat(9).filter(x => x instanceof El)
  .flatMap(x => [...(x.tag === tag ? [x] : []), ...all(x.kids, tag)]);
const text = e => [e].flat(9).filter(x => x != null && x !== false)
  .map(x => x instanceof El ? x.textContent : String(x)).join('');
const shown = [], toast = (t, undo, bad) => shown.push([text(t), !!bad]);
let draws = 0, out = '';
const watchList = () => {};
const draw = () => draws++, signedOut = () => { out = 'out'; st.ph = 'login' };
"""


def source(name: str) -> str:
    return (PAGE / name).read_text(encoding="utf-8")


def part(name: str, start: str, end: str) -> str:
    text = source(name)
    a = text.index(start)
    return text[a : text.index(end, a + 1)]


UI = part("ui.js", "const NS", "// ---- icons") + "const ic = (k) => s('svg');"
# How often the requests of the help page are asked for is in help.js.
DATA = source("data.js") + "\n" + source("help.js")


@unittest.skipUnless(shutil.which("node"), "node not installed")
class DashboardScriptTest(unittest.TestCase):
    def run_js(self, *code: str, tz: str = "UTC") -> None:
        body = "\n".join(code)
        js = FAKE_DOM + body
        r = subprocess.run(
            ["node", "-e", js],
            capture_output=True,
            text=True,
            timeout=120,  # only against a hang: a busy computer is slow
            env={"TZ": tz, "LANG": "en_US.UTF-8", "PATH": os.environ.get("PATH", "")},
        )
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])

    def test_hostile_names_stay_text(self):
        self.run_js(
            UI,
            r"""
        const X = ['<img src=x onerror=alert(1)>', '"\'><script>a()</script>', '\u202Egpj.exe', '&lt;b&gt;'];
        for (const x of X) {
          const e = h('li', {class: 'l', title: x, 'data-id': x}, x, B(x), [[x, null, false]]);
          assert.equal(e.kids.length, 3);
          assert.equal(e.textContent, x + x + x);
          assert.equal(e.at.title, x);
          assert.equal(all(e, 'script').length + all(e, 'img').length, 0);
        }
        """,
        )
        # Handlers are functions given by name, addresses are the page's own, fixed or checked.
        for f in PAGE.glob("*.js"):
            code = f.read_text(encoding="utf-8")
            for href in re.findall(r"\bhref: ([^,}\n]*[^,}\s])", code):
                self.assertRegex(
                    href,
                    r'^("#" \+ [kv]|"https://[^"]+"|S\.updateUrl \+ "lists-license\.txt"|u\.release|RB\.to|"http://" \+ pair\(\)\.address \+ "/"|URL\.createObjectURL\(.*)$',
                )
            self.assertNotRegex(code, r"""["']on\w+["']""")
        # The two that come from a reply.
        self.assertIn(
            r'release: /^https:\/\//.test(j.release) ? j.release : ""',
            source("entry.js"),
        )
        self.assertIn(r"/http:\/\/[a-z0-9.-]+[a-z0-9]/i.exec(text)", source("parts.js"))

    POLL = r"""
    let tick, delay, now = 1e6, calls = [], open = 0, most = 0, up = 100, rule = 'old.example', fail = 0;
    Date.now = () => now;
    globalThis.setTimeout = (fn, ms) => { tick = fn; delay = ms; return 1 };
    globalThis.clearTimeout = () => { tick = null };
    const location = {}, window = globalThis, joining = () => false;
    globalThis.scrollY = 0;
    const flush = () => new Promise(r => setImmediate(r));
    globalThis.fetch = async path => {
      calls.push(path); open++; most = Math.max(most, open);
      await flush(); open--;
      if (fail === -1) throw new TypeError('Failed to fetch');
      const j = path.startsWith('/api/stats') ? {version: '1', hostname: 'h', uptimeSec: up, rulesState: {},
        clients: [], blocklist: {}} : path.startsWith('/api/log') ? {records: [], reset: 1, newest: 0}
        : path === '/api/history' ? {now: 1, hours: [], today: {}} : {};
      if (path === '/api/stats') Object.assign(j, {rules: {block: [rule]}, restart: {summary: 'boot'},
        updateUrl: 'u', blocklist: {url: 'l', time: '02:00'}});
      return {ok: !fail, status: fail || 200, json: async () => j, text: async () => 'no'};
    };
    const beat = async (ms = 10000) => { calls = []; now += ms; const t = tick; tick = null; await t() };
    """

    def test_polling_is_serial_and_rests_when_hidden(self):
        self.run_js(
            UI,
            self.POLL,
            DATA,
            r"""
        (async () => {
          st.ph = 'in';
          const a = refresh();
          assert.equal(refresh(), a);  // the same round, not a second one
          await a;
          assert.deepEqual([...calls].sort(), ['/api/config', '/api/health', '/api/history',
            '/api/log?outcome=blocked&limit=40', '/api/stats']);
          assert.equal(most, 1);
          assert.equal(delay, 10000);
          // Never more than one request each 10 s, on every page: no more than the old page asked.
          for (const v of ['home', 'activity', 'devices', 'blocking', 'settings']) {
            st.v = v; await fresh();
            let n = 0;
            for (let i = 0; i < 60; i++) { await beat(); assert.ok(calls.length <= 1, v + calls); n += calls.length }
            assert.ok(n <= 60 && n > 15, v + n);
            assert.equal(most, 1);
          }
          // Hidden: the short answer once a minute.
          st.v = 'home'; document.hidden = true; onVisibility();
          assert.equal(delay, 60000);
          for (let i = 0; i < 5; i++) {
            await beat(60000);
            assert.deepEqual(calls, ['/api/stats?view=live']);
            assert.equal(delay, 60000);
          }
          document.hidden = false; onVisibility();
          await running; assert.equal(delay, 10000);
          // No answer: the page says so, asks again every 5 s and goes on from there.
          fail = -1; await beat(60000);
          assert.ok(st.lost); assert.equal(delay, 5000); assert.equal(calls.length, 1);
          // Rarer and rarer, but never so rare that a restart goes unnoticed for long.
          const waits = [];
          for (let i = 0; i < 4; i++) { await beat(delay); assert.equal(calls.length, 1); waits.push(delay) }
          assert.deepEqual(waits, [10000, 20000, 20000, 20000]);
          fail = 0; await beat(delay);
          assert.equal(st.lost, 0); assert.equal(shown.at(-1)[0], 'Connected again');
          // A part that this version doesn't have never looks like a lost connection.
          fail = 503; LAST.hist = 0; await ASK.hist(); assert.equal(HI.none, 503);
          // Nothing is asked during an upload or after the session has ended.
          fail = 0; hold = 1; calls = []; await refresh(); hold = 0;
          assert.deepEqual(calls, []);
          fail = 401; LAST.full = 0; await refresh();
          assert.equal(out, 'out'); assert.equal(tick, null);
          calls = []; await refresh(); assert.deepEqual(calls, []);
        })().catch(e => { console.error(e); process.exit(1) });
        """,
        )

    def test_a_blocker_that_refuses_is_asked_less_and_less(self):
        self.run_js(
            UI,
            self.POLL.replace(
                "return {ok: !fail,",
                "if (path === '/api/stats' && short) return {ok: false, status: 503, text: async () => 'no'};\n"
                "      return {ok: !fail,",
            ),
            "let short = 0;",
            DATA,
            r"""
        (async () => {
          st.ph = 'in'; await refresh(); assert.ok(!st.busy);
          // No memory for the long answer: the short one goes on, and it is not a lost connection.
          short = 1; let full = [], live = 0; const t0 = now;
          LAST.full = 0; calls = []; await refresh();
          assert.deepEqual(calls, ['/api/stats', '/api/stats?view=live']);
          assert.ok(st.busy); assert.ok(!st.lost);
          for (let i = 0; i < 60; i++) {
            await beat(delay);
            assert.ok(calls.length <= 2, calls);
            if (calls.includes('/api/stats')) full.push(now);
            live += calls.filter(c => c === '/api/stats?view=live').length;
          }
          const gaps = full.slice(1).map((t, i) => t - full[i]);
          assert.ok(gaps.every((g, i) => !i || g >= gaps[i - 1]), gaps); assert.equal(gaps.at(-1), 60000);
          assert.ok(live > 15);
          // It has room again.
          short = 0; for (let i = 0; i < 7; i++) await beat(delay);
          assert.equal(st.busy, 0); assert.equal(delay, 10000);
          // Nothing but refusals: one request each time, up to a minute apart.
          fail = 503; LAST.full = LAST.live = 0; await refresh();
          const waits = [];
          for (let i = 0; i < 6; i++) { await beat(delay); waits.push(delay) }
          assert.ok(st.busy); assert.ok(!st.lost); assert.equal(waits.at(-1), 60000);
          assert.ok(waits.every((w, i) => !i || w >= waits[i - 1]), waits);
          // Whoever changes something doesn't wait for that.
          fail = 0; await fresh('full'); assert.equal(st.busy, 0);
        })().catch(e => { console.error(e); process.exit(1) });
        """,
        )

    def test_a_page_of_another_version_is_fetched_again(self):
        self.run_js(
            UI,
            self.POLL,
            DATA,
            r"""
        let loads = 0, unsaved = false; location.reload = () => loads++;
        const dirty = () => unsaved;
        fits('1.0.0'); fits('1.0.0'); assert.equal(loads, 0);
        // What is typed is not thrown away: the page says it and waits.
        unsaved = true; fits('1.1.0'); assert.equal(loads, 0); assert.equal(st.old, 1);
        unsaved = false; fits('1.1.0'); assert.equal(loads, 1);
        """,
        )
        entry = source("entry.js")
        back = entry[entry.index("async function waitBack()") :]
        back = back[: back.index("\n}\n")]
        self.assertIn("if (RB.ver != null && !dirty()) {", back)
        self.assertIn("location.reload()", back)

    def test_logging_out_is_only_said_when_it_happened(self):
        self.run_js(
            UI,
            self.POLL,
            DATA,
            """let answer, ended = [], loads = 0, ED = {}; location.reload = () => loads++;
               const kept = {}, tabKeep = (k, v) => { kept[k] = v };""",
            part("settings.js", "async function logOut()", "const accessCard")
            .replace("post(", "answer1(")
            .replace("signedOut(", "ended.push("),
            r"""
        const answer1 = async p => { assert.equal(p, '/api/logout'); return answer };
        (async () => {
          for (const [status, words] of [[0, ''], [403, 'cross-site request refused'], [500, 'x'], [503, '']]) {
            ED = {tz: 1}; shown.length = 0; answer = {status, ok: false, text: words};
            await logOut();
            assert.deepEqual([ended, loads], [[], 0]);
            assert.ok(ED.tz);
            assert.match(shown[0][0], /still logged in/); assert.equal(shown[0][1], true);  // stays
          }
          for (const status of [200, 401]) {
            ended = []; loads = 0; shown.length = 0; answer = {status, ok: status === 200, text: ''};
            await logOut();
            assert.deepEqual([ended, loads, kept.why, ED, shown], [['left'], 1, 'left', {}, []]);
          }
        })();
        """,
        )

    def test_nothing_of_the_session_stays_after_it(self):
        self.run_js(
            UI,
            self.POLL,
            DATA.replace("function signedOut", "function x"),
            """let WY = {id: 1}, ED = {tz: 'x'}; const known = () => {};
               const box = {gone: 0, replaceChildren() { this.gone++ }};
               document.querySelector = () => box; document.querySelectorAll = q => q === '.toast' ? [box] : [];""",
            part("entry.js", "function forget()", "function signedOut(")
            + part("entry.js", "function signedOut(", "async function login(").replace(
                "function signedOut(", "function leave("
            ),
            r"""
        (async () => {
          const full = () => { S = {rules: {}}; HI = HL = CF = JB = {}; WY = {}; LG.rows = [{name: 'secret.example'}];
            Object.assign(st, {q: 'secret', dev: '192.168.1.2', dq: 'x', rq: 'y', dopen: 'z', open: 'o'}) };
          const none = () => { assert.deepEqual([S, HI, HL, CF, JB, WY], [null, null, null, null, null, null]);
            assert.deepEqual(LG.rows, []);
            for (const k of ['q', 'dev', 'dq', 'rq', 'dopen', 'open']) assert.equal(st[k], '', k) };
          full(); st.ph = 'in'; let done; running = new Promise(r => done = r);
          leave(); none();
          assert.equal(box.gone, 1); assert.equal(ED.tz, 'x');  // typed settings are kept
          // An answer that was on its way comes in too late.
          full(); done(); await flush(); none();
        })().catch(e => { console.error(e); process.exit(1) });
        """,
        )

    def test_update_file_is_checked(self):
        blobs = [b"", b"abc", b"a" * 55, b"b" * 56, b"c" * 64, bytes(range(256)) * 41]
        code = "const sums = %s;" % json.dumps(
            [[list(b), hashlib.sha256(b).hexdigest()] for b in blobs]
        )
        self.run_js(
            UI,
            self.POLL,
            DATA,
            "let U, UP, why, sent; const sending = o => { U = o }, refused = t => { why = t };",
            "const sendUpdate = async (f, v) => { sent = [f.size, v] };".replace(
                "B = t => t", ""
            ),
            part("entry.js", "const sha256 =", "async function fetchUpdate("),
            part("entry.js", "async function fetchUpdate(", "// The one line about"),
            code,
            r"""
        for (const [bytes, sum] of sums) assert.equal(sha256(Uint8Array.from(bytes)), sum, bytes.length);
        (async () => {
          const file = Uint8Array.from(sums[5][0]);
          const go = async (body, size = file.length) => {
            let i = 0, stopped = 0;
            why = sent = null; S = {updateUrl: 'https://u.example/'};
            UP = {version: '1.2.3', firmware: 'f.bin', size, sha256: sums[5][1]};
            globalThis.fetch = async () => ({ok: true, body: {getReader: () => ({
              read: async () => i < body.length ? {value: body[i++]} : {done: true}, cancel: async () => { stopped = i }})}});
            await fetchUpdate(); return stopped;
          };
          await go([file.slice(0, 5000), file.slice(5000)]);
          assert.equal(why, null); assert.deepEqual(sent, [file.length, {ver: '1.2.3', dl: 1}]);
          const other = file.slice(); other[77] ^= 1;
          await go([other]); assert.equal(sent, null); assert.match(why, /isn’t the published one/);
          await go([file.slice(1)]); assert.equal(sent, null); assert.ok(why);
          // More than announced: it isn't collected to the end.
          assert.equal(await go([file, file, file, file]), 2); assert.equal(sent, null); assert.ok(why);
        })().catch(e => { console.error(e); process.exit(1) });
        """,
        )
        # Without a sum, or with a size no board has room for, there is nothing to install.
        check = source("entry.js")
        check = check[check.index("async function checkUpdate()") :]
        self.assertIn("/^[0-9a-f]{64}$/.test(j.sha256)", check)
        self.assertIn("j.size <= 0x400000", check)

    def test_loader_gives_up_after_two_rounds(self):
        load = source("load.js").replace("{{app}}", "/a-1.js").replace("{{sum}}", "x")
        self.run_js(
            r"""
        const made = [], waits = [], tab = {}; let loads = 0, broken = false;
        document.createElement = t => { const e = new El(t); e.remove = () => {}; made.push(e); return e };
        document.body = {append() {}};
        const holder = new El('p'); holder.replaceChildren = (...k) => { holder.kids = k };
        document.querySelector = () => holder;
        Object.defineProperty(globalThis, 'sessionStorage', {get() { if (broken) throw Error('off'); return tab }});
        globalThis.setTimeout = (fn, ms, ...a) => { waits.push(ms); fn(...a) };
        const location = {reload: () => loads++};
        """,
            "const visit = () => {" + load + "};",
            r"""
        // Every try fails.
        const scripts = () => made.filter(e => e.tag === 'script');
        const all1 = () => { made.length = waits.length = loads = 0; let t = 70; Date.now = () => t++; holder.kids = [];
          visit(); for (let i = 0; i < scripts().length; i++) scripts()[i].onerror(); };
        all1();
        // An address that nobody can have put into the browser's cache before.
        assert.deepEqual(scripts().map(e => e.src), ['/a-1.js', '/a-1.js?70', '/a-1.js?71', '/a-1.js?72']);
        assert.ok(scripts().every(e => e.integrity === 'sha256-x'));
        assert.ok(waits.every((w, i) => !i || w > waits[i - 1]), waits);
        assert.equal(loads, 1);
        all1(); assert.equal(loads, 1);
        all1(); assert.equal(loads, 0);  // then it waits for the user
        const b = made.find(e => e.tag === 'button'); assert.ok(b && holder.kids.includes(b));
        b.onclick(); assert.equal(loads, 1);
        all1(); assert.equal(loads, 1);  // a new start
        // It worked: the next trouble has all its rounds again.
        made.length = 0; visit(); scripts()[0].onload(); assert.equal(tab.ld, undefined);
        // Without storage it can't count, so it doesn't reload at all.
        broken = true; all1(); assert.equal(loads, 0); assert.ok(made.some(e => e.tag === 'button'));
        """,
        )

    def test_reading_old_lines_is_not_disturbed(self):
        self.run_js(
            UI,
            self.POLL,
            DATA,
            r"""
        st.v = 'activity'; LG.key = logKey();
        assert.equal(wants('activity').log, 20);
        st.open = 'x'; assert.equal(wants('activity').log, 0);
        st.open = ''; globalThis.scrollY = 900; assert.equal(wants('activity').log, 0);
        st.q = 'new'; assert.equal(wants('activity').log, 20);  // a new search is
        assert.equal(wants('settings').log, 0);
        """,
        )

    def test_short_answers_keep_the_details_and_notice_changes(self):
        self.run_js(
            UI,
            self.POLL,
            DATA,
            r"""
        (async () => {
          st.ph = 'in'; await refresh();
          const rules = S.rules;
          await stats('/api/stats?view=live');
          assert.equal(S.rules, rules);
          assert.equal(S.blocklist.url, 'l'); assert.equal(S.blocklist.time, '02:00');
          assert.equal(S.restart.summary, 'boot'); assert.equal(S.updateUrl, 'u');
          assert.ok(LAST.full);
          // It restarted: everything is asked for again.
          up = 2; rule = 'new.example'; calls = [];
          await stats('/api/stats?view=live');
          assert.equal(LAST.full, 0); assert.equal(LAST.conf, 0);
          await refresh();
          assert.ok(calls.includes('/api/stats')); assert.deepEqual(S.rules.block, ['new.example']);
          // After a login nothing old is mixed in.
          S = null; const x = {version: '1'}; assert.equal(merge(S, x), x);
        })().catch(e => { console.error(e); process.exit(1) });
        """,
        )

    def test_a_reply_that_says_not_saved_is_shown_as_an_error(self):
        # A partial import and a redirect that isn't on flash yet are 200 (the page must
        # still refresh), but the user has to notice them.
        self.run_js(
            UI,
            self.POLL,
            DATA.replace("function post(", "function realPost("),
            r"""
        let reply; const post = async () => ({status: reply[0], ok: reply[0] === 200, text: reply[1]});
        let read = 0;
        (async () => {
          for (const [status, t, bad] of [
            [200, 'ok', false],
            [200, 'saved', false],
            [200, 'not saved: storage is full or failing (3 allow rules); imported settings', true],
            [200, 'rewrite added; not saved yet: storage is full or failing', true],
            [200, 'saved, but not applied yet: out of memory, trying again', true],
            [507, 'not saved: storage is full or failing', true],
            [400, 'invalid domain', true],
            [0, '', true],
          ]) {
            reply = [status, t]; shown.length = 0; LAST.full = 5; st.ph = 'x';
            const r = await act('/x', {}, 'Done');
            assert.equal(r.bad, bad, t);
            assert.equal(shown.length, 1); assert.equal(shown[0][1], bad, t);
            if (!bad) assert.equal(shown[0][0], 'Done');
            assert.equal(LAST.full === 0, status === 200 || status === 507, t);
          }
          assert.match(plain('not saved: storage is full'), /^Not saved: storage is full\.$/);
          assert.match(plain(''), /didn’t answer/);
          reply = [401, 'x']; shown.length = 0; await act('/x'); assert.equal(out, 'out');
          assert.equal(shown.length, 0);
        })().catch(e => { console.error(e); process.exit(1) });
        """,
        )

    def test_a_refused_backup_shows_the_reason_and_saves_nothing(self):
        self.run_js(
            UI,
            self.POLL,
            DATA,
            "const work = (_, fn) => fn, save = (n, t) => files.push([n, t]); let files = [];",
            part("settings.js", "const backup = ", "const restore = "),
            r"""
        const answer = (status, t) => globalThis.fetch = async () => ({status, ok: status === 200,
          text: async () => t, headers: new Map([['Content-Disposition', 'a; filename="x-1.json"']])});
        (async () => {
          answer(507, 'not exported: the allow rules could not be loaded completely');
          await backup();
          assert.deepEqual(files, []);
          assert.deepEqual(shown, [['Not exported: the allow rules could not be loaded completely.', true]]);
          answer(200, '{}'); await backup();
          assert.deepEqual(files, [['x-1.json', '{}']]); assert.equal(shown.at(-1)[1], false);
          for (const [header, words] of [['rewrites', 'your redirects'], ['device names', 'the device names'],
            ['rewrites, device names', 'your redirects and the device names'], ['profiles', 'the profiles'],
            ['rewrites, device names, profiles', 'your redirects, the device names, and the profiles']]) {
            globalThis.fetch = async () => ({status: 200, ok: true, text: async () => '{}', headers: new Map([['X-Not-Exported', header]])});
            await backup();
            assert.equal(shown.at(-1)[0], `Backup saved, but without ${words}: not everything could be read.`); assert.equal(shown.at(-1)[1], true);
          }
        })().catch(e => { console.error(e); process.exit(1) });
        """,
        )

    def test_only_what_was_changed_here_is_sent_and_a_login_keeps_it(self):
        # Regressions: a tab opened before a rename posted the old host name with any other
        # setting; and a session that ended during "Save" lost what was typed.
        self.run_js(
            UI,
            self.POLL,
            DATA.replace("function post(", "function realPost("),
            r"""
        let REV = 0, reply = [200, 'saved'], sent, asked = 0, wait = 0;
        const post = async (p, d) => { sent = [p, d]; return {status: reply[0], ok: reply[0] === 200, text: reply[1]} };
        const busy = (b, w, fn) => fn(), fo = () => {}, DOWN = '', restarted = o => wait = o;
        const ask = (t, x, v, fn) => { asked++; return fn() }, addEventListener = () => {}, sm = () => {};
        """,
            part("parts.js", "let ED = {}", "// ---- choosing and sending a file"),
            r"""
        (async () => {
          st.ph = 'in';
          CF = {hostname: 's3adblock', log: 2, tz: 'UTC0', pad: false, ip_mode: 'dhcp', up_pri: 'cloudflare'};
          edit('tz', 'GMT0BST'); edit('log', 3); edit('log', 2);
          assert.deepEqual(ED, {tz: 'GMT0BST'});
          reply = [401, '']; await saveEdits();
          assert.equal(out, 'out'); assert.ok(dirty());  // still there after the login
          CF = {...CF, hostname: 'renamed-elsewhere'}; reply = [507, 'not saved: full'];
          await saveEdits(); assert.ok(dirty()); assert.equal(shown.at(-1)[1], true);
          reply = [200, 'saved']; await saveEdits();
          assert.deepEqual(sent, ['/api/config', {tz: 'GMT0BST'}]);
          assert.ok(!dirty()); assert.equal(CF.tz, 'GMT0BST'); assert.equal(asked, 0); assert.equal(wait, 0);
          edit('pad', true); reply = [200, 'saved; restarting to apply DNS settings']; await saveEdits();
          assert.deepEqual(sent[1], {pad: '1'}); assert.equal(asked, 1); assert.ok(wait && !wait.to);
          went('saved; restarting. Log in at http://192.168.1.50 within 10 minutes to keep the new address');
          assert.deepEqual(wait, {to: 'http://192.168.1.50', ip: true, trial: true});
          assert.equal(went('saved'), false);
          // Your own server needs both parts.
          sent = 0; edit('up_pri', 'custom'); await saveEdits(); assert.equal(sent, 0);
        })().catch(e => { console.error(e); process.exit(1) });
        """,
        )

    def test_rules_that_do_not_apply_are_said(self):
        self.run_js(
            UI,
            self.POLL,
            DATA,
            r"""
        const acts1 = [], sm = (t, fn) => { const b = h('button', {}, t); b.go = fn; return b }, work = (_, fn) => fn;
        const note = (id, bad, i, t, b) => h('div', {}, t, b);
        act = async (p, d) => { acts1.push([p, d || {}]); return {} };
        """.replace("act =", "globalThis.act1 ="),
            part("blocking.js", "function ruleNotes(", "function rulesCard(").replace(
                "act(", "act1("
            ),
            r"""
        const notes = r => { S = {rulesState: r}; return [ruleNotes()].flat(9).filter(Boolean) };
        const press = n => { acts1.length = 0; all(n, 'button').forEach(b => b.go()); return acts1 };
        assert.deepEqual(notes({}), []);
        let [n] = notes({skipped: true});
        assert.match(text(n), /switched off after a failed start.*still stored/);
        assert.deepEqual(press(n), [['/api/rules/load', {}]]);
        [n] = notes({blockIncomplete: true});
        assert.match(text(n), /blocked sites.*completely/); assert.doesNotMatch(text(n), /allowed/);
        assert.deepEqual(press(n), [['/api/rules/load', {}]]);
        [n] = notes({allowIncomplete: true});
        assert.match(text(n), /allowed sites.*completely/); assert.doesNotMatch(text(n), /removes/);
        assert.deepEqual(press(n), [['/api/rules/load', {}]]);
        // Gives up what can't be read: only this button, and it says so before.
        [n] = notes({timedIncomplete: true});
        assert.match(text(n), /removes what still can’t be read/);
        assert.deepEqual(press(n), [['/api/rules/load', {timed: 1}]]);
        const both = notes({blockIncomplete: true, timedIncomplete: true});
        assert.equal(both.length, 2);
        assert.deepEqual(press(both[0]), [['/api/rules/load', {}]]);
        [n] = notes({stale: true}); assert.match(text(n), /last change is saved but doesn’t apply yet: .*out of memory.*keeps trying/);
        // Timed rules only allow: one notice about the allowed sites, with every reason in it.
        for (const [name, words] of [['stale', /doesn’t apply yet/], ['timedIncomplete', /removes what still can’t be read/]]) {
          const one = notes({[name]: true, allowIncomplete: true});
          assert.equal(one.length, 1);
          assert.match(text(one[0]), words); assert.match(text(one[0]), /allowed sites.*completely/);
          assert.equal(notes({[name]: true}).length, 1);
          assert.doesNotMatch(text(notes({[name]: true})), /blocked sites/);
        }
        """,
        )

    def test_redirects_say_how_long_and_when_they_cannot_be_read(self):
        self.run_js(
            UI,
            self.POLL,
            DATA,
            """const card = (c, ...x) => h('section', {}, x), head = t => h('h2', {}, t),
                 say = (...x) => h('p', {}, x), row = (t, x, b) => h('li', {}, t, ' ', x, b),
                 btn = t => h('button', {}, t), sm = btn, rnd = (i, l) => h('button', {}, l),
                 work = (_, fn) => fn, dropRow = work, follows = () => false, copied = () => null, acts = (...x) => h('div', {}, x);""",
            part("blocking.js", "const FOR = [", "// ---- keeping the list up to date"),
            r"""
        S = {_at: 0, rewrites: {max: 64, items: [{d: 'nas.home', t: '192.168.1.20', k: 'ipv4', s: 0, wait: false},
          {d: 'a.home', t: '::1', k: 'ipv6', s: 3600, wait: false}, {d: 'b.home', t: 'c', k: 'alias', s: 0, wait: true}]}};
        const lines = () => all(redirectsCard(), 'li').map(text);
        assert.match(lines()[0], /^nas\.home 192\.168\.1\.20, always/);
        assert.match(lines()[1], /::1, until 1:00.AM/);
        assert.match(lines()[2], /waiting for the clock/);
        assert.deepEqual(FOR[0], [0, 'Always']);
        assert.ok(all(redirectsCard(), 'button').some(b => text(b) === 'Add a redirect'));
        assert.doesNotMatch(text(redirectsCard()), /couldn’t be read/);
        // The blocker refuses changes now, so none are offered.
        S.rewrites.incomplete = true;
        assert.deepEqual(all(redirectsCard(), 'button').map(text), ['Keep what can be read']);
        assert.match(text(redirectsCard()), /couldn’t be read/);
        """,
        )

    def test_a_fault_of_the_page_does_not_look_like_a_lost_blocker(self):
        self.run_js(
            """let S; const st = {ph: 'conn'}, LAST = {};
               let answer = async () => ({}), broken = false;
               let busy1; const pause = max => (busy1 = max, 5000), fits = () => {};
               const get = p => answer(p);
               async function begin() { st.ph = 'in'; if (broken) throw new TypeError('fault'); }
               globalThis.setTimeout = () => 1; globalThis.clearTimeout = () => {};""",
            part("entry.js", "let retry;", "// Logged in: everything"),
            """
        (async () => {
        broken = true;
        await assert.rejects(start(), /fault/);
        assert.equal(st.ph, 'in');
        answer = async () => { throw new TypeError('Failed to fetch'); };
        await start();
        assert.equal(st.ph, 'unre'); assert.ok(!st.busy);
        // It answers, but not with what the page needs.
        answer = async () => { throw Object.assign(new Error(), {status: 503}); };
        await start();
        assert.equal(st.ph, 'unre'); assert.ok(st.busy);
        answer = async () => { throw Object.assign(new Error(), {status: 401}); };
        await start();
        assert.equal(st.ph, 'login');
        assert.equal(draws, 3);
        })();
        """,
        )

    def test_answers_about_rules_and_redirects_are_shown(self):
        self.run_js(
            UI,
            self.POLL,
            DATA.replace("function post(", "function post1(").replace(
                "async function fresh(", "async function fresh1("
            ),
            """const givesUp = () => '', sm = (t, go) => ({go}), work = (_, fn) => fn, note = (...x) => x;
               let answer, asked = [], job;
               const ask = (t, x, v, fn) => { job = fn };
               const post = async (...a) => { asked.push(a); return answer };
               const fresh = async (...k) => { asked.push(k) };""",
            part("blocking.js", "function ruleNotes(", "function rulesCard("),
            part("blocking.js", "const mendRedirects", "function redirectsCard("),
            r"""
        (async () => {
          const reply = (status, text) => { answer = {status, ok: status === 200, text}; shown.length = asked.length = 0 };
          S = {rulesState: {timedIncomplete: true}};
          const again = ruleNotes().flat(9).find(x => x && x.go).go;
          reply(200, 'custom rules loaded'); await again();
          assert.deepEqual(asked, [['/api/rules/load', {timed: 1}], ['full']]);
          assert.deepEqual(shown, [['Loaded again', false]]);
          reply(200, 'custom rules loaded; timed allow rules that could not be read were removed'); await again();
          assert.deepEqual(shown, [['Loaded again. What couldn’t be read is removed.', false]]);
          // A part may apply now: the page has to look again.
          reply(507, "a rule list on flash can't be read completely; what could be read applies"); await again();
          assert.ok(shown.length === 1 && shown[0][1]);
          assert.deepEqual(asked[1], ['full']);

          mendRedirects();
          reply(200, 'started again with the 3 rewrites that could be read; the rest is lost');
          assert.equal(await job(), true);
          assert.equal(asked[0][0], '/api/rewrites/reset');
          assert.deepEqual(shown, [['Started again with the 3 redirects that could be read; the rest is lost.', false]]);
          reply(409, 'not needed: the saved rewrites were read completely');
          assert.equal(await job(), true);  // nothing left to ask
          assert.deepEqual(asked[1], ['full']);
          reply(507, 'not saved: storage is full or failing');
          assert.equal(await job(), false); assert.ok(shown[0][1]);
          reply(0, ''); assert.equal(await job(), false); assert.equal(asked.length, 1);
        })();
        """,
        )

    def test_the_firmwares_texts_use_the_words_of_the_page(self):
        root = PAGE.parents[2]
        code = (root / "lib/core/rules/rewrites.cpp").read_text(encoding="utf-8")
        code = code[code.index("* rewriteStatusMessage(") :]
        code = code[: code.index("\n}\n")]
        dash = (root / "src/web/dashboard.cpp").read_text(encoding="utf-8")
        texts = re.findall(r"return ((?:\s*\"(?:[^\"\\]|\\.)*\")+);", code)
        texts += re.findall(
            r"(?:kTimed\w+ =|sendText\(\d+,)((?:\s*\"(?:[^\"\\]|\\.)*\")+)", dash
        )
        texts = [
            "".join(json.loads(x) for x in re.findall(r'"(?:[^"\\]|\\.)*"', t))
            for t in texts
        ]
        self.assertGreater(len(texts), 60)
        self.assertTrue(
            any('choose "Try again" on the Blocking page' in t for t in texts)
        )
        self.run_js(
            UI,
            self.POLL,
            DATA,
            f'for (const t of {json.dumps(texts)}) assert.doesNotMatch(plain(t), /rewrite|"Try|(Allowlist|Upstream DNS|under Blocklist)/i);',
        )

    def test_the_firmwares_history_answer_fits(self):
        # What test/test_history (test_json) expects from the firmware's own writer.
        self.run_js(
            UI,
            self.POLL,
            DATA,
            r"""
        const T = Date.UTC(2026, 11, 31, 10, 1, 40);
        Date.now = () => T;
        S = {timeSynced: true, now: '2026-12-31 10:01', _at: T, clients: [
          {ip: '192.168.1.20', mac: 'aa:bb:cc:dd:ee:0f', blocked: 9, allowed: 0, banned: false, seen: true}]};
        const answer = (now, hours, today) => ({now, you: '192.168.1.31', hours, days: [], today, _at: T});
        HI = answer(T / 1000, [[T / 1000 - 100, 7, 4, 1, 2, 1, 1, 41]], {since: T / 1000, names: true, devicesOn: true,
          devices: [{ip: '192.168.1.31', mac: '', n: 4, b: 1}, {ip: '192.168.1.20', mac: 'aa:bb:cc:dd:ee:0f', n: 3, b: 3}],
          top: [{d: 'ads.example', n: 3, ip: '192.168.1.20'}]});
        assert.deepEqual(days(HI, zoneMs()).T, {q: 7, b: 4, m: 1, s: 2, tb: 1, tm: 1, ts: 41});
        assert.equal(sinceWords(), 'since ' + clk(T));
        const d = devices();
        assert.ok(d.today);
        assert.deepEqual(d.list.map(x => [x.ip, x.q, x.b]).sort(), [['192.168.1.20', 3, 3], ['192.168.1.31', 4, 1]]);
        // Names only: the counts since the start are all there is.
        HI.today = {since: T / 1000, names: true, devicesOn: false, devices: [], top: [{d: 'ads.example', n: 1, ip: ''}]};
        assert.ok(!devices().today); assert.equal(devices().list[0].q, 9);
        // No clock yet.
        HI = answer(0, [], {since: 0, names: true, devicesOn: true, devices: [], top: []});
        assert.equal(days(HI, 0), null); assert.equal(sinceWords(), 'since the last start');
        """,
        )

    def test_blocklist_card_for_an_uploaded_list(self):
        self.run_js(
            UI,
            self.POLL,
            DATA,
            """const card = (c, ...x) => h('section', {}, x), head = t => h('h2', {}, t), fill = () => null,
                 say = (...x) => h('p', {}, x), big = n => h('div', {}, f(n));""",
            part("home.js", "function listCard(", "\nfunction "),
            r"""
        const show = o => { S = {timeSynced: true, now: '2026-12-30 21:46', blocklist: {entries: 5, url: 'u',
          time: '02:00', lastOk: true, lastAttempt: '2026-12-30 02:04', ...o}}; return text(listCard('')) };
        for (const source of ['url', undefined])
          assert.match(show({source}), /Updated last night at 2:04.AM, next tonight at 2:00.AM/);
        const own = show({source: 'uploaded'});
        assert.match(own, /your own file/); assert.match(own, /Daily updates are off/);
        assert.doesNotMatch(own, /next/);
        assert.match(show({lastOk: false}), /Next try tonight/);
        """,
        )

    def test_days_follow_the_blockers_clock(self):
        code = r"""{
        // 21:30 there on 30 December, two hours ahead of UTC
        const zone = ZONE, T = Date.UTC(2026, 11, 30, 21, 30) - zone, H = 3600;
        Date.now = () => T;
        const now = T / 1000, first = Math.floor((now + zone / 1000) / H) * H - zone / 1000;
        const hours = [...Array(168)].map((_, i) => [first - (167 - i) * H, 10, 2, 3, 5, 0, 0, 0]);
        HI = {now, hours, _at: T};
        S = {timeSynced: true, now: '2026-12-30 21:30', _at: T};
        assert.equal(zoneMs(), zone);
        const M = days(HI, zoneMs());
        assert.equal(M.now.h, 21); assert.equal(M.now.m, 30);
        assert.equal(M.H.length, 7);
        assert.equal(M.H[6].filter(Boolean).length, 22);  // today: 0 to 21
        assert.equal(M.H[5].filter(Boolean).length, 24);
        assert.equal(M.T.b, 44); assert.equal(M.L.length, 24);
        assert.equal(M.L[0][0], 22); assert.equal(M.L[23][0], 21);
        assert.equal(yesterday(M), 43);  // 21 whole hours and half of the next
        HI.hours = hours.slice(-23); assert.equal(yesterday(days(HI, zone)), null);  // too little to compare
        assert.equal(days({now: 0, hours}, zone), null); assert.equal(days(null, zone), null);
        }"""
        for tz, zone in (("UTC", 0), ("Asia/Kolkata", 5.5), ("America/New_York", 2)):
            self.run_js(
                UI,
                self.POLL,
                DATA,
                code.replace("ZONE", str(int(zone * 3600000))),
                tz=tz,
            )

    def test_thirty_days(self):
        code = r"""
        // 21:30 there on 30 December (day 20817).
        const zone = ZONE, T = Date.UTC(2026, 11, 30, 21, 30) - zone;
        Date.now = () => T;
        S = {timeSynced: true, now: '2026-12-30 21:30', _at: T};
        HI = {now: T / 1000, hours: [[T / 1000 - 1800, 7, 4, 1, 2, 0, 0, 0]], _at: T,
          days: [[20786, 1, 1, 24, 24], [20788, 50, 5, 24, 24], [20815, 9, 2, 13, 24], [20816, 0, 0, 23, 23]]};
        const L = month(HI, days(HI, zoneMs()));
        assert.equal(L.length, 30);
        assert.deepEqual([L[0][0], L[29][0]], [20788, 20817]);
        assert.deepEqual([L[0][1].q, L[0][1].b, L[0][1].part], [50, 5, '']);
        assert.equal(L[1][1], null);                      // no data, not zero
        assert.equal(L[27][1].part, '13 of 24 hours');
        assert.deepEqual([L[28][1].q, L[28][1].part], [0, '']);  // 23 hours are a whole day in spring
        assert.deepEqual([L[29][1].q, L[29][1].b], [7, 4]);      // today comes from the hours
        """
        for tz, zone in (("UTC", 0), ("Asia/Kolkata", 5.5), ("America/New_York", -5)):
            self.run_js(
                UI,
                self.POLL,
                DATA,
                code.replace("ZONE", str(int(zone * 3600000))),
                tz=tz,
            )

    def test_pasted_addresses_become_names(self):
        self.run_js(
            UI,
            self.POLL,
            DATA,
            r"""
        for (const [a, b] of [['https://Shop.Example/a?b=c#d', 'shop.example'], ['shop.example.', 'shop.example'],
          ['user@shop.example:8080', 'shop.example'], ['*.shop.example', 'shop.example'], ['a b', ''], ['', ''],
          ['localhost', ''], ['192.168.1.1', ''], ['<b>.x', ''], ['a'.repeat(64) + '.example', ''],
          ['bücher.example', 'xn--bcher-kva.example'], ['_dmarc.shop.example', '_dmarc.shop.example']])
          assert.equal(site(a), b, a);
        assert.ok(newer('1.10.0', '1.9.9')); assert.ok(!newer('1.0.0', '1.0.0')); assert.ok(!newer('0.9.0', '1.0.0'));
        """,
        )

    def test_the_same_lookup_repeated_is_one_line(self):
        self.run_js(
            UI,
            self.POLL,
            DATA,
            r"""
        const r = (name, outcome, at, client = '1.2.3.4') => ({name, outcome, at, client, ms: 1});
        const g = group([r('a', 'blocked', 9e5 + 2), r('a', 'blocked', 9e5 + 1), r('a', 'blocked', 9e5, '1.2.3.5'),
          r('b', 'cached', 9e5), r('b', 'forwarded', 9e5), r('a', 'blocked', 5e5), r('c', 'new-word', 1)]);
        assert.deepEqual(g.map(x => [x.n, x.o, x.x]),
          [['a', 'b', 2], ['a', 'b', 1], ['b', 'm', 2], ['a', 'b', 1], ['c', 'f', 1]]);
        """,
        )

    def test_every_health_code_of_the_firmware_has_words(self):
        root = PAGE.parents[2]
        cpp = (root / "lib/core/diag/health.cpp").read_text(encoding="utf-8")
        body = cpp[cpp.index("healthIssueCode(") :]
        codes = re.findall(r'return "([a-z_]+)"', body[: body.index("\n}\n")])
        self.assertGreater(len(codes), 12)
        self.run_js(
            UI,
            self.POLL,
            DATA,
            f"const codes = {json.dumps([c for c in codes if c != 'blocking_off'])};",
            r"""
        for (const c of codes) assert.ok(ISS[c] && ISS[c][0], c);
        for (const c of codes) {
          S = {rulesState: {}, version: '1', dnsRunning: c !== 'dns_down', storage: c === 'storage_unreadable' ? 'unreadable' : 'ok'}; HL = {issues: [c]};
          assert.deepEqual(issues(), [c]);
        }
        // One cause, one message.
        S.storage = 'unreadable'; HL = {issues: codes.filter(c => /_incomplete$/.test(c))};
        assert.equal(HL.issues.length, 4);
        assert.deepEqual(issues(), ['storage_unreadable']);
        """,
        )


if __name__ == "__main__":
    unittest.main()
