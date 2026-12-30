"""Guards for the web pages (skill web-ui): the dashboard in src/web/page.h, the setup
portal in lib/core/portal and src/web/portal.cpp, and the installer site in installer/.

They check the rules a browser won't flag until it is too late: the flash size budget,
no innerHTML, nothing loaded from other sites (the CSPs forbid it, and the setup portal
has no internet), and that the dashboard script at least parses.
"""

import ast
import base64
import gzip
import hashlib
import json
import os
import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

from web_page import (
    FONT,
    compress,
    dashboard,
    font_name,
    inline_scripts,
    script_sources,
    write_header,
)

ROOT = pathlib.Path(__file__).resolve().parent.parent
PAGE_GZ_BUDGET = 40 * 1024  # bytes of flash: the page is stored and sent gzipped
PAGE_RAW_BUDGET = 160 * 1024  # what the browser parses; stops unbounded growth


def header_bytes(text: str, name: str = "kPageGz") -> bytes:
    """A byte array of the generated page_gz.h."""
    m = re.search(name + r"\[\] PROGMEM = \{(.*?)\};", text, re.S)
    assert m, name + " array not found"
    return bytes(int(v, 16) for v in re.findall(r"0x([0-9a-f]{2})", m.group(1)))


def portal_pages() -> str:
    """All markup of the setup pages, in source order."""
    src = (ROOT / "lib/core/portal/pages.cpp").read_text(encoding="utf-8")
    code = "\n".join(
        line for line in src.splitlines() if not line.lstrip().startswith(("//", "#"))
    )
    return "".join(
        re.sub(r"\\(.)", r"\1", s) for s in re.findall(r'"((?:[^"\\]|\\.)*)"', code)
    )


def external_loads(html: str) -> list:
    """src/href/url() references that would make the browser load another site."""
    refs = re.findall(
        r"""(?:\bsrc\s*=\s*|<link[^>]*href\s*=\s*|url\()\s*["']?(https?:)?//""",
        html,
        re.I,
    )
    return refs


class GzippedPageTest(unittest.TestCase):
    """The firmware serves the page gzipped from a header generated at build time."""

    def build(self, out: pathlib.Path) -> pathlib.Path:
        """Runs the PlatformIO pre-script with a stand-in for SCons' env."""

        class Env:
            paths: list = []

            def subst(self, text):
                return text.replace("$PROJECT_DIR", str(ROOT)).replace(
                    "$BUILD_DIR", str(out)
                )

            def Append(self, CPPPATH):
                self.paths += CPPPATH

        env = Env()
        script = (ROOT / "tools/embed_page.py").read_text(encoding="utf-8")
        exec(
            compile(script, "embed_page.py", "exec"),
            {"Import": lambda name: None, "env": env},
        )
        header = pathlib.Path(env.paths[0]) / "page_gz.h"
        self.assertTrue(header.is_file())
        return header

    def test_generated_bytes_are_the_page_and_reproducible(self):
        with tempfile.TemporaryDirectory() as a, tempfile.TemporaryDirectory() as b:
            first = self.build(pathlib.Path(a)).read_text(encoding="utf-8")
            second = self.build(pathlib.Path(b)).read_text(encoding="utf-8")
        self.assertEqual(first, second)
        data = header_bytes(first)
        self.assertEqual(gzip.decompress(data), dashboard().encode())
        self.assertEqual(data[:4], b"\x1f\x8b\x08\x00")  # no file name (flags 0)
        self.assertEqual(data[4:8], bytes(4))  # mtime 0
        self.assertEqual(data[8], 2)  # level 9

    def test_header_is_rewritten_only_when_the_page_changes(self):
        with tempfile.TemporaryDirectory() as d:
            path = pathlib.Path(d) / "page_gz.h"
            write_header(path, "<p>one</p>", b"font")
            os.utime(path, (1, 1))
            write_header(path, "<p>one</p>", b"font")
            self.assertEqual(path.stat().st_mtime, 1)
            write_header(path, "<p>two</p>", b"font")
            self.assertNotEqual(path.stat().st_mtime, 1)
            data = header_bytes(path.read_text(encoding="utf-8"))
            self.assertEqual(gzip.decompress(data), b"<p>two</p>")

    def test_csp_allows_exactly_the_scripts_of_the_page(self):
        with tempfile.TemporaryDirectory() as d:
            text = self.build(pathlib.Path(d)).read_text(encoding="utf-8")
        sources = re.search(r'kPageScriptSources = "([^"]*)"', text).group(1)
        want = [
            "'sha256-%s'"
            % base64.b64encode(hashlib.sha256(x.encode()).digest()).decode()
            for x in inline_scripts(dashboard())
        ]
        self.assertTrue(want)
        self.assertEqual(sources.split(" "), want)
        self.assertNotEqual(
            script_sources("<script>a</script>"), script_sources("<script>b</script>")
        )
        # A hash is no use for on...= attributes or javascript: links, so none may exist.
        markup = re.sub(r"(?s)<(script|style)>.*?</\1>", "", dashboard())
        self.assertNotRegex(markup, r"(?i)\son\w+\s*=|javascript:")

    def test_font_is_its_own_file_that_browsers_keep(self):
        font = FONT.read_bytes()
        self.assertEqual(font[:4], b"wOF2")
        self.assertLessEqual(len(font), 14 * 1024)
        with tempfile.TemporaryDirectory() as d:
            text = self.build(pathlib.Path(d)).read_text(encoding="utf-8")
        self.assertEqual(header_bytes(text, "kFont"), font)
        name = re.search(r'kFontPath = "/([^"]*)"', text).group(1)
        self.assertEqual(name, font_name(font))
        self.assertNotEqual(name, font_name(font + b"x"))
        cpp = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
        body = cpp[cpp.index("route(kFontPath, HTTP_GET") :]
        body = body[: body.index("\n  });")]
        self.assertIn("if (!guard(Access::kPublic)) return;", body)  # the Host check
        self.assertIn("max-age=31536000, immutable", body)
        self.assertIn(
            "sendBody(reinterpret_cast<const char*>(kFont), sizeof(kFont)", body
        )
        # The licence asks to be kept with the font.
        licence = (FONT.parent / "OFL.txt").read_text(encoding="utf-8")
        self.assertIn("Copyright 2021 The Outfit Project Authors", licence)
        self.assertIn("SIL OPEN FONT LICENSE Version 1.1", licence)

    def test_firmware_serves_only_the_compressed_page(self):
        # Any spelling of the include, from any directory (page_gz.h is the allowed one).
        plain = r'#\s*include\s*[<"](?:[^">]*/)?page\.h[">]'
        self.assertRegex('#include "page.h"', plain)
        self.assertNotRegex('#include "page_gz.h"', plain)
        for ext in ("*.cpp", "*.h"):
            for f in (ROOT / "src").rglob(ext):
                self.assertNotRegex(f.read_text(encoding="utf-8"), plain, f.name)
        cpp = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
        root = cpp[cpp.index('route("/", HTTP_GET') : cpp.index('route("/api/stats"')]
        for needed in (
            'sendHeader("Content-Security-Policy"',
            'sendHeader("X-Frame-Options", "DENY")',
            'sendHeader("Content-Encoding", "gzip")',
            "sendBody(reinterpret_cast<const char*>(kPageGz), sizeof(kPageGz)",
        ):
            self.assertIn(needed, root)
        ini = (ROOT / "platformio.ini").read_text(encoding="utf-8")
        self.assertIn("pre:tools/embed_page.py", ini)


class DashboardPageTest(unittest.TestCase):
    def setUp(self):
        self.html = dashboard()

    def test_fits_budgets(self):
        raw = self.html.encode()
        self.assertLessEqual(len(raw), PAGE_RAW_BUDGET)
        self.assertLessEqual(len(compress(raw)), PAGE_GZ_BUDGET)

    def test_no_innerhtml_or_external_resources(self):
        self.assertNotIn("innerHTML", self.html)
        self.assertNotIn("outerHTML", self.html)
        self.assertNotIn("insertAdjacentHTML", self.html)
        self.assertEqual(external_loads(self.html), [])
        self.assertNotIn("<link", self.html)

    def test_every_change_goes_through_api(self):
        # api() is the only place that POSTs, and it always adds the CSRF header.
        self.assertEqual(self.html.count("method:'POST'"), 1)
        self.assertIn("'X-Requested-With':'adblock'", self.html)

    def test_light_and_dark_tokens(self):
        self.assertIn("prefers-color-scheme:dark", self.html)
        self.assertIn(":root[data-theme=dark]", self.html)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_script_parses(self):
        scripts = inline_scripts(self.html)
        self.assertEqual(len(scripts), 1)
        with tempfile.TemporaryDirectory() as d:
            f = pathlib.Path(d) / "page.js"
            f.write_text(scripts[0], encoding="utf-8")
            r = subprocess.run(
                ["node", "--check", str(f)], capture_output=True, text=True
            )
            self.assertEqual(r.returncode, 0, r.stderr)

    def test_settings_only_endpoint_uses_auth_and_skips_live_snapshots(self):
        src = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
        start = src.index("void Dashboard::handleStatsSettings()")
        end = src.index("// Password-free status", start)
        settings = src[start:end]
        self.assertIn("if (!guard(Access::kRead)) return;", settings)
        self.assertIn('route("/api/stats/settings", HTTP_GET', src)
        self.assertIn("sendWithRules(body);", settings)
        self.assertIn("writeRulesState(", settings)
        self.assertIn("writeBlocklistSettings(", settings)
        self.assertNotIn("ctx_.dns->", settings)
        self.assertNotIn("ctx_.clients->", settings)
        self.assertNotIn("ctx_.rewrites->", settings)

    def test_a_permanent_rewrite_is_told_from_a_waiting_one(self):
        # "s":0 alone is not enough: a restored one that waits for the clock has it too.
        self.assertIn("<option value=0>Always</select>", self.html)
        self.assertIn("r.wait?'waiting for the clock':!r.s?'never':", self.html)
        self.assertIn(
            '<< r.secondsLeft << ",\\"wait\\":" << b(r.pending)',
            (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8"),
        )

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_a_reply_that_says_not_saved_is_shown_as_an_error(self):
        # A partial import and a rewrite that isn't on flash yet are 200 (the page must
        # still refresh), but the user has to notice them.
        api = self.html[
            self.html.index("async function api(") : self.html.index("// Login:")
        ]
        js = (
            r"""
        const assert = require('node:assert/strict');
        let reply, shown, refreshed = 0;
        const toast = (t, bad) => shown = [t, !!bad];
        const post = async () => ({status:reply[0],ok:reply[0]===200,statusText:'',text:async()=>reply[1]});
        const load = () => refreshed++, requestFullStats = () => {}, setAuth = () => {};
        """
            + api
            + r"""
        (async () => {
          for (const [status, text, bad] of [
            [200, 'ok', false],
            [200, 'saved', false],
            [200, 'not saved: storage is full or failing (3 allow rules); imported settings', true],
            [200, 'rewrite added; not saved yet: storage is full or failing', true],
            [507, 'not saved: storage is full or failing', true],
            [400, 'invalid domain', true],
          ]) {
            reply = [status, text]; refreshed = 0;
            assert.equal(await api('/x'), status === 200);
            assert.deepEqual(shown, [text, bad]);
            assert.equal(refreshed, status === 200 ? 1 : 0);
          }
        })().catch(e => {console.error(e);process.exit(1)});
        """
        )
        r = subprocess.run(["node", "-e", js], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_a_refused_export_shows_the_reason_and_downloads_nothing(self):
        exp = self.html[
            self.html.index("$('exp').onclick=") : self.html.index("$('imp').onclick=")
        ]
        js = (
            r"""
        const assert = require('node:assert/strict');
        const why = "not exported: the allow rules could not be loaded completely";
        const fields = {exp:{}}, $ = id => fields[id], shown = [];
        const toast = (t, bad) => shown.push([t, !!bad]), setAuth = () => assert.fail('logged out');
        const el = () => assert.fail('download started');
        const fetch = async () => ({status:507,ok:false,statusText:'',text:async()=>why});
        """
            + exp
            + r"""
        fields.exp.onclick().then(() => assert.deepEqual(shown, [['export failed: ' + why, true]]))
          .catch(e => {console.error(e);process.exit(1)});
        """
        )
        r = subprocess.run(["node", "-e", js], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_blocklist_save_and_import_clear_edits_before_refresh(self):
        api = self.html[
            self.html.index("async function api(") : self.html.index("// Login:")
        ]
        imp = self.html[
            self.html.index("$('imp').onclick=") : self.html.index("let cfgLoaded=")
        ]
        save = self.html[
            self.html.index("function clearBlocklistEdits(") : self.html.index(
                "$('blNow').onclick"
            )
        ]
        js = (
            r"""
        const assert = require('node:assert/strict');
        const fields = {blUrl: {value:'unsaved',dataset:{dirty:1}}, blTime:{dataset:{dirty:1}},
                        imFile:{files:[{name:'backup.json'}],value:'backup.json'}, imp:{}, blSave:{}};
        const $ = id => fields[id];
        const tpGet = () => '02:00', confirm = () => true;
        class FormData {append(){}}
        let cfgLoaded = true, success = false, loads = 0, requests = 0;
        const toast = () => {}, requestFullStats = () => requests++;
        const post = async () => ({status:success?200:400,ok:success,text:async()=>''});
        function load(){
          assert.equal(fields.blUrl.dataset.dirty,undefined);
          assert.equal(fields.blTime.dataset.dirty,undefined);
          loads++;
        }
        """
            + api
            + imp
            + save
            + r"""
        (async()=>{
          await fields.blSave.onclick();
          assert.equal(fields.blUrl.dataset.dirty,1);
          assert.equal(loads,0);
          success=true;
          await fields.blSave.onclick();
          assert.equal(loads,1);
          fields.blUrl.dataset.dirty=fields.blTime.dataset.dirty=1;
          await fields.imp.onclick();
          assert.equal(cfgLoaded,false);
          assert.equal(fields.imFile.value,'');
          assert.equal(requests,2);
          assert.equal(loads,2);
        })().catch(e=>{console.error(e);process.exitCode=1});
        """
        )
        r = subprocess.run(["node", "-e", js], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_unsaved_settings_survive_session_expiry_and_login(self):
        # Exercise the actual save, 401, login and reload handlers together.
        auth = self.html[
            self.html.index("async function api(") : self.html.index(
                "$('logout').onclick"
            )
        ]
        config = self.html[
            self.html.index("let cfgLoaded=") : self.html.index(
                "// One outstanding refresh"
            )
        ]
        stats = self.html[
            self.html.index("let fullRequested=") : self.html.index(
                "let renderedRules="
            )
        ]
        submit = re.search(r"^\$\('cfg'\)\.onsubmit=.*$", self.html, re.M).group(0)
        js = (
            r"""
        const assert = require('node:assert/strict');
        const host = {name:'hostname',type:'text',value:''};
        const tz = {name:'tz',type:'text',value:''};
        const rb = {name:'rb_time',type:'hidden',value:''};
        const enabled = {name:'pad',type:'checkbox',checked:false};
        const ip = Object.fromEntries(['ip_mode','ip_addr','ip_mask','ip_gw'].map(
            name=>[name,{name,type:'text',value:''}]));
        const elements = [host,tz,rb,enabled,...Object.values(ip)];
        Object.assign(elements,{hostname:host,tz,rb_time:rb,pad:enabled},ip);
        const location = {}, setTimeout = fn => fn();
        const fields = {cfg:{elements}, loginErr:{}, ipf:{}, offline:{},
                        loginForm:{user:{value:'admin',focus(){}},
                                   pass:{value:'password',select(){}},
                                   querySelector:()=>({})}};
        const $ = id => fields[id], document = {hidden:false,body:{dataset:{auth:'in'}}};
        let expired = false, configReads = 0, posted, picker = '';
        const toast = () => {}, record = () => {}, render = () => {};
        const checkUpdate = () => {}, syncTz = () => {}, syncRb = () => {};
        const setVal = (i,v) => {i.value=v};
        const tpSet = (_,v) => {picker=v}, tpGet = () => picker;
        let answer = '';
        const response = status => ({status,ok:status===200,text:async()=>answer});
        async function post(path,data){
            if(path==='/api/login'){expired=false;return response(200)}
            assert.equal(path,'/api/config');
            posted=data;
            return response(expired?401:200);
        }
        async function fetchStats(path){
            if(path==='/api/config'){
                configReads++;
                return {hostname:'s3adblock',tz:'UTC0',rb_time:'04:00',pad:false,
                        ip_mode:'dhcp',ip_addr:'192.168.1.23',ip_mask:'255.255.255.0',
                        ip_gw:'192.168.1.1'};
            }
            return {hostname:'s3adblock',rules:{},blocklist:{},uptimeSec:120};
        }
        function load(){return loadStats()}
        """
            + auth
            + config
            + stats
            + "\n"
            + submit
            + r"""
        (async()=>{
            await load();
            assert.equal(configReads,1);
            assert.equal(host.value,'s3adblock');
            assert.equal(picker,'04:00');
            host.value='adblock-02';tz.value='GMT0BST';enabled.checked=true;picker='05:15';
            expired=true;
            const event={preventDefault(){}};
            await fields.cfg.onsubmit(event);
            assert.equal(document.body.dataset.auth,'out');
            await fields.loginForm.onsubmit({...event,target:fields.loginForm});
            assert.equal(document.body.dataset.auth,'in');
            assert.equal(configReads,1);
            assert.equal(host.value,'adblock-02');
            assert.equal(tz.value,'GMT0BST');
            assert.equal(enabled.checked,true);
            assert.equal(picker,'05:15');
            await fields.cfg.onsubmit(event);
            assert.deepEqual(posted,{hostname:'adblock-02',tz:'GMT0BST',
                                     rb_time:'05:15',pad:'1'});
            // The address is sent only when edited here: a tab left open across a
            // return to DHCP must not switch static back on.
            assert.equal(ip.ip_addr.value,'192.168.1.23');  // the lease, to start from
            assert.equal(ip.ip_addr.disabled,true);
            assert.equal(location.href,undefined);
            ip.ip_mode.value='static';fields.ipf.oninput();
            assert.equal(ip.ip_addr.disabled,false);
            ip.ip_addr.value='192.168.1.50';
            answer='saved';  // nothing changed on the board (or the demo): stay here
            await fields.cfg.onsubmit(event);
            assert.equal(location.href,undefined);
            fields.ipf.oninput();
            answer='saved; restarting. Log in at http://192.168.1.50 within 10 minutes to keep';
            await fields.cfg.onsubmit(event);
            assert.equal(posted.ip_mode,'static');
            assert.equal(posted.ip_addr,'192.168.1.50');
            assert.equal(location.href,'http://192.168.1.50');
            await fields.cfg.onsubmit(event);
            assert.equal('ip_mode' in posted,false);
        })().catch(e=>{console.error(e);process.exitCode=1});
        """
        )
        r = subprocess.run(["node", "-e", js], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_dashboard_polling_is_serial_and_visibility_aware(self):
        start = self.html.index("let pollTimer=")
        end = self.html.index("async function fetchStats", start)
        js = (
            r"""
        const assert = require('node:assert/strict');
        let timer, delay, onVisibility, calls = 0, finish;
        const document = {hidden: false, body: {dataset: {auth: 'in'}},
            addEventListener: (_, fn) => onVisibility = fn};
        const setTimeout = (fn, ms) => {timer = fn; delay = ms; return 1};
        const clearTimeout = () => {timer = null;};
        let last = {upstreamTest: false}, fullRequests = 0;
        const requestFullStats = () => {fullRequests++};
        const loadStats = () => {calls++; return new Promise(r => finish = r)};
        """
            + self.html[start:end]
            + r"""
        (async () => {
            const first = load();
            assert.equal(calls, 1);
            assert.equal(load(), first);
            assert.equal(calls, 1);
            finish();
            await Promise.resolve();
            assert.equal(calls, 2);
            finish();
            await first;
            assert.equal(delay, 10000);
            document.hidden = true;
            onVisibility();
            assert.equal(delay, 60000);
            last.upstreamTest = true;
            timer();
            assert.equal(calls, 3);
            finish();
            await refresh;
            assert.equal(delay, 60000);
            document.hidden = false;
            onVisibility();
            assert.equal(calls, 4);
            assert.equal(fullRequests, 1);
            last.upstreamTest = true;
            finish();
            await refresh;
            assert.equal(delay, 1000);
            document.body.dataset.auth = 'out';
            timer();
            finish();
            await refresh;
            assert.equal(timer, null);
        })().catch(e => {console.error(e); process.exitCode = 1});
        """
        )
        r = subprocess.run(["node", "-e", js], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_rules_that_do_not_apply_are_never_shown_as_none(self):
        note = self.html[
            self.html.index("function rulesNote(") : self.html.index(
                "let renderedRules="
            )
        ]
        self.assertIn(":note.length?[]:[el('span','No rules yet','hint')]", self.html)
        js = (
            r"""
        const assert = require('node:assert/strict');
        const calls = [], sent = [], api = (p, b) => {calls.push(p); sent.push(b)};
        const el = (tag, text, cls) => ({tag, text, cls, style: {}, kids: [],
            append(...k) {this.kids.push(...k)}});
        """
            + note
            + r"""
        for (const list of ['block', 'allow']) {
            assert.deepEqual(rulesNote({}, list), []);
            const [off] = rulesNote({skipped: true}, list);
            assert.match(off.kids[0].text, /switched off after a failed start.*still stored/);
            off.kids[1].onclick();
        }
        assert.deepEqual(calls, ['/api/rules/load', '/api/rules/load']);
        // Only the card that warns about it lets go of timed rules.
        const both = {allowIncomplete: true, blockIncomplete: true, timedIncomplete: true};
        for (const list of ['block', 'allow']) rulesNote(both, list)[0].kids[1].onclick();
        assert.deepEqual(sent, [{}, {}, {}, {timed: 1}]);
        assert.equal(rulesNote({allowIncomplete: true}, 'block').length, 0);
        assert.match(rulesNote({allowIncomplete: true}, 'allow')[0].kids[0].text, /completely/);
        const timed = {stale: /can't start yet: out of memory/, timedIncomplete: /removes what still can't be read/};
        for (const [name, text] of Object.entries(timed)) {
            assert.equal(rulesNote({[name]: true}, 'block').length, 0);
            assert.match(rulesNote({[name]: true}, 'allow')[0].kids[0].text, text);
            const both = rulesNote({[name]: true, allowIncomplete: true}, 'allow')[0].kids[0].text;
            assert.match(both, text);
            assert.match(both, /This list could not be read completely/);
        }
        """
        )
        r = subprocess.run(["node", "-e", js], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_live_stats_refresh_preserves_settings_and_detects_reboot(self):
        start = self.html.index("let fullRequested=")
        end = self.html.index("async function loadStats", start)
        js = (
            r"""
        const assert = require('node:assert/strict');
        let last = null, now = 100000, uptime = 120, calls = [], rule = 'old.example';
        Date.now = () => now;
        const document = {hidden:false};
        async function fetchStats(path) {
            calls.push(path);
            const s = {hostname: 's3adblock', version: '0.9.0', uptimeSec: uptime,
                       blocklist: {entries: uptime}, clients: [{allowed: uptime}],
                       rewrites: {items: [{s: uptime}]}};
            if (!path.includes('view=live')) {
                s.rules = {block: [rule], allow: []};
                s.blocklist.url = 'https://example.org/list';
                s.blocklist.time = '02:00';
                s.updateUrl = 'https://example.org/update';
                s.restart = {summary: 'boot'};
            }
            return s;
        }
        """
            + self.html[start:end]
            + r"""
        (async () => {
            const full = '/api/stats', live = full + '?view=live';
            last = await readStats();
            assert.deepEqual(calls, [full]);
            const rules = last.rules;
            now += 10000; uptime++;
            last = await readStats();
            assert.deepEqual(calls, [full, live]);
            assert.equal(last.rules, rules);
            assert.equal(last.blocklist.url, 'https://example.org/list');
            assert.equal(last.blocklist.time, '02:00');
            assert.equal(last.restart.summary, 'boot');
            assert.equal(last.clients[0].allowed, uptime);
            assert.equal(last.rewrites.items[0].s, uptime);
            rule = 'new.example';
            requestFullStats();
            last = await readStats();
            assert.equal(calls.at(-1), full);
            assert.deepEqual(last.rules.block, [rule]);
            document.hidden = true;
            now += 60000; uptime += 60;
            last = await readStats();
            assert.equal(calls.at(-1), live);
            now += 60000; uptime += 60;
            last = await readStats();
            assert.equal(calls.at(-1), live);
            document.hidden = false;
            last = await readStats();
            assert.equal(calls.at(-1), full);
            now += 10000; uptime = 2;
            last = await readStats();
            assert.deepEqual(calls.slice(-2), [live, full]);
            assert.equal(last.uptimeSec, 2);
            // Authentication loss/first load never uses stale cached details.
            last = null;
            last = await readStats();
            assert.equal(calls.at(-1), full);
        })().catch(e => {console.error(e); process.exitCode = 1});
        """
        )
        r = subprocess.run(["node", "-e", js], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_blocklist_card_for_an_uploaded_list(self):
        fn = re.search(
            r"^function blocklistInfo\(.*?^(?=\S)", self.html, re.M | re.S
        ).group(0)
        js = (
            r"""
        const fmt = String;
        const el = (tag, text, cls) => ({tag, text, cls, kids: [],
            append(...k) {this.kids.push(...k)}});
        const words = n => typeof n === 'string' ? [n]
            : [...(n.text ? [n.text] : []), ...n.kids.flatMap(words)];
        """
            + fn
            + r"""
        const bl = {entries: 5, inMemory: true, built: 'b', time: '02:00', lastOk: true,
                    lastAttempt: 'l', lastResult: 'updated'};
        const show = source => blocklistInfo({...bl, source}).flatMap(words).join('|');
        console.log(JSON.stringify([show('url'), show('uploaded'), show(undefined)]));
        """
        )
        r = subprocess.run(["node", "-e", js], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        url, uploaded, old = json.loads(r.stdout)
        self.assertIn("Next update|daily at 02:00", url)
        self.assertNotIn("Uploaded list", url)
        self.assertEqual(old, url)
        self.assertNotIn("Next update", uploaded)
        self.assertIn("Uploaded list: daily updates are off", uploaded)
        self.assertIn("Update now", uploaded)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_time_ticks_are_round_and_distinct(self):
        # Regression: a 4 s span used to print the same second twice on the x-axis.
        fn = re.search(r"^function timeTicks\(.*$", self.html, re.M).group(0)
        js = fn + r"""
        const out = [];
        for (const [span, max] of [[4e3, 5], [37e3, 6], [9e5, 5], [18e5, 6]]) {
          const t0 = Date.UTC(2026, 9, 18, 15, 43, 56, 321), r = timeTicks(t0, t0 + span, max);
          out.push({ step: r.step, n: r.ticks.length, ok: r.ticks.every(t => t >= t0 && t <= t0 + span && t % r.step === 0) });
        }
        console.log(JSON.stringify(out));"""
        r = subprocess.run(
            ["node", "-e", js],
            capture_output=True,
            text=True,
            env={"TZ": "UTC", "PATH": os.environ.get("PATH", "")},
        )
        self.assertEqual(r.returncode, 0, r.stderr)
        res = json.loads(r.stdout)
        self.assertEqual([x["step"] for x in res], [1000, 10000, 300000, 300000])
        for (span, max_), x in zip([(4e3, 5), (37e3, 6), (9e5, 5), (18e5, 6)], res):
            self.assertTrue(x["ok"], x)
            self.assertLessEqual(x["n"], max_ + 1)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_rates_ignore_samples_taken_a_moment_apart(self):
        # Regression: a login or button press records a sample right after a poll; 30
        # queries in that second showed as an 1,800/min spike in the chart.
        start = self.html.index("function rates(){")
        fn = self.html[
            start : self.html.index("return out}", start) + len("return out}")
        ]
        js = fn + r"""
        let hist = [{t: 0, q: 100, b: 10}, {t: 1000, q: 130, b: 12}];
        const early = rates();
        for (let k = 1; k <= 10; k++) hist.push({t: 1000 + 4000 * k, q: 130 + 4 * k, b: 12 + k});
        hist.push({t: 41500, q: 175, b: 23});  // a button press right after a poll
        console.log(JSON.stringify({early, later: rates()}));"""
        r = subprocess.run(["node", "-e", js], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        res = json.loads(r.stdout)
        self.assertEqual(res["early"], [])
        later = res["later"]
        self.assertTrue(later)
        for p in later:
            self.assertLess(p["a"] + p["b"], 200, p)  # real rate: about 60 per minute
        self.assertEqual(sorted(p["t"] for p in later), [p["t"] for p in later])

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_old_tab_does_not_undo_a_rename(self):
        # Regression: the form is filled once, so a tab opened before a rename posted the
        # old hostname with any other setting and renamed the board back.
        start = self.html.index("let hostSeen=")
        end = self.html.index("return data}", start) + len("return data}")
        submit = re.search(r"^\$\('cfg'\)\.onsubmit=.*$", self.html, re.M).group(0)
        js = (
            r"""
        const host = {name: "hostname", type: "text", value: ""};
        const elements = [host, {name: "log", type: "select-one", value: "3"}];
        elements.hostname = host;
        elements.rb_time = {};
        const form = {elements}, $ = () => form, tpGet = () => "04:00";
        let posted, saveOk = true, ipEdited = false;
        const api = async (path, data) => { posted = data; return saveOk; };
        """
            + self.html[start:end]
            + "\n"
            + submit
            + r"""
        const save = async () => { await form.onsubmit({preventDefault() {}}); return posted; };
        (async () => {
        const out = {};
        syncHost("s3adblock");
        host.value = "s3adblock";
        out.unedited = cfgData();
        syncHost("adblock-02");  // renamed from another device
        out.followed = host.value;
        out.stale = cfgData();
        host.value = " AdBlock-03 ";
        syncHost("adblock-02");  // a poll keeps what the user is typing
        out.edited = cfgData();
        syncHost("adblock-03");  // saved and restarted
        out.saved = cfgData();
        syncHost("adblock-04");
        out.renamedAgain = [host.value, cfgData()];
        host.value = "adblock-05";
        saveOk = false;
        await save();
        out.retry = await save();  // a failed save keeps the edit
        saveOk = true;
        out.sent = await save();
        syncHost("adblock-06");  // renamed elsewhere before this tab saw its own rename
        out.missedOwn = [host.value, await save()];
        console.log(JSON.stringify(out));
        })();"""
        )
        r = subprocess.run(["node", "-e", js], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        res = json.loads(r.stdout)
        self.assertEqual(res["unedited"], {"log": "3"})
        self.assertEqual(res["followed"], "adblock-02")
        self.assertEqual(res["stale"], {"log": "3"})
        self.assertEqual(res["edited"], {"hostname": " AdBlock-03 ", "log": "3"})
        self.assertEqual(res["saved"], {"log": "3"})
        self.assertEqual(res["renamedAgain"], ["adblock-04", {"log": "3"}])
        self.assertEqual(res["retry"], {"hostname": "adblock-05", "log": "3"})
        self.assertEqual(res["sent"], {"hostname": "adblock-05", "log": "3"})
        self.assertEqual(res["missedOwn"], ["adblock-06", {"log": "3"}])
        self.assertIn("if(cfgLoaded)syncHost(s.hostname)", self.html)


class DashboardServerTest(unittest.TestCase):
    """src/web/dashboard.cpp: rules from the 2026-11 audit."""

    src = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")

    def test_stats_expose_the_list_source(self):
        stats = self.src[self.src.index("void Dashboard::handleStats()") :]
        cut = stats.index("void Dashboard::handleStatsSettings()")
        settings = stats[cut : stats.index("// Password-free status")]
        # In the live view too, so that the card follows an upload or a boot switch.
        live = stats[: stats.index("writeBlocklistSettings(")]
        for part in (live, settings):
            self.assertIn(
                '\\"source\\":" << q(update::listSourceName(bl.source))', part
            )
        # The page follows a change of list with these two.
        self.assertIn('\\"downloading\\":" << b(bl.downloading)', live)
        self.assertIn('\\"from\\":" << q(bl.from)', live)

    def test_upload_that_is_not_saved_is_shown_as_a_problem(self):
        # The page shows a reply in red only if its status isn't 2xx.
        self.assertIn('"; not saved, a restart may replace it"', self.src)
        done = self.src[self.src.index("void Dashboard::handleListUploadDone()") :]
        done = done[: done.index("\n}\n")]
        self.assertIn("uploadSaved_ ? 200 : 500", done)

    def test_every_route_bounds_the_request_body(self):
        # WebServer buffers a plain POST body of any size before a handler runs (also
        # for unknown URLs); BoundedRoute refuses that with 413. s.on()/onNotFound()
        # would register a route without the limit.
        self.assertNotRegex(self.src, r"\bs\.on\(|\.onNotFound\(")
        self.assertIn("route(nullptr, HTTP_ANY", self.src)

    def test_upload_done_handlers_check_their_own_request(self):
        for fn in (
            "handleListUploadDone",
            "handleFirmwareUploadDone",
            "handleImportDone",
        ):
            body = self.src[self.src.index(f"void Dashboard::{fn}()") :][:200]
            self.assertIn("uploadDoneAllowed()", body, fn)

    def test_unauthorised_uploads_are_closed_and_never_feed_the_watchdogs(self):
        # Review 2026-11: uploadProgress() ran for every chunk before the auth check, so
        # an upload without a login kept both watchdogs fed while holding the web task.
        for fn in ("handleListUpload", "handleFirmwareUpload", "handleImportUpload"):
            body = self.src[self.src.index(f"void Dashboard::{fn}()") :]
            body = body[: body.index("\n}\n")]
            self.assertIn("rejectUpload(c)", body, fn)
            for m in re.finditer(r"uploadProgress\(\)", body):
                before = body[: m.start()]
                self.assertTrue(
                    "if (uploadAuthorized_)" in before[-40:]
                    or "!uploadAuthorized_" in before,
                    f"{fn}: uploadProgress() reachable without auth",
                )

    def test_storage_is_never_formatted_unasked(self):
        # LittleFS.begin(true) erased the owner's rules after any failed mount.
        code = {
            p: re.sub(r"//.*", "", p.read_text(encoding="utf-8"))
            for p in (ROOT / "src").rglob("*")
            if p.suffix in (".cpp", ".h")
        }
        for p, text in code.items():
            for call in ("LittleFS.begin(", "LittleFS.format("):
                self.assertEqual(
                    call in text, p.name == "littlefs_partition.h", f"{p.name}: {call}"
                )
        self.assertIn(
            "LittleFS.begin(false)", code[ROOT / "src/platform/littlefs_partition.h"]
        )
        main = code[ROOT / "src/main.cpp"]
        setup = main[main.index("void setup()") :]
        self.assertLess(setup.index("gKv.begin()"), setup.index("openStorage();"))
        self.assertLess(setup.index("openStorage();"), setup.index("->load()"))
        # Without storage nothing may forget where the list on it came from.
        manager = code[ROOT / "src/app/blocklist_manager.cpp"]
        begin = manager[manager.index("void BlocklistManager::begin(") :]
        off = begin[begin.index("if (!storage_) {") :]
        off = off[: off.index("return;")]
        self.assertNotRegex(off, r"source_|origin_|kv_")
        self.assertLess(begin.index("if (!storage_)"), begin.index("origin_.begin()"))
        for fn in ("runDueUpdate()", "beginUpload()"):
            body = manager[manager.index(f"BlocklistManager::{fn} {{") :]
            self.assertIn("!storage_", body[:80], fn)

    def test_the_storage_state_reaches_everything_that_needs_it(self):
        def clean(path):
            return re.sub(r"//.*", "", (ROOT / path).read_text(encoding="utf-8"))

        main = clean("src/main.cpp")
        opening = main[main.index("void openStorage() {") :]
        self.assertIn("gHealth.storage = s.state;", opening[: opening.index("\n}\n")])
        self.assertRegex(
            main,
            r"gBlocklist->begin\([^;]*,\s*gHealth\.storage == diag::StorageState::kOk\);",
        )
        health = self.src[self.src.index("void Dashboard::handleHealth()") :]
        health = health[: health.index("evaluateHealth(")]
        self.assertIn("in.storageOk = h->storage == diag::StorageState::kOk;", health)
        self.assertIn("in.dnsRunning = ctx_.dns->running();", health)
        stats = self.src[self.src.index("void Dashboard::handleStats()") :]
        stats = stats[: stats.index("\n}\n")]
        for field in ("storage", "dnsRunning"):
            # Outside "if (!live)": the page has to see a change.
            self.assertRegex(stats, r'\n  (if \(ctx_\.health\) )?j << ",\\"' + field)
        # Flash that can't be read is not blank: blank is formatted unasked.
        part = clean("src/platform/littlefs_partition.h")
        self.assertRegex(part, r"esp_partition_read\([^;]*\) != ESP_OK\) return false;")
        self.assertRegex(part, r"if \(!p\) return false;")

    def test_without_storage_a_different_list_url_is_refused(self):
        # It asks for a download, which replaces an uploaded list once the storage is back.
        path = ROOT / "src/app/blocklist_manager.cpp"
        manager = re.sub(r"//.*", "", path.read_text(encoding="utf-8"))
        body = manager[manager.index("BlocklistManager::setUrl(") :]
        body = body[: body.index("\n}\n")]
        self.assertRegex(
            body[: body.index("config::saveBlocklistUrl(")],
            r"if \(!storage_ && url_ != config::blocklistUrlInEffect\([^;]*\)\)"
            r"\s*return SetUrl::kNoStorage;",
        )
        form = self.src[self.src.index("void Dashboard::handleBlocklistSettings()") :]
        form = form[: form.index("\n}\n")]
        # Before the time is saved: all of the form or nothing.
        self.assertRegex(
            form[: form.index("setTime(")],
            r"SetUrl::kNoStorage\) \{\s+sendText\(507, kNoStorage\);\s+return;",
        )

    def test_without_storage_refused_changes_say_so(self):
        def body(sig):
            b = self.src[self.src.index(sig) :]
            return b[: b.index("\n}\n")]

        rewrite = body("void Dashboard::handleRewrite(bool add)")
        self.assertRegex(
            rewrite,
            r"if \(st == rules::RewriteStatus::kNotLoaded && !storageOk\(\)\) msg = kNoStorage;",
        )
        for sig, work in (
            ("void Dashboard::handleRewritesReset()", "startAgain()"),
            ("void Dashboard::handleRulesLoad()", "reloadRules("),
        ):
            b = body(sig)
            self.assertRegex(
                b[: b.index(work)],
                r"if \(!storageOk\(\)\) \{\s+sendText\(507, kNoStorage\);\s+return;",
                sig,
            )

    def test_starting_with_empty_storage_needs_a_login(self):
        body = self.src[self.src.index("void Dashboard::handleStorageReset()") :]
        body = body[: body.index("\n}\n")]
        self.assertLess(
            body.index("if (!guard(Access::kAuth)) return;"),
            body.index("allowStorageFormat("),
        )
        self.assertLess(body.index("sendText(409"), body.index("allowStorageFormat("))

    def test_blocklist_upload_locks_updates_out_and_always_lets_go(self):
        # Issue #34: free flash under the update lock before writing. The WebServer ends
        # every started upload with END or ABORTED (also when the client disappears).
        body = self.src[self.src.index("void Dashboard::handleListUpload()") :]
        body = body[: body.index("\n}\n")]
        drop = body[body.index("const auto drop = [&]") :]
        drop = drop[: drop.index("};")]
        self.assertLess(
            drop.index("LittleFS.remove(kUploadTmp)"), drop.index("endUpload();")
        )
        start, rest = body.split("case UPLOAD_FILE_WRITE:")
        self.assertLess(start.index("beginUpload()"), start.index("LittleFS.open("))
        self.assertIn("update in progress", start)
        self.assertIn("drop();", start[start.index("if (!file)") :])
        write, rest = rest.split("case UPLOAD_FILE_END:")
        end, aborted = rest.split("case UPLOAD_FILE_ABORTED:")
        self.assertIn("drop();", write[write.index("not enough flash") - 200 :])
        self.assertIn("drop();", end)
        self.assertIn("drop();", aborted)
        # Validating a large list starts with a fresh software-watchdog window.
        self.assertLess(end.index("uploadProgress();"), end.index("installUpload("))

    def test_uploads_rest_between_flash_writes(self):
        # Board crash, 2026-12: an upload erased flash back to back, which starved core 1
        # until the task watchdog restarted the board (util::WritePacer).
        for fn, write in (
            ("handleListUpload", "file.write("),
            ("handleFirmwareUpload", "Update.write("),
        ):
            body = self.src[self.src.index(f"void Dashboard::{fn}()") :]
            body = body[: body.index("\n}\n")]
            self.assertEqual(body.count(write), 1, fn)
            self.assertIn("pacedWrite([&] { return " + write, body, fn)
        rest = self.src[self.src.index("size_t Dashboard::pacedWrite(") :]
        rest = rest[: rest.index("\n}\n")]
        # Blocks (the web task runs at idle priority), then feeds both watchdogs.
        self.assertLess(rest.index("vTaskDelay("), rest.index("uploadProgress();"))
        manager = (ROOT / "src/app/blocklist_manager.cpp").read_text(encoding="utf-8")
        self.assertIn("updater_.setWritePacing(", manager)

    def test_firmware_upload_checks_the_file_before_writing(self):
        # Update only knows the first byte, which a factory image has too.
        body = self.src[self.src.index("void Dashboard::handleFirmwareUpload()") :]
        body = body[: body.index("\n}\n")]
        write = body[body.index("UPLOAD_FILE_WRITE") :]
        for before in ("if (firmware_.fault()) return;", "firmware_.head.feed("):
            self.assertLess(write.index(before), write.index("Update.write("))
        wrong = self.src[self.src.index("void Dashboard::wrongFirmwareFile()") :]
        self.assertIn("Update.abort();", wrong[: wrong.index("\n}\n")])

    def test_firmware_is_activated_only_after_the_whole_request(self):
        # Update.end(true) makes the image the one that starts next. During the upload a second
        # file, a lost connection or an ended session could still follow.
        code = re.sub(r"//.*", "", self.src)
        self.assertEqual(code.count("Update.end("), 1)
        done = self.src[self.src.index("void Dashboard::handleFirmwareUploadDone()") :]
        done = done[: done.index("\n}\n")]
        end = done.index("Update.end(true)")
        self.assertRegex(
            done[:end],
            r"if \(!uploadDoneAllowed\(\)\) \{\s+dropFirmware\(\);\s+return;\s+\}",
        )
        self.assertIn("firmware_.ready()", done[:end])
        after = done[end:]
        # Then it restarts: no way out in between but a failed end().
        self.assertEqual(after.count("return;"), 1)
        self.assertLess(after.index("return;"), after.index("saveAndRestart("))
        up = self.src[self.src.index("void Dashboard::handleFirmwareUpload()") :]
        up = up[: up.index("\n}\n")]
        start = up[: up.index("UPLOAD_FILE_WRITE")]
        self.assertRegex(
            start, r"if \(!firmware_\.startFile\(\)\) \{\s+Update\.abort\(\);"
        )
        # Without this every upload is refused with "no file received" ...
        end_part = up[
            up.index("== UPLOAD_FILE_END") : up.index("== UPLOAD_FILE_ABORTED")
        ]
        self.assertIn("firmware_.endFile();", end_part)
        # ... and without this every upload after a failed one: its fault would stay.
        self.assertRegex(
            after[: after.index("return;")],
            r"if \(!firmware_\.ready\(\)\) \{[^}]*dropFirmware\(\);\s+sendText\(",
        )
        # Also when the login check refused a later part of the same request.
        self.assertIn("!uploadAuthorized_ && u.status != UPLOAD_FILE_ABORTED", up)
        gone = up[up.index("== UPLOAD_FILE_ABORTED") :]
        self.assertIn("dropFirmware();", gone)
        drop = self.src[self.src.index("void Dashboard::dropFirmware()") :]
        drop = drop[: drop.index("\n}\n")]
        self.assertIn("Update.abort();", drop)
        self.assertIn("firmware_ = update::FirmwareUpload{};", drop)

    def test_every_upload_has_a_total_time_limit(self):
        # WebServer only limits the gap between bytes, and calls the upload function every
        # 1.4 KB, so a trickling client could hold the web task (and the update lock) for hours.
        for fn, clean in (
            ("handleListUpload", "drop();"),
            ("handleFirmwareUpload", "Update.abort();"),
            ("handleImportUpload", "importBuf_.reset();"),
        ):
            body = self.src[self.src.index(f"void Dashboard::{fn}()") :]
            body = body[: body.index("\n}\n")]
            start = body.index("uploadLimit_.start(ctx_.server->client().fd())")
            # Not before the login check, and before anything slow.
            self.assertLess(body.index("rejectUpload(c);"), start, fn)
            for slow in ("beginUpload()", "Update.begin(", "makeLargeBuffer("):
                if slow in body:
                    self.assertLess(start, body.index(slow), fn)
            # Between two pieces, and after the other task has cut the connection.
            write = body[body.index("UPLOAD_FILE_WRITE") :]
            self.assertRegex(
                write,
                r"if \(uploadLimit_\.over\(\)\) \{\s+"
                + re.escape(clean)
                + r"\s+uploadTimedOut\(\);",
                fn,
            )
            aborted = write[write.index("UPLOAD_FILE_ABORTED") :]
            if fn == "handleFirmwareUpload":
                clean = "dropFirmware();"  # which calls Update.abort()
            self.assertLess(aborted.index(clean), aborted.index("uploadTimedOut()"), fn)
            self.assertLess(
                aborted.index("uploadTimedOut()"), aborted.index("uploadLimit_.stop();")
            )
        # Installing a list isn't the client's time, and the clock goes on afterwards.
        self.assertRegex(
            self.src,
            r"uploadLimit_\.pause\(\);\s+const update::UpdateReport r = [^;]*installUpload\([^;]*;"
            r"\s+uploadLimit_\.resume\(\);",
        )
        # Only the reading: the web task owns the socket and closes it.
        cut = self.src[self.src.index("void Dashboard::endSlowUpload()") :]
        self.assertIn("lwip_shutdown(fd, SHUT_RD);", cut[: cut.index("\n}\n")])
        # No descriptor is watched once its socket may be closed.
        for fn, before in (
            ("void Dashboard::rejectUpload(", "client.stop();"),
            ("bool Dashboard::uploadDoneAllowed(", "guard("),
        ):
            body = self.src[self.src.index(fn) :]
            body = body[: body.index("\n}\n")]
            self.assertLess(body.index("uploadLimit_.stop();"), body.index(before), fn)
        main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        supervise = main[main.index("void superviseNetwork(") :]
        self.assertIn(
            "gDashboard->endSlowUpload();", supervise[: supervise.index("\n}\n")]
        )

    def test_rule_and_ban_changes_that_are_not_saved_are_errors(self):
        # The page said "ok" for a rule that was gone after a restart.
        self.assertIn('"not saved: storage is full or failing"', self.src)
        body = self.src[self.src.index("void Dashboard::handleRule(bool add)") :]
        body = body[: body.index("\n}\n")]
        self.assertIn("sendText(507, kNotSaved)", body)
        errors = self.src[self.src.index("int deviceError(") :]
        errors = errors[: errors.index("\n}\n")]
        self.assertIn("default: text = kNotSaved; return 507;", errors)
        for fn in ("handleBan", "handleDevice", "handleDevicesReset"):
            body = self.src[self.src.index(f"void Dashboard::{fn}()") :]
            body = body[: body.index("\n}\n")]
            self.assertTrue(body.split("{\n")[1].startswith("  if (!guard("), fn)
            self.assertIn("deviceError(st, storageOk(), text)", body, fn)

    def test_bans_are_written_without_the_dns_lock_and_applied_after(self):
        # What DeviceStore does under its lock: test/test_devices.
        src = (ROOT / "src/app/clients.h").read_text(encoding="utf-8")
        for call in ("toggleBan", "setName", "startAgain", "completeBans"):
            body = src[
                src.index(
                    f"DeviceListPtr {call}(" if call == "completeBans" else f" {call}("
                ) :
            ]
            body = body[: body.index("\n  }\n")]
            self.assertIn("LongLockGuard file(fileLock_)", body, call)
        dns = src[src.index("// DNS path") : src.index("// Web")]
        self.assertNotIn("fileLock_", dns)

    def test_the_arp_table_is_read_in_lwips_thread_without_blocking(self):
        src = (ROOT / "src/platform/arp_table.h").read_text(encoding="utf-8")
        code = re.sub(r"//.*", "", src)
        look = code[code.index("static void lookUp(") :]
        self.assertEqual(
            code.count("etharp_find_addr("), look.count("etharp_find_addr(")
        )
        self.assertIn("tcpip_callbackmsg_new(&lookUp, &s)", code)
        ask = code[code.index("static bool ask(") : code.index("static void lookUp(")]
        self.assertIn("tcpip_callbackmsg_trycallback(", ask)
        self.assertNotIn("tcpip_callbackmsg_new", ask)
        for blocking in ("vTaskDelay", "xSemaphore", "tcpip_callback(", "Mutex"):
            self.assertNotIn(blocking, code)

    def test_export_is_refused_while_a_list_is_incomplete(self):
        helper = self.src[self.src.index("String collectLists(") :]
        helper = helper[: helper.index("\n}\n")]
        for call in (
            "completeRules(false, block)",
            "completeRules(true, allow)",
            "completeBans(bans)",
        ):
            self.assertIn(call, helper)
        body = self.src[self.src.index("void Dashboard::handleExport()") :]
        body = body[: body.index("\n}\n")]
        self.assertLess(body.index("sendText(507,"), body.index("sendBody("))
        self.assertIn("could not be loaded completely", body)
        self.assertLess(
            body.index("not enough free memory to load the"),
            body.index("could not be loaded completely"),
        )
        # The plain getters return whatever was read.
        self.assertNotRegex(body + helper, r"->(rules|bans)\(")

    def test_without_storage_no_settings_file_goes_out_or_in(self):
        # A restart, the usual advice, may not help, and an import would restore only half.
        def body(fn):
            b = self.src[self.src.index(f"void Dashboard::{fn}()") :]
            return b[: b.index("\n}\n")]

        out = body("handleExport")
        self.assertLess(out.index("guard("), out.index("if (!storageOk())"))
        self.assertLess(out.index("if (!storageOk())"), out.index("collectLists("))
        refusal = out[out.index("if (!storageOk())") :]
        self.assertRegex(
            refusal[: refusal.index("}")], r"sendText\(507, kNotExported\);\s+return;"
        )
        start = body("handleImportUpload")
        start = start[: start.index("case UPLOAD_FILE_WRITE:")]
        self.assertLess(
            start.index("rejectUpload(c);"), start.index("if (!storageOk())")
        )
        self.assertLess(
            start.index("if (!storageOk())"), start.index("makeLargeBuffer(")
        )
        self.assertIn('importError_ = "the storage can\'t be read";', start)
        # Refused before anything is parsed or saved.
        done = body("handleImportDone")
        self.assertLess(done.index("if (importError_)"), done.index("parseBackup("))
        # So no other answer may advise an import then.
        for m in re.finditer(r"\bkNotLoaded\b(?! =)", self.src):
            if "Status::" in self.src[m.start() - 8 : m.start()]:
                continue
            self.assertIn("? ", self.src[m.start() - 2 : m.start()])
            self.assertIn(" : kNoStorage", self.src[m.end() : m.end() + 14])

    def test_a_file_that_cannot_be_opened_is_not_missing(self):
        # LittleFS.exists() opens the file: a damaged one looked missing and the next
        # edit replaced it.
        src = (ROOT / "src/platform/littlefs_fs.h").read_text(encoding="utf-8")
        code = re.sub(r"//.*", "", src)
        self.assertNotIn("LittleFS.exists(", code)
        self.assertIn("::stat(full, &st) == 0 || errno != ENOENT", code)
        self.assertIn("if (!root) return true;", code)  # not mounted: nothing is known

    def test_export_frees_its_lists_before_it_sends(self):
        # A slow client would otherwise hold them in internal RAM for the whole reply.
        body = self.src[self.src.index("void Dashboard::handleExport()") :]
        body = body[: body.index("\n}\n")]
        self.assertNotIn("std::vector<String>", body)  # locals of the helper
        scope_end = body.index("\n  }  // the lists are freed here\n")
        self.assertLess(body.index("config::Backup b;"), scope_end)
        self.assertLess(body.index("config::writeBackup("), scope_end)
        self.assertGreater(body.index('sendText(507, "not exported'), scope_end)
        self.assertGreater(body.index("sendBody("), scope_end)

    def test_import_names_the_url_and_the_time_that_were_not_saved(self):
        body = self.src[self.src.index("void Dashboard::handleImportDone()") :]
        body = body[: body.index("\n}\n")]
        self.assertIn("app::BlocklistManager::SetUrl::kSaved", body)
        self.assertIn('part("blocklist URL", urlSaved);', body)
        self.assertIn('part("blocklist time", timeSaved);', body)
        # Both lists in one step: the old ones may not fit in memory.
        self.assertIn("replaceRules(b.blockRules, b.allowRules, block, allow)", body)
        self.assertLess(body.index("applyLive("), body.index("saveAndRestart("))

    def test_rules_are_written_first_and_applied_after(self):
        # The order inside is tested natively (test_rule_store); here: always under the lock.
        src = (ROOT / "src/app/blocklist_manager.cpp").read_text(encoding="utf-8")
        for fn, call in (
            ("addRule", "rules_.add("),
            ("removeRule", "rules_.remove("),
            ("replaceRules", "rules_.replace("),
            ("reloadRules", "rules_.reload("),
            ("completeRules", "rules_.complete("),
        ):
            body = src[src.index(f"BlocklistManager::{fn}(") :]
            body = body[: body.index("\n}\n")]
            self.assertLess(
                body.index("LongLockGuard r(rulesLock_)"), body.index(call), fn
            )

    def test_the_dashboard_shows_rules_that_do_not_apply(self):
        body = self.src[self.src.index("void Dashboard::handleStats()") :]
        body = body[: body.index("\n}\n")]
        # Not only in the full view: a change must reach an open page.
        self.assertIn("\n  writeRulesState(j, ctx_.blocklist->ruleProblems());", body)
        # Full lists are never one text in memory (503 = "offline" for the page).
        self.assertIn("sendWithRules(body);", body)
        self.assertNotIn("->rules(", body)
        health = self.src[self.src.index("void Dashboard::handleHealth()") :]
        self.assertIn("in.rulesSkipped = rp.skipped;", health)
        load = self.src[self.src.index("void Dashboard::handleRulesLoad()") :]
        self.assertIn("guard(Access::kAuth)", load[: load.index("reloadRules(")])

    def test_import_without_memory_does_not_blame_the_storage(self):
        body = self.src[self.src.index("void Dashboard::handleImportDone()") :]
        body = body[: body.index("\n}\n")]
        self.assertIn('(noMemory ? "not saved" : kNotSaved)', body)

    def test_rule_lists_stay_out_of_internal_ram(self):
        # 2 x 1000 long rules as Strings left 6 KB of internal RAM, and the next boot hung
        # in WiFi.mode() (2026-12). malloc() puts up to 4 KB there first, so no path may
        # hold a list as one object per rule.
        core = (
            "rules/rule_list",
            "rules/rule_store",
            "config/backup",
            "blocklist/matcher",
        )
        files = [ROOT / f"lib/core/{n}.{e}" for n in core for e in ("h", "cpp")]
        files += [ROOT / f"src/app/blocklist_manager.{e}" for e in ("h", "cpp")]
        files += [ROOT / f"src/web/dashboard.{e}" for e in ("h", "cpp")]
        for path in files:
            code = re.sub(r"//.*", "", path.read_text(encoding="utf-8"))
            self.assertNotRegex(
                code,
                r"(vector|list|deque|set|map)<\s*(std::string|String)\b",
                path.name,
            )
        # Every block of rules on the device comes from PSRAM: never the heap's own choice.
        for path in files[-4:]:
            code = re.sub(r"//.*", "", path.read_text(encoding="utf-8"))
            for made in re.findall(
                r"(?:make_shared<rules::RuleList>|DomainSet|TextBlock \w+)\(([^)]*)\)",
                code,
            ):
                self.assertEqual(made, "platform::kLargeMemory", path.name)
            self.assertNotRegex(code, r"std::string\s*\(?.*(->|\.)text\(\)")
        manager = (ROOT / "src/app/blocklist_manager.cpp").read_text(encoding="utf-8")
        self.assertIn(
            "rules_(fs, platform::flashPacing(clock), platform::kLargeMemory,", manager
        )
        psram = (ROOT / "src/platform/psram.h").read_text(encoding="utf-8")
        self.assertIn("kLargeMemory{allocLarge, heap_caps_free}", psram)

    def test_a_start_that_hangs_before_wifi_restarts_without_the_rules(self):
        main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        self.assertIn("gBlocklist->begin(!platform::guardStart(pendingVerify()),", main)
        portal = (ROOT / "src/web/portal.cpp").read_text(encoding="utf-8")
        self.assertEqual(portal.count("platform::radioStarted();"), 3)
        for line in portal.splitlines():
            if "radioStarted();" in line:  # only if the driver really runs
                self.assertRegex(line, r"^\s*if \(WiFi\.(getMode\(\) &|mode\()")
        guard = (ROOT / "src/platform/hung_start.cpp").read_text(encoding="utf-8")
        fired = guard[guard.index("void onHungStart(") :]
        fired = fired[: fired.index("\n}\n")]
        self.assertIn("esp_restart_noos();", fired)
        self.assertNotRegex(
            re.sub(r"//.*", "", fired), r"esp_restart\(|platform::restart"
        )

    def test_page_csp(self):
        for d in (
            "frame-ancestors 'none'",
            "base-uri 'none'",
            "form-action 'self'",
            "object-src 'none'",
        ):
            self.assertIn(d, self.src)
        csp = self.src[self.src.index("String pageCsp()") :]
        csp = csp[: csp.index("\n}\n")]
        self.assertIn("\"default-src 'none'; script-src \"", csp)
        self.assertIn("csp += kPageScriptSources;", csp)
        # Inline style only: a style can't run code. Scripts need their hash.
        self.assertEqual(csp.count("'unsafe-inline'"), 1)
        self.assertIn("style-src 'unsafe-inline'", csp)
        self.assertNotIn("unsafe-eval", csp)
        self.assertNotIn("*", csp)
        self.assertIn("urlOrigin(UPDATE_BASE_URL", csp)


class BlocklistSourceTest(unittest.TestCase):
    """src/app/blocklist_manager.cpp: the order that update::ListSourceState relies on."""

    def body(self, fn):
        src = (ROOT / "src/app/blocklist_manager.cpp").read_text(encoding="utf-8")
        body = src[src.index(f"BlocklistManager::{fn}(") :]
        return body[: body.index("\n}\n")]

    def assert_order(self, body, *steps):
        at = [body.index(s) for s in steps]
        self.assertEqual(at, sorted(at), steps)

    def test_order_of_locks_and_nvs_writes(self):
        self.assert_order(
            self.body("installUpload"),
            "ticket = source_.ticket()",
            "updater_.installFile(",
            "if (!r.success()) return r;",
            "source_.uploadInstalled(ticket)",
            "origin_.uploaded()",
            "record(r)",
        )
        self.assert_order(
            self.body("beginUpload"),
            "uploadLock_.acquire(",
            "updater_.reclaimSpace()",
            "source_.liveListChecked()",
        )
        # Only while the lock is held: an update may be mid-swap, with no list, otherwise.
        self.assert_order(
            self.body("endUpload"),
            "if (!uploadLock_.held()) return;",
            "holder_.count() == 0",
            "requestUpdate()",
            "} else {",
            "LockGuard g(stateMutex_)",
            "source_.liveListChecked()",
            "warnUnlessSaved(saved)",
            "uploadLock_.release()",
        )
        self.assert_order(
            self.body("setUrl"), "config::saveBlocklistUrl(", "source_.requestUpdate()"
        )
        self.assert_order(
            self.body("runDueUpdate"),
            "updating(updateLock_)",
            "if (source_.uploaded()) return 0;",
            "scheduler_.due()",
            "ticket = source_.downloadStarted()",
            "updater_.update(",
            "origin_.downloaded(url.c_str())",
            "scheduler_.markSuccess()",
            "source_.downloadFinished(ticket",
        )
        # No way out in between, or "downloading" would stay on.
        run = self.body("runDueUpdate")
        run = run[run.index("downloadStarted()") : run.index("downloadFinished(")]
        self.assertNotIn("return", run)


class SchedulingTest(unittest.TestCase):
    """Board crash, 2026-12: tasks starved until the task watchdog restarted the board."""

    main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")

    def body(self, src, start):
        body = src[src.index(start) :]
        return body[: body.index("\n}\n")]

    def test_supervisor_feeds_every_500_ms(self):
        body = self.body(self.main, "void wifiSupervisorTask(void*)")
        self.assertRegex(
            body,
            r"superviseNetwork\(true\);[^{}]*for \(int i = 0; i < 4; i\+\+\) \{\s*"
            r"platform::feedWatchdog\(\);\s*vTaskDelay\(pdMS_TO_TICKS\(500\)\);\s*\}",
        )
        self.assertEqual(body.count("vTaskDelay("), 1)

    def test_a_restart_without_wifi_saves_the_counters_in_either_task(self):
        # The supervisor's stack is too small for a file, so it asks the maintenance task. If
        # that one supervises itself nobody would answer: it saves directly.
        save = self.body(self.main, "void saveFromSupervisor(bool ownTask)")
        self.assertRegex(save, r"if \(!ownTask\) \{\s*gHistory->saveNow\(\);\s*return;")
        self.assertLess(save.index("return;"), save.index("gSaveAsked.store(true)"))
        self.assertIn("superviseNetwork(false);", self.body(self.main, "void loop()"))
        self.assertEqual(self.main.count("superviseNetwork(true);"), 1)

    def test_self_check_feeds_between_its_waits(self):
        body = self.body(self.main, "bool dashboardAnswers()")
        connect, read = body.index("c.connect("), body.index("c.readStringUntil(")
        feeds = [m.start() for m in re.finditer(r"platform::feedWatchdog\(\);", body)]
        self.assertTrue(any(f < connect for f in feeds))
        self.assertTrue(any(connect < f < read for f in feeds))

    def test_list_checks_really_block(self):
        for fn in ("listProgress", "bootListProgress"):
            body = self.body(self.main, f"void {fn}()")
            self.assertIn("platform::feedWatchdog();", body)
            self.assertIn("vTaskDelay(", body)
        boot = self.main.index("gLog, bootListProgress);")
        begin = self.main.index("gBlocklist->begin(")
        self.assertLess(boot, begin)
        self.assertLess(
            begin, self.main.index("gBlocklist->setProgress(listProgress);")
        )

    def test_update_lock_never_raises_the_priority(self):
        # A mutex held for a whole upload keeps an inherited priority until its end.
        rtos = (ROOT / "src/platform/rtos.h").read_text(encoding="utf-8")
        lock = rtos[rtos.index("class LongLock {") :]
        lock = lock[: lock.index("\n};")]
        self.assertIn("handle_(xSemaphoreCreateBinary()) { unlock(); }", lock)
        self.assertNotIn("Mutex", lock)
        manager = (ROOT / "src/app/blocklist_manager.h").read_text(encoding="utf-8")
        self.assertIn("platform::LongLock updateLock_;", manager)
        self.assertIn("util::HeldLock<platform::LongLock> uploadLock_", manager)

    def test_locks_held_across_file_writes_are_long_locks(self):
        for name, lock in (
            ("blocklist_manager", "rulesLock_"),
            ("clients", "fileLock_"),
            ("rewrites", "fileLock_"),
        ):
            header = (ROOT / f"src/app/{name}.h").read_text(encoding="utf-8")
            code = ROOT / f"src/app/{name}.cpp"
            code = code.read_text(encoding="utf-8") if code.exists() else header
            self.assertIn(f"platform::LongLock {lock};", header)
            self.assertIn(f"({lock})", code)
            # LockGuard would not compile; no bare lock() that a return could leak.
            self.assertNotIn(f"{lock}.", code)

    def test_small_files_rest_between_writes(self):
        clients = (ROOT / "src/app/clients.h").read_text(encoding="utf-8")
        self.assertIn("store_(fs, platform::flashPacing(clock),", clients)
        rewrites = (ROOT / "src/app/rewrites.h").read_text(encoding="utf-8")
        self.assertIn("store_(fs, platform::flashPacing(clock),", rewrites)
        hook = (ROOT / "src/platform/watchdog.h").read_text(encoding="utf-8")
        hook = self.body(hook, "inline void sleepFed(uint32_t ms)")
        self.assertIn("vTaskDelay(pdMS_TO_TICKS(ms));", hook)  # blocks
        self.assertIn("feedWatchdog();", hook)  # rewrites: the maintenance task
        # The rests happen inside save(): never under the lock of the DNS tasks.
        # (rules::RewriteStore: test/test_rewrite_store).
        rules = (ROOT / "src/app/blocklist_manager.cpp").read_text(encoding="utf-8")
        self.assertIn("rules_(fs, platform::flashPacing(clock),", rules)
        store = (ROOT / "lib/core/rules/rule_store.cpp").read_text(encoding="utf-8")
        for fn in ("write", "replaceBoth", "writeTimed"):  # also tested natively
            body = self.body(store, f" RuleStore::{fn}(")
            before = body[: re.search(r"\.save\(|\bwrite\(", body[10:]).start() + 10]
            self.assertLessEqual(before.count("{"), before.count("}") + 2)
            self.assertNotRegex(before, r"(?m)^  std::lock_guard")

    def test_arduino_ota_rests_after_each_write(self):
        body = self.main[self.main.index("ArduinoOTA.onProgress(") :]
        self.assertRegex(
            body[: body.index("\n  });")], r"vTaskDelay\(pdMS_TO_TICKS\([1-9]\d*\)\);"
        )

    def test_the_watched_task_never_waits_for_a_ban_or_name_save(self):
        src = (ROOT / "src/app/clients.h").read_text(encoding="utf-8")
        body = src[src.index("  void saveLearned() {") :]
        body = body[: body.index("\n  }\n")]
        self.assertIn("platform::TryLockGuard file(fileLock_);", body)
        self.assertIn("if (file) store_.saveLearned();", body)
        main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        # The device store counts for the history and asks for the profiles.
        begin = main.index("gClients.begin(gHistory, &gProfiles->store());")
        self.assertLess(main.index("gHistory->load();"), begin)
        self.assertLess(main.index("gProfiles->begin(gHostname);"), begin)

    def test_the_watched_task_never_waits_for_a_profiles_save(self):
        src = (ROOT / "src/app/profiles.h").read_text(encoding="utf-8")
        learn = src[src.index("  void learn(") :]
        learn = learn[: learn.index("\n  }\n")]
        self.assertIn("platform::TryLockGuard file(fileLock_);", learn)
        self.assertIn("if (file) store_.learn(", learn)
        # tick() runs in the Wi-Fi supervisor: no lock but the table's, no flash.
        self.assertIn("void tick() { store_.tick(zoneChanged_.exchange(false)); }", src)
        for call in "begin copy put remove assign pause replaceAll startAgain".split():
            self.assertRegex(
                src, rf"LongLockGuard file\(fileLock_\);\n    return store_\.{call}\("
            )

    def test_profile_routes(self):
        dash = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
        src = (ROOT / "src/web/dashboard_family.cpp").read_text(encoding="utf-8")
        self.assertIn('route("/api/profiles", HTTP_GET,', dash)
        for path in ("", "/remove", "/pause", "/device", "/reset"):
            self.assertIn(f'route("/api/profiles{path}", HTTP_POST,', dash)
        read = self.body(src, "void Dashboard::handleProfiles()")
        self.assertRegex(read, r"^.*\n  if \(!guard\(Access::kRead\)\) return;")
        self.assertIn('sendHeader("Cache-Control", "no-store")', read)
        for fn in ("Set", "Remove", "Pause", "Device", "sReset"):
            body = self.body(src, f"void Dashboard::handleProfile{fn}()")
            self.assertRegex(body, r"^.*\n  if \(!profilesWritable\(\)\) return;")
        # Without storage the table is empty: never "there is no such profile".
        writable = self.body(src, "bool Dashboard::profilesWritable()")
        self.assertRegex(
            writable,
            r"^.*\n  if \(!guard\(Access::kAuth\)\) return false;\n"
            r"  if \(storageOk\(\)\) return true;\n  sendText\(507, kNoStorage\);",
        )
        self.assertIn(
            "if (st == Status::kNotFound && ctx_.profiles->store().incomplete()) st = Status::kNotLoaded",
            self.body(src, "void Dashboard::sendProfileError("),
        )
        self.assertRegex(dash, r'kNotExported =[^;]*rewrites and "\s+"profiles would')
        # Who has which limits is nobody's business: not in the log, not in /api/health.
        self.assertNotRegex(src, r"log\(.*(name|devices?\b)")
        # Settings file: never half of the profiles, and never dropped without a word.
        lists = self.body(dash, "String collectLists(")
        self.assertIn(
            "if (profiles == family::Status::kNotLoaded) b.profiles.reset();", lists
        )
        done = self.body(dash, "void Dashboard::handleImportDone()")
        self.assertIn("ctx_.profiles->replaceAll(*b.profiles)", done)
        self.assertIn("family::sharedMacs(*b.profiles,", done)
        self.assertLess(done.index('"settings import: '), done.index("msg += shared;"))

    def test_the_watched_task_never_waits_for_a_rewrites_save(self):
        src = (ROOT / "src/app/rewrites.h").read_text(encoding="utf-8")
        tick = src[src.index("  void tick() {") :]
        tick = tick[: tick.index("\n  }\n")]
        self.assertIn("platform::TryLockGuard file(fileLock_);", tick)
        self.assertIn("if (file) store_.saveChanges();", tick)
        self.assertNotIn("LongLockGuard", tick)
        # Everything else that reads or writes the file takes its turn.
        for call in (
            "begin",
            "add",
            "remove",
            "permanent",
            "replacePermanent",
            "startAgain",
        ):
            self.assertRegex(
                src, rf"LongLockGuard file\(fileLock_\);\n    return store_\.{call}\("
            )

    def test_unreadable_rewrites_block_neither_the_backup_nor_edits_for_good(self):
        dash = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
        reset = self.body(dash, "void Dashboard::handleRewritesReset()")
        self.assertIn("if (!guard(Access::kAuth)) return;", reset)
        self.assertIn("kNotNeeded: sendText(409,", reset)
        self.assertIn('route("/api/rewrites/reset", HTTP_POST,', dash)
        self.assertIn('\\"incomplete\\":" << b(ctx_.rewrites &&', dash)
        export = self.body(dash, "void Dashboard::handleExport()")
        header = (
            'if (without.length()) ctx_.server->sendHeader("X-Not-Exported", without);'
        )
        self.assertLess(export.index(header), export.index("sendBody("))
        self.assertIn(
            'need(!noRoom, "rewrites");', self.body(dash, "String collectLists(")
        )
        page = (ROOT / "src/web/page.h").read_text(encoding="utf-8")
        self.assertIn("r.headers.get('X-Not-Exported')", page)


class WhyAndTimedAllowTest(unittest.TestCase):
    """GET /api/why and allow rules with an end (lib/core/diag/why, rules/timed_allow)."""

    dash = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
    why = (ROOT / "src/web/dashboard_why.cpp").read_text(encoding="utf-8")
    store = (ROOT / "lib/core/rules/rule_store.cpp").read_text(encoding="utf-8")
    manager = (ROOT / "src/app/blocklist_manager.cpp").read_text(encoding="utf-8")
    header = (ROOT / "src/app/blocklist_manager.h").read_text(encoding="utf-8")
    main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")

    def body(self, src: str, name: str) -> str:
        src = src[src.index(name) :]
        return src[: src.index("\n}\n")]

    def test_why_needs_a_login_and_leaves_no_trace(self):
        self.assertIn(
            'route("/api/why", HTTP_GET, [this]() { handleWhy(); });', self.dash
        )
        body = self.body(self.why, "void Dashboard::handleWhy()")
        self.assertEqual(
            body.splitlines()[1].strip(), "if (!guard(Access::kRead)) return;"
        )
        self.assertIn('sendHeader("Cache-Control", "no-store")', body)
        self.assertNotIn("log->", self.why)
        self.assertNotIn("queryLog", self.why)

    def test_why_uses_the_code_of_real_queries(self):
        core = (ROOT / "lib/core/diag/why.cpp").read_text(encoding="utf-8")
        self.assertIn("dns::planQuery(", core)
        self.assertIn("dns::decidePolicy(", core)
        service = (ROOT / "src/tasks/dns_service.cpp").read_text(encoding="utf-8")
        self.assertIn("dns::planQuery(", service)
        self.assertIn("cfg_.local, work.rewrite)", service)
        self.assertIn("ctx.dns->localZones()", self.why)  # not the settings
        # match() can read flash: no lock meanwhile. Rules that changed under it show in
        # the revision of the published sets.
        body = self.body(self.store, "RuleStore::explain(")
        before = body[: body.index("matcher_.match(")]
        self.assertEqual(before.count("{"), before.count("}") + 2)  # function and loop
        self.assertRegex(before, r"\{\s+std::lock_guard<hal::ILock> g\(listsLock_\);")
        self.assertIn("setsRevision_ == revision", body)
        # Looks at the bans without counting the client.
        policy = (ROOT / "src/app/app_policy.h").read_text(encoding="utf-8")
        sources = policy[policy.index("class WhySources") :]
        self.assertNotRegex(sources, r"checkBanned|record\(|\.resolve\(")
        self.assertIn("return blocklist_.ruleProblems().skipped;", sources)

    def test_timed_rules_are_checked_before_anything_changes(self):
        body = self.body(self.dash, "void Dashboard::handleRule(bool add)")
        self.assertEqual(
            body.splitlines()[1].strip(), "if (!guard(Access::kAuth)) return;"
        )
        change = body.index("addTimedAllow(")
        for check in ("only allow rules", "parseAllowSeconds(", "diag::whyClient("):
            self.assertLess(body.index(check), change, check)

    def test_a_download_does_not_let_a_timed_rule_run_on(self):
        # loopTask is busy for minutes then; the supervisor task never is. What the two
        # calls do is tested natively (test_rule_store).
        tick = "gBlocklist->tickTimedAllows();"
        self.assertEqual(self.main.count(tick), 1)
        self.assertIn(tick, self.body(self.main, "void superviseNetwork(bool ownTask)"))
        # In that watched task: no lock that is held across a write.
        self.assertIn("void tickTimedAllows() { rules_.tickTimed(); }", self.header)
        body = self.body(self.store, "void RuleStore::tickTimed()")
        self.assertNotRegex(body, r"File_|save|write")
        save = self.body(self.manager, "void BlocklistManager::saveTimedAllows()")
        self.assertIn("platform::TryLockGuard r(rulesLock_);", save)
        self.assertNotIn("LongLockGuard", save)

    def test_rules_that_do_not_apply_are_in_the_stats(self):
        state = self.body(self.dash, "void writeRulesState(")
        for name in ("skipped", "blockIncomplete", "allowIncomplete"):
            self.assertIn(f"p.{name}", state)
        self.assertIn("p.timedIncomplete", state)
        self.assertIn("p.stale", state)

    def test_an_unreadable_timed_file_has_its_own_advice(self):
        # An import doesn't replace that file.
        body = self.body(self.dash, "void Dashboard::handleRule(bool add)")
        self.assertRegex(
            body,
            r"kTimedNotLoaded:\s+sendText\(507, !storageOk\(\) \? kNoStorage : add \? kTimedNotAdded : kTimedNotRemoved\)",
        )
        for name in ("kTimedNotAdded", "kTimedNotRemoved"):
            text = self.dash[self.dash.index(f"constexpr const char* {name}") :]
            text = text[: text.index(";\n")]
            self.assertIn('press \\"Try again\\" on the Allowlist card', text)
            self.assertNotIn("import", text.split('"', 1)[1])

    def test_timed_rules_are_listed_but_never_exported(self):
        send = self.body(self.dash, "void Dashboard::sendWithRules(")
        self.assertIn("ctx_.blocklist->timedAllows(timed)", send)
        self.assertIn("timed(platform::kLargeMemory)", send)
        helper = self.body(self.dash, "String collectLists(")
        export = self.body(self.dash, "void Dashboard::handleExport()")
        self.assertNotRegex(helper + export, r"(?i)timedAllow|allowUntil")


class QueryLogTest(unittest.TestCase):
    """Browsing history: only for a logged-in user, only in RAM."""

    dash = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
    log = (ROOT / "src/web/dashboard_log.cpp").read_text(encoding="utf-8")

    def body(self, src: str, name: str) -> str:
        src = src[src.index(name) :]
        return src[: src.index("\n}\n")]

    def test_routes_and_guards(self):
        self.assertIn(
            'route("/api/log", HTTP_GET, [this]() { handleLog(); });', self.dash
        )
        self.assertIn(
            'route("/api/log/clear", HTTP_POST, [this]() { handleLogClear(); });',
            self.dash,
        )
        for fn, access in (("handleLog()", "kRead"), ("handleLogClear()", "kAuth")):
            lines = self.body(self.log, f"void Dashboard::{fn}").splitlines()
            self.assertEqual(
                lines[1].strip(), f"if (!guard(Access::{access})) return;", fn
            )
        self.assertIn(
            'sendHeader("Cache-Control", "no-store")',
            self.body(self.log, "void Dashboard::handleLog()"),
        )

    def test_scan_keeps_the_web_task_alive(self):
        self.assertIn(
            "ctx_.alive()", self.body(self.log, "void Dashboard::handleLog()")
        )

    def test_log_is_in_no_other_answer_and_never_printed(self):
        # The stats, the public health report and the settings file never carry it.
        self.assertNotIn("queryLog->", self.dash)
        self.assertNotIn("->log(", self.log)
        for path in (
            "query_log.cpp",
            "query_log.h",
            "query_log_api.cpp",
            "query_log_api.h",
        ):
            text = (ROOT / "lib/core/diag" / path).read_text(encoding="utf-8")
            self.assertNotIn("hal/logger.h", text, path)
            self.assertNotIn("hal/file_system.h", text, path)

    def test_level_changes_apply_live(self):
        # Form and import: applied once the settings are saved, and before a restart the
        # same save may need, so a stricter level erases the log at once.
        main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        apply = self.body(main, "void applyLiveConfig(")
        self.assertIn("gQueryLog->setLevel(c.queryLog)", apply)
        self.assertEqual(self.dash.count("ctx_.applyLive("), 2)
        for fn in ("handleSetConfig()", "handleImportDone()"):
            body = self.body(self.dash, f"void Dashboard::{fn}")
            applied = body.index("ctx_.applyLive(")
            self.assertLess(body.index("config::save("), applied, fn)
            self.assertRegex(body[:applied], r"\*ctx_\.config = [\w.]+;\n.*\Z", fn)
            self.assertLess(applied, body.index("saveAndRestart("), fn)

    def test_queries_refused_before_the_policy_are_recorded(self):
        src = (ROOT / "src/tasks/dns_service.cpp").read_text(encoding="utf-8")
        start = src.index("if (errorRcode != dns::Rcode::kNoError)")
        block = src[start : src.index("dns::planQuery(", start)]
        self.assertIn("dns::wellFormed(st)", block)
        # BADVERS (16) doesn't fit the reply's header: the code is passed along.
        self.assertIn("out, n, errorRcode)", block)

    def test_every_reply_of_the_pipeline_is_recorded(self):
        src = (ROOT / "src/tasks/dns_service.cpp").read_text(encoding="utf-8")
        start = src.index("size_t DnsService::processQuery(")
        pipeline = src[start : src.index("// dns_io task: UDP/53")]
        # A reply returned without logged()/done()/refused() would be missing from the log.
        self.assertNotRegex(pipeline, r"return dns::")
        for fn in ("onAnswer(", "onFailure("):
            body = self.body(src, f"void DnsService::{fn}")
            self.assertEqual(body.count("logged("), 1, fn)
            # The slot belongs to another task after completeSlot().
            self.assertLess(body.index("logged("), body.index("completeSlot("), fn)


class DnsCheckTest(unittest.TestCase):
    """ "Is it working?" (lib/core/diag/dns_check, ARCHITECTURE.md §5.10)."""

    dash = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
    main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
    service = (ROOT / "src/tasks/dns_service.cpp").read_text(encoding="utf-8")

    def body(self, src: str, name: str) -> str:
        src = src[src.index(name) :]
        return src[: src.index("\n}\n")]

    def test_a_check_leaves_no_trace_and_ignores_the_policy(self):
        body = self.body(self.service, "size_t DnsService::processQuery(")
        answer = body.index("cfg_.check->answer(")
        # Only for devices of this network, like every query...
        self.assertLess(body.index("isPrivateSource("), answer)
        self.assertIn("cfg_.check && cfg_.check->inZone(q)", body[:answer])
        # ...and before anything counts, logs, blocks or forwards it.
        for later in ("stats_.", "logged(", "dns::planQuery(", "cache_->", "forward("):
            self.assertGreater(body.index(later), answer, later)
        self.assertEqual(self.service.count("cfg_.check->answer("), 1)
        self.assertIn(
            "return cfg_.check->answer(q, client.addr.sin_addr.s_addr, "
            "client.origin == Origin::kTcp, out, outCap);",
            body,
        )

    def test_a_check_is_not_in_the_answer_times(self):
        body = self.body(self.service, "size_t DnsService::processQuery(")
        self.assertLess(
            body.index("work.uncounted = false;"), body.index("work.uncounted = true;")
        )
        # The two places that send a reply of processQuery(); the others send upstream's.
        self.assertIn(
            "if (!udpWork_.uncounted) recordAnswer(c.arrivalUs);", self.service
        )
        self.assertIn(
            "if (r && tcpWrite(i, tcpOut_ + 2, r) && !tcpWork_.uncounted) "
            "recordAnswer(ref.arrivalUs);",
            self.service,
        )
        self.assertEqual(self.service.count(" recordAnswer(p.client.arrivalUs);"), 2)

    def test_the_routes(self):
        for route in (
            'route("/api/check/start", HTTP_POST, [this]() { handleCheckStart(); });',
            'route("/api/check", HTTP_GET, [this]() { handleCheck(); });',
        ):
            self.assertIn(route, self.dash)
        web = (ROOT / "src/web/dashboard_check.cpp").read_text(encoding="utf-8")
        for fn, access in (("CheckStart", "kAuth"), ("Check", "kRead")):
            body = self.body(web, f"void Dashboard::handle{fn}()")
            self.assertEqual(
                body.splitlines()[1].strip(), f"if (!guard(Access::{access})) return;"
            )
            self.assertIn('sendHeader("Cache-Control", "no-store")', body)
        # The address as it came (network byte order), and pause and ban not mixed up.
        for call in (
            "ctx_.check->start(static_cast<uint32_t>(s.client().remoteIP()), id)",
            "const uint32_t client = static_cast<uint32_t>(s.client().remoteIP());",
            "ctx_.check->result(id.c_str(), id.length(), client, r)",
            "diag::writeCheckJson(id.c_str(), r, ctx_.clients->blockingOn(), "
            "ctx_.clients->isBanned(client), body, sizeof(body));",
        ):
            self.assertIn(call, re.sub(r"\s+", " ", web))
        self.assertNotIn("log->", web)

    def test_the_zone_comes_from_the_update_address(self):
        self.assertIn("return UPDATE_BASE_URL;", self.dash)
        self.assertIn("new diag::DnsCheck(web::updateBaseUrl(), ", self.main)
        # One table for the DNS tasks and the dashboard, there before both.
        made = self.main.index("gCheck = new diag::DnsCheck(")
        self.assertIn("cfg.check = gCheck;", self.main)
        self.assertLess(made, self.main.index("\n  startDnsService();"))
        self.assertLess(made, self.main.index("ctx.check = gCheck;"))

    def test_somebody_is_told_when_the_names_stop_resolving(self):
        # Firefox's secure DNS would then ask the blocker, and the check say "works" wrongly.
        daily = (ROOT / ".github/workflows/blocklist.yml").read_text(encoding="utf-8")
        job = daily[daily.index("  check-names:") :]
        self.assertIn("check.$OWNER.github.io.", job)
        self.assertIn("OWNER: ${{ github.repository_owner }}", job)
        self.assertIn("exit 1", job)
        self.assertNotIn("needs:", job)  # neither job waits for the other


class FirmwareTlsTest(unittest.TestCase):
    """The distrusted-root filter (src/platform/ca_bundle.*) must not be bypassed."""

    def test_no_direct_bundle_attach(self):
        # esp_crt_bundle_detach() clears ESP-IDF's global bundle and a direct
        # esp_crt_bundle_attach() then reloads the built-in one, distrusted roots and
        # all (found in review, 2026-11). Only ca_bundle.cpp may call it.
        for path in sorted((ROOT / "src").rglob("*.cpp")) + sorted(
            (ROOT / "src").rglob("*.h")
        ):
            if path.name.startswith("ca_bundle."):
                continue
            text = path.read_text(encoding="utf-8")
            self.assertNotRegex(
                text, r"(?<![\w.])esp_crt_bundle_(attach|set)\b", str(path)
            )
        http = (ROOT / "src/platform/esp_http.cpp").read_text(encoding="utf-8")
        self.assertIn("cfg.crt_bundle_attach = attachTrustedBundle", http)
        self.assertIn("reinstallTrustedBundle()", http)


class PortalPageTest(unittest.TestCase):
    """What the pages say and accept is tested natively (test/test_portal); this checks
    the rules that only show in the sources."""

    def setUp(self):
        self.src = (ROOT / "src/web/portal.cpp").read_text(encoding="utf-8")
        self.pages = portal_pages()

    def test_works_offline_without_script(self):
        self.assertIn("<meta name=viewport", self.pages)
        self.assertEqual(external_loads(self.pages), [])
        # iOS opens captive portals in a mini-browser: everything is a link or a form.
        # Scripts only add hints, and the box that needs one stays hidden without it.
        for tag in re.findall(r"<(?:button|a|form)\b[^>]*>", self.pages):
            self.assertNotRegex(tag, r"\bon\w+=|type=button", tag)
        self.assertIn("<label class=ck hidden>", self.pages)
        self.assertIn(".ck[hidden]{display:none}", self.pages)
        self.assertNotIn("innerHTML", self.pages)
        self.assertNotIn("data-go", self.pages)

    @unittest.skipUnless(shutil.which("node"), "node is not installed")
    def test_scripts_parse(self):
        scripts = re.findall(r"<script>(.*?)</script>", self.pages, re.S)
        self.assertEqual(len(scripts), 2)
        for script in scripts:
            subprocess.run(
                ["node", "--check", "-"], input=script.encode(), check=True, timeout=30
            )

    def test_routes(self):
        # Every body is bounded, and what changes something is a POST: a phone that loads
        # its last page again must not start a search or a restart.
        self.assertNotRegex(self.src, r"server\.(on|onNotFound)\(")
        self.assertIn(
            "new BoundedRoute(uri, method, handler, nullptr, kMaxForm)", self.src
        )
        for uri in ("/wifisave", "/password", "/scan", "/retry"):
            self.assertIn(f'form("{uri}", ', self.src)
            self.assertIn(f"method=post action={uri}", self.pages)

    def test_no_password_in_the_log(self):
        for call in re.findall(r"Serial\.printf?(?:ln)?\((.*?)\);", self.src, re.S):
            self.assertNotRegex(call, r"\bpass\b|\bpw\b|password|savedPass", call)

    def test_forms_from_other_sites_are_refused(self):
        # The rule itself is portal::formAllowed() (native tests).
        self.assertEqual(self.src.count("HTTP_POST"), 1)
        self.assertRegex(
            self.src,
            r"if \(portal::formAllowed\(view\(origin\), view\(host\)\)\)\s+send\(fn\(\)\);"
            r"\s+else\s+server\.send\(403,",
        )
        # Without this the header reads as missing, which is allowed.
        self.assertRegex(
            self.src,
            r'headers\[\] = \{"Origin"\};\s+server\.collectHeaders\(headers, 1\);',
        )
        self.assertIn('server.sendHeader("X-Frame-Options", "DENY");', self.src)

    def test_uses_the_saved_details_as_they_are(self):
        # Reading, saving and judging them is portal/saved_wifi.* (native tests).
        self.assertIn(
            "return portal::loadWifi(wifiKv(), WIFI_SSID, WIFI_PASS);", self.src
        )
        self.assertEqual(self.src.count("SavedWifi saved = savedWifi();"), 2)
        self.assertRegex(
            self.src,
            r"joinWatch\.start\(\);\s*WiFi\.begin\(saved\.ssid, saved\.password\);",
        )
        # Without the mark a router outage at start would open the setup network.
        self.assertRegex(
            self.src,
            r"if \(WiFi\.status\(\) == WL_CONNECTED\) \{[^}]*"
            r"\n      if \(!saved\.joined\) portal::markJoined\(wifiKv\(\)\);\s+return true;",
        )
        self.assertIn("portal::startFrom(saved, joinProblem);", self.src)
        self.assertNotRegex(self.src, r"start\.(saved|problem)")
        self.assertIn("e.security = util::securityOf(mode);", self.src)
        self.assertRegex(
            self.src,
            r"return flow->saveWifi\(view\(id\), view\(name\), view\(password\), "
            r'server\.hasArg\("o"\)\);',
        )
        self.assertIn("portal::WifiStore store(wifiKv(), &kv);", self.src)
        self.assertNotIn("Preferences", self.src)
        # An unreadable value isn't an empty one: an empty password means "open".
        kv = (ROOT / "src/platform/nvs_kv_store.h").read_text(encoding="utf-8")
        self.assertIn("return prefs_.getString(key, out, outSize) > 0;", kv)
        # Older firmware wrote "joined" as a bool; another type would read as "never".
        self.assertIn("prefs_.getBool(key, false)", kv)
        self.assertIn("prefs_.putBool(key, v)", kv)

    def test_search_always_ends(self):
        # Without searchFinished() every page would stay on "Searching again".
        body = self.src[self.src.index("void driveSearch(") :]
        body = body[: body.index("\n}\n")]
        self.assertIn(
            "if (!found || !startSearch()) flow.searchFinished(false, millis());", body
        )
        self.assertRegex(
            body,
            r"\n  flow\.searchFinished\(done == ScanDone::kOk, millis\(\)\);",
        )

    def test_boot_button_works_in_setup(self):
        # A password saved for a really open network has no other way out.
        loop = self.src[self.src.index("while (true) {") :]
        self.assertRegex(loop, r"\n    resetIfBootHeld\(kv\);")
        self.assertIn("!platform::bootButton().inProgress(millis())", loop)
        # The restart after "Saved" waits for the button too: the chip would start in its
        # flashing mode.
        self.assertRegex(
            self.src,
            r"waitOrReset\(900, kv\);[^\n]*\n\s+"
            r"while \(platform::bootButton\(\)\.inProgress\(millis\(\)\)\) waitOrReset\(50, kv\);"
            r'\s+platform::restart\("Wi-Fi setup saved"\);',
        )
        self.assertRegex(
            self.src,
            r"if \(!platform::bootButtonHeld\(\)\) return;\s+"
            r"if \(resetAccess\(kv\)\) platform::restart\(kResetReason\);",
        )
        # A short press ends a setup after a reset; what it means is up to the flow.
        self.assertRegex(
            loop,
            r"\n    if \(platform::bootButton\(\)\.takeShortPress\(&beganMs\)\) flow->pressed\(beganMs\);"
            r"\s+restartIfFinished\(\);",
        )
        self.assertEqual(self.src.count("flow->pressed("), 1)
        self.assertRegex(loop, r"^while \(true\) \{\s+flow->tick\(millis\(\)\);")
        self.assertIn("if (saved.any() && !flow->waiting() && ", loop)
        # Reading a request takes up to seconds: each handler starts with the right time.
        self.assertRegex(
            self.src,
            r"const auto handler = \[&, fn\]\(\) \{\s+flow->tick\(millis\(\)\);[^\n]*\n\s+fn\(\);",
        )
        self.assertEqual(self.src.count("server.addHandler("), 1)
        self.assertIn("start.needsPress = portal::needsPress(kv);", self.src)
        reset = self.src[self.src.index("void resetNetwork(") :]
        reset = reset[: reset.index("\n}\n")]
        self.assertLess(
            reset.index("config::useDhcp(kv)"),
            reset.index("portal::forgetWifi(wifiKv())"),
        )
        # "Forget Wi-Fi" on the dashboard: the login stays.
        self.assertEqual(len(re.findall(r"\(kv\)|wifiKv\(\)", reset)), 2, reset)
        self.assertNotRegex(reset, r"auth|erase|PasswordStore")
        main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        self.assertIn("*gPasswords, gKv);", main)

    def test_only_the_boot_button_resets_the_password(self):
        # No route, serial command or timer: whoever can call it owns the board.
        calls = []
        for path in sorted((ROOT / "src").rglob("*")):
            if path.suffix not in (".cpp", ".h") or path.name == "secrets.h":
                continue
            code = re.sub(r"//[^\n]*", "", path.read_text(encoding="utf-8"))
            self.assertNotIn("eraseStored", code, path.name)
            calls += [path.name] * len(re.findall(r"\bresetAccess\(", code))
        # portal.h declares it; portal.cpp defines it, calls the core and the button's helper.
        self.assertEqual(calls, ["main.cpp"] + ["portal.cpp"] * 3 + ["portal.h"])
        main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        self.assertRegex(
            main,
            r"if \(platform::bootButtonHeld\(\)\) \{\s+gHistory->saveNow\(\);[^\n]*\s+"
            r"if \(web::resetAccess\(gKv\)\) platform::restart\(web::kResetReason\);",
        )
        # "Forget Wi-Fi" is for someone who is logged in: it keeps the password.
        dashboard = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
        self.assertIn("resetNetwork(*ctx_.kv);", dashboard)

    def test_reset_results_are_passed_on(self):
        def body(name):
            text = self.src[self.src.index(name) :]
            return re.sub(r"\s+", " ", text[: text.index("\n}\n")])

        access = body("bool resetAccess(")
        self.assertIn("switch (portal::resetAccess(kv, wifiKv())) {", access)
        self.assertRegex(
            access, r"kFailed: Serial\.println\(\"[^\"]*\"\); return false;"
        )
        self.assertRegex(
            access, r"kUnfinished: Serial\.println\(\"[^\"]*\"\); return true;"
        )
        self.assertRegex(
            access, r"default: Serial\.println\(\"[^\"]*\"\); return true;"
        )
        self.assertEqual(access.count("return"), 3)
        finish = body("void finishReset(")
        self.assertIn(
            "{ switch (portal::finishReset(kv, wifiKv())) { case portal::ResetResult::kNone: return;",
            finish,
        )

    def test_begun_reset_is_finished_before_anything_is_reachable(self):
        main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        setup = main[main.index("\nvoid setup() {") :]
        order = [
            "gKv.begin()",
            "web::finishReset(gKv);",
            "config::load(gKv, gConfig)",
            "new auth::PasswordStore(",
            "web::connectWifi(",
        ]
        self.assertEqual(order, sorted(order, key=setup.index))

    def test_page_time_limit_holds_inside_a_piece(self):
        page = self.src[self.src.index("void sendPage(") :]
        page = page[: page.index("\n}\n")]
        self.assertNotIn("server.sendContent", page)
        self.assertIn("MSG_DONTWAIT", page)
        # A full buffer isn't the end of the page, and a slow client must not spoil a hold
        # of the BOOT button (samples more than 1 s apart don't count).
        self.assertIn("if (errno != EAGAIN) return -1;", page)
        self.assertRegex(
            page, r"while \(const uint32_t ms = left\(\)\) \{\s+resetIfBootHeld\(kv\);"
        )
        self.assertIn("std::min<uint32_t>(ms, 100)", page)

    def test_names_in_the_log_have_no_control_bytes(self):
        for call in re.findall(r"Serial\.printf\((.*?)\);", self.src, re.S):
            self.assertNotIn("ssid", call.split('",', 1)[-1], call)

    def test_password_is_final_after_joining(self):
        # The password is final once Wi-Fi has joined.
        main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        self.assertLess(
            main.index("web::connectWifi("), main.index("gPasswords->lockInitial()")
        )
        # Until then a setup after a reset needs the button, also after a typing mistake.
        self.assertEqual(main.count("portal::setupDone("), 1)
        self.assertLess(
            main.index("web::runSetupPortal("), main.index("portal::setupDone(gKv)")
        )


class WifiSecurityTest(unittest.TestCase):
    def test_open_twin_is_refused_on_every_connect(self):
        # The threshold is part of the station configuration that WiFi.begin() writes; it
        # stays for every reconnect, so nothing else may write one.
        src = (ROOT / "src/web/portal.cpp").read_text(encoding="utf-8")
        self.assertLess(
            src.index("WiFi.setMinSecurity(WIFI_AUTH_WPA2_PSK);"),
            src.index("WiFi.begin("),
        )
        code = "".join(
            p.read_text(encoding="utf-8") for p in sorted((ROOT / "src").rglob("*.cpp"))
        )
        self.assertEqual(code.count("WiFi.begin("), 1)
        self.assertEqual(code.count("setMinSecurity("), 1)
        self.assertNotIn("esp_wifi_set_config(", code)


class StaticIpTest(unittest.TestCase):
    def test_new_address_is_always_on_trial(self):
        # A wrong static IP locks the owner out: the trial must be armed before the
        # address is saved, and only a password login may end it.
        dash = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
        save = dash[dash.index("void Dashboard::handleSetConfig") :]
        save = save[: save.index("\n}\n")]
        self.assertLess(save.index("addressAnswers("), save.index("ipTrial->prepare("))
        self.assertLess(save.index("ipTrial->prepare("), save.index("config::save("))
        self.assertEqual(dash.count("ipTrial->keep()"), 1)
        # The page follows the address in this answer.
        self.assertIn('Log in at http://") + next.ip.address', save)
        self.assertIn('" within 10 minutes', save)
        login = dash[dash.index("void Dashboard::handleLogin") :]
        self.assertLess(login.index("verifyPassword("), login.index("ipTrial->keep()"))


class InstallerSiteTest(unittest.TestCase):
    def test_csp_safe(self):
        for name in ("index.html", "404.html"):
            html = (ROOT / "installer" / name).read_text(encoding="utf-8")
            self.assertIn("Content-Security-Policy", html, name)
            # CSP is script-src 'self': inline scripts would be blocked.
            self.assertNotRegex(html, r"<script(?![^>]*\bsrc=)[^>]*>", name)
            self.assertEqual(external_loads(html), [], name)

    def test_version_placeholder_is_stamped_by_release(self):
        html = (ROOT / "installer/index.html").read_text(encoding="utf-8")
        self.assertIn("__VERSION__", html)
        script = (ROOT / "tools/build_site.sh").read_text(encoding="utf-8")
        self.assertIn('installer/index.html" >"$site/index.html"', script)
        self.assertIn('installer/404.html" "$site/"', script)
        for wf in ("release.yml", "pages.yml"):
            text = (ROOT / ".github/workflows" / wf).read_text(encoding="utf-8")
            self.assertIn("tools/build_site.sh", text, wf)

    def test_link_preview_image_is_deployed(self):
        html = (ROOT / "installer/index.html").read_text(encoding="utf-8")
        m = re.search(r'property="og:image" content="([^"]+)"', html)
        self.assertTrue(m)
        name = m.group(1).rsplit("/", 1)[1]
        self.assertTrue((ROOT / "installer" / name).is_file())
        script = (ROOT / "tools/build_site.sh").read_text(encoding="utf-8")
        self.assertIn(f'installer/{name}" "$site/"', script)


class HistoryTest(unittest.TestCase):
    """The counters behind the charts: names and devices are guarded like the query log."""

    def read(self, path: str) -> str:
        return (ROOT / path).read_text(encoding="utf-8")

    def test_route_and_guard(self):
        self.assertIn(
            'route("/api/history", HTTP_GET, [this]() { handleHistory(); });',
            self.read("src/web/dashboard.cpp"),
        )
        src = self.read("src/web/dashboard_history.cpp")
        body = src[src.index("void Dashboard::handleHistory()") :].splitlines()
        self.assertEqual(body[1].strip(), "if (!guard(Access::kRead)) return;")
        self.assertIn('sendHeader("Cache-Control", "no-store")', src)
        self.assertNotIn("->log(", src)

    def test_lists_follow_the_log_setting_and_clear(self):
        main = self.read("src/main.cpp")
        apply = main[main.index("void applyLiveConfig(") :]
        self.assertIn(
            "gHistory->counters().setLevel(c.queryLog)", apply[: apply.index("\n}\n")]
        )
        log = self.read("src/web/dashboard_log.cpp")
        clear = log[log.index("void Dashboard::handleLogClear()") :]
        # Before the answer for a log without memory, which returns early.
        self.assertLess(
            clear.index("history->clearLists()"), clear.index("queryLog->available()")
        )

    def test_planned_restarts_save_the_totals(self):
        dash = self.read("src/web/dashboard.cpp")
        self.assertEqual(dash.count("platform::restart("), 1)  # in saveAndRestart()
        helper = dash[dash.index("void Dashboard::saveAndRestart(") :]
        self.assertLess(
            helper.index("ctx_.beforeRestart()"), helper.index("platform::restart(")
        )

    def test_the_core_never_logs(self):
        for name in ("history", "history_file", "top_names"):
            self.assertNotIn(
                "hal/logger.h", self.read(f"lib/core/diag/{name}.cpp"), name
            )


DEMO_HARNESS = r"""
// Runs installer/demo/api.js against stand-ins for the browser globals it uses.
const store = {};
globalThis.sessionStorage = {getItem: k => (k in store ? store[k] : null), setItem: (k, v) => { store[k] = String(v) }};
globalThis.location = new URL('https://example.github.io/esp32-s3-adblock/demo/');
globalThis.window = globalThis;
window.fetch = async () => { throw new Error('network used') };
require(process.argv[1]);
const get = async p => { const r = await fetch(p, {cache: 'no-store'}); return r.ok ? r.json() : r.status };
const post = async (p, d) => { const r = await fetch(p, {method: 'POST', body: new URLSearchParams(d || {})}); return [r.status, await r.text()] };
(async () => {
  const out = {}, s0 = await get('/api/stats');
  const live = await get('/api/stats?view=live');
  out.live = !!live.dns && !!live.rulesState && !!live.clients && !!live.rewrites && !('rules' in live) &&
    !('restart' in live) && !('updateUrl' in live) && !('url' in live.blocklist) &&
    !('time' in live.blocklist) && Number.isInteger(live.uptimeSec);
  const settings = await get('/api/stats/settings');
  out.settings = Object.keys(settings).every(k => ['updateUrl', 'restart', 'blocklist', 'rules', 'rulesState'].includes(k))
    && settings.updateUrl === s0.updateUrl && JSON.stringify(settings.rules) === JSON.stringify(s0.rules)
    && settings.blocklist.url === s0.blocklist.url && settings.blocklist.time === s0.blocklist.time
    && settings.blocklist.source === 'url' && live.blocklist.source === 'url'
    && Object.keys(settings.blocklist).length === 3;
  out.version = s0.version;
  out.updateUrl = s0.updateUrl;
  out.hist = JSON.parse(store['ab.hist']).s.length;
  out.blockedShare = s0.dns.blocked / s0.dns.queries;
  out.sumOk = s0.dns.blocked + s0.dns.cacheHits + s0.dns.forwarded + s0.dns.local <= s0.dns.queries;
  out.config = Object.keys(await get('/api/config')).length;
  out.pause = (await post('/api/blocking/pause', {s: 300}))[0];
  const s1 = await get('/api/stats');
  out.paused = !s1.blocking && s1.resumeIn > 290;
  out.monotonic = s1.dns.queries >= s0.dns.queries;
  await post('/api/rules/add', {list: 'block', d: 'ads.example.org'});
  out.rule = (await get('/api/stats')).rules.block.includes('ads.example.org');
  out.badRule = (await post('/api/rules/add', {list: 'block', d: 'not a domain'}))[0];
  const add = d => post('/api/rules/add', {list: 'allow', ...d});
  const why = async (name, client) => {
    const w = await get('/api/why?name=' + encodeURIComponent(name) + (client ? '&client=' + client : ''));
    return typeof w === 'number' ? w : [w.name, w.outcome, w.by, w.rule || '', w.next && w.next.by];
  };
  out.whyPaused = await why('ad.doubleclick.net');
  await post('/api/blocking/resume');
  out.whyList = await why('https://AD.doubleclick.net/x');
  out.whyBlock = await why('x.ads.example.org');
  out.whyNone = await why('example.com');
  out.whyLocal = await why('printer.local');
  out.whyPrivate = await why('tv.lan');
  out.whyRewrite = await why('nas.home');
  out.whyBan = await why('example.com', '192.168.1.47');
  out.whyBad = [await why('a b'), await why(''), await why('example.com', '8.8.8.8')];
  out.timed = await add({d: 'doubleclick.net', s: 3600});
  out.whyTimed = await why('ad.doubleclick.net');
  out.timedList = (await get('/api/stats')).rules.allowUntil;
  out.timedBad = [(await add({d: 'a.com', s: 59}))[0], (await add({d: 'a.com', s: '1h'}))[0],
    (await post('/api/rules/add', {list: 'block', d: 'a.com', s: 60}))[0]];
  out.always = await add({d: 'doubleclick.net'});
  out.whyAlways = await why('ad.doubleclick.net');
  out.alwaysWins = (await add({d: 'doubleclick.net', s: 60}))[1];
  out.timedGone = (await get('/api/stats')).rules.allowUntil.length;
  await add({d: 'other.example', s: 60});
  await post('/api/rules/remove', {list: 'allow', d: 'other.example'});
  await post('/api/rules/remove', {list: 'allow', d: 'doubleclick.net'});
  out.timedRemoved = (await get('/api/stats')).rules.allowUntil.length;
  const exported = await get('/api/settings/export');
  out.exported = Object.keys(exported.rules).sort().join();
  out.exportedRewrites = exported.rewrites;
  await post('/api/rewrites/add', {d: 'printer.home', t: '192.168.1.60', m: 15});
  out.rewrite = (await get('/api/stats')).rewrites.items.find(r => r.d === 'printer.home');
  await post('/api/rewrites/add', {d: 'printer.home', t: '192.168.1.60', m: 0});
  out.forGood = (await get('/api/stats')).rewrites.items.find(r => r.d === 'printer.home');
  out.ban = (await post('/api/clients/ban', {ip: '192.168.1.10'}))[1];
  out.unban = (await post('/api/clients/ban', {mac: '3C:22:FB:91:0A:4E'}))[1];
  await post('/api/clients/ban', {ip: '192.168.1.10'});
  out.exportedDevices = [exported.bans, exported.bansByMac, exported.devices[0]];
  const set = async (ip, name, type) => (await post('/api/devices/set', type === undefined ? {ip, name} : {ip, name, type}))[0];
  out.set = [await set('192.168.1.23', 'Küche "TV"', 'tv'), await set('192.168.1.23', 'Kitchen'),
    await set('192.168.1.23', 'x'.repeat(33)), await set('192.168.1.23', 'a\nb'),
    await set('192.168.1.23', 'a', 'toaster'), await set('192.168.1.99', 'a')];
  const named = (await get('/api/stats')).clients.find(c => c.ip === '192.168.1.23');
  out.named = [Object.keys(named).sort().join(), named.name, named.type, named.key, named.seen];
  out.devicesReset = (await post('/api/devices/reset'))[0];
  // Profiles: Kids has 192.168.1.12 and .32.
  const p0 = await get('/api/profiles'), kids = p0.profiles[0];
  out.services = p0.services;
  out.profileKeys = [Object.keys(p0).sort().join(), Object.keys(kids).filter(k => k !== 'pause' && k !== 'bedtime').sort().join()];
  const pjson = async o => { const r = await fetch('/api/profiles', {method: 'POST', body: JSON.stringify(o)}); return [r.status, await r.text()] };
  const pform = (what, d) => post('/api/profiles/' + what, d);
  await pform('pause', {id: 1, was: 'Kids', minutes: 0});
  await pjson({id: 1, was: 'Kids', bedtimes: []});
  out.whyService = await why('www.tiktok.com', '192.168.1.12');
  out.whyOther = await why('www.tiktok.com', '192.168.1.11');
  out.whySafe = await why('www.google.com', '192.168.1.12');
  out.whyRelay = await why('mask.icloud.com', '192.168.1.12');
  await post('/api/rewrites/add', {d: 'www.google.com', t: '0.0.0.0', m: 15});
  out.whyOwnRewrite = await why('www.google.com', '192.168.1.12');
  await post('/api/rewrites/remove', {d: 'www.google.com', t: '0.0.0.0'});
  out.whyOwnAllow = await why('www.wikipedia.org', '192.168.1.12');
  out.profilePause = [await pform('pause', {id: 1, was: 'Kids', minutes: 'until_resumed'}), await why('example.com', '192.168.1.12')];
  out.profileOpen = await pform('pause', {id: 1, was: 'Kids', minutes: 0});
  await pjson({id: 1, was: 'Kids', bedtimes: [{days: [0, 1, 2, 3, 4, 5, 6], from: '00:00', to: '00:00'}]});
  out.whyBedtime = await why('example.com', '192.168.1.12');
  out.endless = (await get('/api/profiles')).profiles[0].bedtime;
  out.profileErrors = [(await pjson({id: 1, was: 'Guests'}))[0], (await pjson({id: 9}))[0], (await pjson({name: 'kids'}))[0],
    (await pjson({name: 'x', allow: []}))[0], (await pform('pause', {id: 1, minutes: '9999999'}))[0],
    (await pform('device', {id: 1, device: 'x'}))[0], (await pform('reset'))[0]];
  out.profileNew = await pjson({name: 'Guests', devices: ['192.168.1.12']});
  out.moved = (await get('/api/stats')).clients.filter(c => c.profile).map(c => [c.ip, c.profile]);
  out.exportedProfile = Object.keys((await get('/api/settings/export')).profiles[0]).sort().join();
  out.toEveryone = (await pform('device', {id: 0, device: '192.168.1.12'}))[1];
  out.removed = [(await pform('remove', {id: 1, was: 'Kids'}))[1], (await pform('remove', {id: 2, was: 'Guests'}))[1]];
  out.family = (await get('/api/stats')).family;
  const source = async () => (await get('/api/stats?view=live')).blocklist.source;
  const url = s0.blocklist.url, file = new FormData();
  file.append('f', new Blob(['x']), 'my.bin');
  const upload = () => fetch('/api/blocklist/upload', {method: 'POST', body: file});
  const imports = async u => {
    const fd = new FormData();
    fd.append('f', new Blob([JSON.stringify({blocklist: {url: u, time: '03:00'}})]), 's.json');
    await fetch('/api/settings/import', {method: 'POST', body: fd});
  };
  out.source = [];
  const step = async f => { await upload(); await f(); out.source.push(await source()) };
  await step(async () => {});
  await step(() => post('/api/blocklist/settings', {u: url, t: '04:00'}));
  await step(() => imports(url));
  await step(() => post('/api/blocklist/update'));
  await step(() => post('/api/blocklist/settings', {u: 'https://example.org/a.bin', t: '04:00'}));
  await step(() => imports('https://example.org/b.bin'));
  const list = async () => { const b = (await get('/api/stats')).blocklist; return [b.url, b.time, b.source] };
  await upload();
  out.badTime = (await post('/api/blocklist/settings', {u: 'https://example.org/c.bin', t: '25:00'}))[0];
  out.afterBadTime = await list();
  await post('/api/blocklist/settings', {u: '', t: '02:30'});
  out.defaultList = await list();
  await upload();
  await imports('');
  out.sameDefault = (await list())[2];
  out.defaultUrl = url;
  const l0 = await get('/api/log');
  out.logKeys = Object.keys(l0).sort().join();
  out.logRow = Object.keys(l0.records.find(r => !r.by)).sort().join();
  out.logRows = l0.records.length;
  out.logOrder = l0.records.every((r, i, a) => !i || (r.seq < a[i - 1].seq && r.ageMs >= a[i - 1].ageMs));
  const l1 = await get('/api/log?limit=100&before=' + l0.records[49].seq);
  out.logPage = l1.records[0].seq === l0.records[49].seq - 1 && l1.records.length === 100;
  const lb = await get('/api/log?outcome=blocked&q=DoubleClick');
  out.logFilter = lb.records.length > 0 &&
    lb.records.every(r => r.outcome === 'blocked' && r.name.includes('doubleclick'));
  out.logSince = (await get('/api/log?since=' + l0.newest)).records.length < 10;
  out.logBad = [await get('/api/log?limit=0'), await get('/api/log?client=x'), await get('/api/log?nope=1')];
  const h0 = await get('/api/history');
  const keys = o => Object.keys(o).sort().join();
  out.histKeys = [keys(h0), keys(h0.today), keys(h0.today.devices[0] || {})];
  out.histHours = h0.hours.length === 192 && h0.hours.every((h, i, a) => h.length === 8 && h.every(Number.isInteger)
    && (!i || h[0] === a[i - 1][0] + 3600) && h[1] >= h[2] + h[3] + h[4]);
  out.histNow = h0.now >= h0.hours[191][0] && h0.now < h0.hours[191][0] + 3600 && h0.today.since <= h0.now;
  out.histSorted = [h0.today.devices, h0.today.top].every(l => l.length <= 32 && l.every((x, i) => !i || x.n <= l[i - 1].n));
  await post('/api/config', {qlog: 'anon'});
  const ha = (await get('/api/history')).today;
  out.histAnon = ha.names && !ha.devicesOn && !ha.devices.length && ha.top.every(t => t.ip === '') && ha.since >= h0.now;
  const la = await get('/api/log');
  out.logAnon = la.level === 'anon' && la.reset !== l0.reset && la.records.every(r => r.client === '');
  await post('/api/config', {qlog: 'off'});
  const lo = await get('/api/log');
  const ho = await get('/api/history');
  out.histOff = !ho.today.names && !ho.today.top.length && !ho.today.devices.length && ho.hours.length === 192;
  out.logOff = lo.level === 'off' && lo.records.length === 0;
  out.logBadLevel = (await post('/api/config', {qlog: 'some'}))[0];
  await post('/api/config', {qlog: 'full'});
  const lc = await get('/api/log');
  await post('/api/log/clear');
  out.logClear = (await get('/api/log')).reset !== lc.reset;
  out.firmware = (await post('/api/firmware'))[0];
  await post('/api/reboot');
  out.rebootReset = (await get('/api/stats')).dns.queries < s0.dns.queries;
  const c1 = JSON.parse((await post('/api/check/start'))[1]);
  out.checkStart = [c1.names.length, c1.names.every((n, i) => n.startsWith(c1.id + '-' + (i + 1) + '.check.')), c1.waitMs];
  out.checkNone = (await get('/api/check?id=' + c1.id)).seen;
  // The demo sends nothing: the stand-in for the network throws another error.
  out.checkFetch = (await Promise.all(c1.names.map(n =>
    fetch('http://' + n + '/', {mode: 'no-cors'}).then(() => 'answer', e => e.message)))).every(m => m === 'Failed to fetch');
  const c2 = await get('/api/check?id=' + c1.id);
  out.checkSeen = [c2.asked, c2.seen, c2.same, c2.other, c2.names.join(), c2.via.length, c2.blocking, c2.banned];
  out.checkUnknown = await get('/api/check?id=aaaaaaaaaaaa');
  await post('/api/logout');
  out.loggedOut = await get('/api/stats');
  out.loggedOutLive = await get('/api/stats?view=live');
  out.loggedOutSettings = await get('/api/stats/settings');
  out.loggedOutLog = await get('/api/log');
  out.loggedOutHistory = await get('/api/history');
  out.login = (await post('/api/login', {user: 'me', pass: 'anything'}))[0];
  out.back = typeof (await get('/api/stats')) === 'object';
  console.log(JSON.stringify(out));
})();
"""


class DemoSiteTest(unittest.TestCase):
    """The dashboard demo on Pages (tools/build_demo.py + installer/demo/api.js)."""

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.out = pathlib.Path(cls.tmp.name) / "demo"
        r = subprocess.run(
            ["python3", str(ROOT / "tools/build_demo.py"), str(cls.out), "1.2.3"],
            capture_output=True,
            text=True,
        )
        assert r.returncode == 0, r.stderr

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_is_the_real_dashboard_without_inline_script(self):
        html = (self.out / "index.html").read_text(encoding="utf-8")
        self.assertIn("Content-Security-Policy", html)
        self.assertIn("script-src 'self'", html)
        self.assertNotRegex(html, r"<script(?![^>]*\bsrc=)[^>]*>")
        self.assertLess(
            html.index("<script src=api.js>"), html.index("<script src=app.js>")
        )
        self.assertEqual(external_loads(html), [])
        page_script = inline_scripts(dashboard())[0]
        app = (self.out / "app.js").read_text(encoding="utf-8")
        self.assertEqual(app.strip(), page_script.strip())

    def test_deployed_and_linked(self):
        script = (ROOT / "tools/build_site.sh").read_text(encoding="utf-8")
        self.assertIn('tools/build_demo.py" "$site/demo"', script)
        html = (ROOT / "installer/index.html").read_text(encoding="utf-8")
        self.assertIn('href="demo/"', html)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_simulated_api(self):
        api = self.out / "api.js"
        r = subprocess.run(
            ["node", "-e", DEMO_HARNESS, str(api)], capture_output=True, text=True
        )
        self.assertEqual(r.returncode, 0, r.stderr)
        res = json.loads(r.stdout)
        self.assertEqual(res["version"], "1.2.3")
        self.assertTrue(res["live"])
        self.assertTrue(res["settings"])
        self.assertEqual(
            res["updateUrl"], "https://example.github.io/esp32-s3-adblock/"
        )
        self.assertGreater(res["hist"], 400)  # 30 min of 4 s samples for the chart
        self.assertTrue(0.1 < res["blockedShare"] < 0.4, res)
        self.assertTrue(res["sumOk"])
        self.assertGreater(res["config"], 15)
        self.assertEqual(res["pause"], 200)
        self.assertTrue(res["paused"])
        self.assertTrue(res["monotonic"])
        self.assertTrue(res["rule"])
        self.assertEqual(res["badRule"], 400)
        ad = "ad.doubleclick.net"
        self.assertEqual(res["whyPaused"], [ad, "forwarded", "paused", "", "blocklist"])
        self.assertEqual(res["whyList"][:3], [ad, "blocked", "blocklist"])
        self.assertIn(res["whyList"][3], (ad, "doubleclick.net"))
        self.assertIsNone(res["whyList"][4])
        self.assertEqual(
            res["whyBlock"],
            ["x.ads.example.org", "blocked", "block", "ads.example.org", "none"],
        )
        self.assertEqual(res["whyNone"][1:], ["forwarded", "none", "", None])
        self.assertEqual(res["whyLocal"][1:], ["local", "local", "", None])
        self.assertEqual(res["whyPrivate"][1:], ["local", "private", "", None])
        self.assertEqual(res["whyRewrite"][1:4], ["rewritten", "rewrite", "nas.home"])
        self.assertEqual(res["whyBan"][1:], ["banned", "ban", "", "none"])
        self.assertEqual(res["whyBad"], [400, 400, 400])
        self.assertEqual(res["checkStart"], [6, True, 6000])
        self.assertEqual(res["checkNone"], 0)
        self.assertTrue(res["checkFetch"])
        same = ",".join(["same"] * 6)
        self.assertEqual(res["checkSeen"], [6, 6, 6, 0, same, 0, True, False])
        self.assertEqual(res["checkUnknown"], 404)
        self.assertEqual(res["timed"], [200, "doubleclick.net is allowed for 1 h"])
        self.assertEqual(
            res["whyTimed"],
            [ad, "forwarded", "allow_until", "doubleclick.net", "blocklist"],
        )
        self.assertEqual(res["timedList"][0]["d"], "doubleclick.net")
        self.assertGreater(res["timedList"][0]["s"], 3590)
        self.assertEqual(res["timedBad"], [400, 400, 400])
        self.assertEqual(res["always"], [200, "doubleclick.net is always allowed"])
        self.assertEqual(
            res["whyAlways"][2:], ["allow", "doubleclick.net", "blocklist"]
        )
        self.assertEqual(res["alwaysWins"], "doubleclick.net is always allowed")
        self.assertEqual(res["timedGone"], 0)
        self.assertEqual(res["timedRemoved"], 0)
        self.assertEqual(res["exported"], "allow,block")
        self.assertEqual(res["rewrite"]["k"], "ipv4")
        self.assertEqual([res["forGood"]["s"], res["forGood"]["wait"]], [0, False])
        # Only those without an end are in the settings file.
        self.assertEqual(
            res["exportedRewrites"], [{"name": "nas.home", "answer": "192.168.1.20"}]
        )
        self.assertGreater(res["rewrite"]["s"], 14 * 60)
        self.assertEqual([res["ban"], res["unban"]], ["banned", "unbanned"])
        mac = "cc:50:e3:a1:3f:72"
        self.assertEqual(res["exportedDevices"][0], ["192.168.1.47"])
        self.assertEqual(
            res["exportedDevices"][1], [{"mac": mac, "ip": "192.168.1.47"}]
        )
        self.assertEqual(sorted(res["exportedDevices"][2]), ["mac", "name", "type"])
        self.assertEqual(res["set"], [200, 200, 400, 400, 400, 404])
        self.assertEqual(
            res["named"][0], "allowed,banned,blocked,ip,key,mac,name,seen,type"
        )
        self.assertEqual(res["named"][1:], ["Kitchen", "tv", "mac", True])
        self.assertEqual(res["devicesReset"], 409)
        src = (ROOT / "lib/core/family/services.cpp").read_text(encoding="utf-8")
        table = src[src.index("kServices[] = {") : src.index("static_assert(")]
        self.assertEqual(
            [(s["id"], s["name"]) for s in res["services"]],
            re.findall(r'\{"(\w+)", "([^"]+)"\},', table),
        )
        self.assertEqual(
            res["profileKeys"],
            [
                "clock,incomplete,limits,profiles,services,servicesChecked",
                "allow,bedtimes,block,devices,id,name,safeSearch,services,state,youtube",
            ],
        )
        self.assertEqual(res["whyService"][1:], ["blocked", "service", "", "none"])
        self.assertEqual(res["whyOther"][1:], ["forwarded", "none", "", None])
        self.assertEqual(res["whySafe"][1:], ["rewritten", "safe_search", "", "none"])
        self.assertEqual(
            res["whyOwnRewrite"][1:],
            ["rewritten", "rewrite", "www.google.com", "safe_search"],
        )
        self.assertEqual(res["whyRelay"][1:], ["blocked", "private_relay", "", None])
        self.assertEqual(
            res["whyOwnAllow"][1:],
            ["forwarded", "profile_allow", "wikipedia.org", "none"],
        )
        self.assertEqual(res["profilePause"][0], [200, "Kids has no internet: paused"])
        self.assertEqual(
            res["profilePause"][1][1:], ["blocked", "profile_pause", "", "none"]
        )
        self.assertEqual(res["profileOpen"], [200, "Kids has internet"])
        self.assertEqual(res["whyBedtime"][1:3], ["blocked", "bedtime"])
        self.assertEqual(res["endless"], {})
        self.assertEqual(res["profileErrors"], [409, 404, 409, 400, 400, 400, 409])
        self.assertEqual(res["profileNew"], [200, '{"id":2}'])
        self.assertEqual(res["moved"], [["192.168.1.12", 2], ["192.168.1.32", 1]])
        self.assertEqual(
            res["exportedProfile"],
            "allow,bedtimes,block,devices,name,safeSearch,services,youtube",
        )
        self.assertEqual(res["toEveryone"], "the device is at Everyone, without limits")
        self.assertEqual(
            res["removed"],
            [
                "Kids removed; 1 device is back at Everyone, without limits",
                "Guests removed",
            ],
        )
        self.assertEqual(res["family"], {"profiles": 0, "incomplete": False})
        self.assertEqual(res["source"], ["uploaded"] * 3 + ["url"] * 3)
        # As on the board: the time is checked before the URL is saved, "" = the default.
        self.assertEqual(res["badTime"], 400)
        self.assertEqual(
            res["afterBadTime"], ["https://example.org/b.bin", "03:00", "uploaded"]
        )
        self.assertEqual(res["defaultList"], [res["defaultUrl"], "02:30", "url"])
        self.assertEqual(res["sameDefault"], "uploaded")
        self.assertEqual(res["logKeys"], "available,level,more,newest,records,reset")
        self.assertEqual(res["logRow"], "ageMs,client,ms,name,outcome,qtype,rcode,seq")
        self.assertEqual(res["logRows"], 50)
        for k in ("Order", "Page", "Filter", "Since", "Anon", "Off", "Clear"):
            self.assertTrue(res["log" + k], "log" + k)
        self.assertEqual(res["logBad"], [400, 400, 400])
        self.assertEqual(res["logBadLevel"], 400)
        self.assertEqual(res["histKeys"][0], "hours,now,today,you")
        self.assertEqual(res["histKeys"][1], "devices,devicesOn,names,since,top")
        self.assertIn(
            res["histKeys"][2], ("b,ip,mac,n,name,type", "")
        )  # "": just after midnight
        for k in ("Hours", "Now", "Sorted", "Anon", "Off"):
            self.assertTrue(res["hist" + k], "hist" + k)
        self.assertEqual(res["loggedOutHistory"], 401)
        self.assertEqual(res["loggedOutLog"], 401)
        self.assertEqual(res["firmware"], 400)  # never pretends to flash
        self.assertTrue(res["rebootReset"])
        self.assertEqual(res["loggedOut"], 401)
        self.assertEqual(res["loggedOutLive"], 401)
        self.assertEqual(res["loggedOutSettings"], 401)
        self.assertEqual(res["login"], 200)
        self.assertTrue(res["back"])


if __name__ == "__main__":
    unittest.main()
