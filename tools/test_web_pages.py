"""Guards for the web pages (skill web-ui): the dashboard in src/web/page.h, the setup
portal in src/web/portal.cpp and the installer site in installer/.

They check the rules a browser won't flag until it is too late: the flash size budget,
no innerHTML, nothing loaded from other sites (the CSPs forbid it, and the setup portal
has no internet), and that the dashboard script at least parses.
"""

import ast
import json
import os
import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

from build_demo import inline_scripts
from minify_dashboard import minify_page, minify_js, minify_css, generate

ROOT = pathlib.Path(__file__).resolve().parent.parent
PAGE_BUDGET = 64 * 1024  # bytes of flash for the dashboard page


def dashboard() -> str:
    src = (ROOT / "src/web/page.h").read_text(encoding="utf-8")
    m = re.search(r'R"HTML\((.*)\)HTML"', src, re.S)
    assert m, "kPage raw string not found"
    return m.group(1)


def portal_head() -> str:
    src = (ROOT / "src/web/portal.cpp").read_text(encoding="utf-8")
    block = src[src.index("kHead[] PROGMEM") : src.index("const char kLock")]
    return "".join(
        ast.literal_eval('"' + s + '"')
        for s in re.findall(r'"((?:[^"\\]|\\.)*)"', block)
    )


def external_loads(html: str) -> list:
    """src/href/url() references that would make the browser load another site."""
    refs = re.findall(
        r"""(?:\bsrc\s*=\s*|<link[^>]*href\s*=\s*|url\()\s*["']?(https?:)?//""",
        html,
        re.I,
    )
    return refs


class DashboardPageTest(unittest.TestCase):
    def setUp(self):
        self.html = dashboard()

    def test_fits_budget(self):
        self.assertLess(len(self.html.encode()), PAGE_BUDGET)

    def test_compacted_dashboard(self):
        compact = minify_page(self.html)
        self.assertLess(len(compact.encode()), len(self.html.encode()))
        self.assertLess(len(compact.encode()), PAGE_BUDGET)
        self.assertEqual(minify_page(compact), compact)
        self.assertEqual(external_loads(compact), [])
        for literal in (
            "<dialog",
            "aria-labelledby=pTitle",
            "role=status",
            "autocomplete=new-password",
        ):
            self.assertIn(literal, compact)
        self.assertNotIn("innerHTML", compact)

    def test_compactor_preserves_literals(self):
        js = "  const TZ=`first\n second`;\n  // comment\n  const x=/a b/;\n  return\n  x;"
        self.assertIn("first\n second", minify_js(js))
        self.assertIn("return\nx;", minify_js(js))
        self.assertIn("/a b/", minify_js(js))
        unknown = "  const msg=`a\n b`;"
        self.assertEqual(minify_js(unknown), unknown)
        self.assertIn('"a  b"', minify_css('p { content: "a  b"; }'))
        self.assertIn("calc(1px + 2px)", minify_css("p { width: calc(1px + 2px); }"))
        self.assertIn("<pre>  a\n b</pre>", minify_page("<pre>  a\n b</pre>"))

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_compact_script_parses(self):
        script = inline_scripts(minify_page(self.html))[0]
        result = subprocess.run(
            ["node", "--check"], input=script, text=True, capture_output=True
        )
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_generated_header_matches_compacted_page(self):
        with tempfile.TemporaryDirectory() as tmp:
            header = pathlib.Path(tmp) / "page_min.h"
            generate(header)
            self.assertIn(
                'R"HTML(' + minify_page(self.html) + ')HTML"', header.read_text()
            )

    def test_polished_settings_layout_and_copy(self):
        settings = self.html.split("<form id=cfg class=grid>", 1)[1].split(
            "</form>", 1
        )[0]
        self.assertEqual(len(re.findall(r"<fieldset[^>]*><legend>", settings)), 5)
        self.assertIn("h3,legend{font-size:13px", self.html)
        self.assertIn(".card,fieldset{", self.html)
        self.assertIn("legend{float:left;width:100%;padding:0}", self.html)
        self.assertIn("id=deviceMac readonly", settings)
        self.assertIn("type=button id=copyMac disabled", settings)
        self.assertIn("https://www.rfc-editor.org/rfc/rfc8467", settings)
        self.assertIn("device’s configured time zone", self.html)
        self.assertIn("multiple devices downloading updates simultaneously", self.html)
        self.assertIn("Download backup", self.html)
        self.assertIn("Restore backup", self.html)
        self.assertIn("15\u00a0minutes", self.html)
        self.assertNotIn("8 MB", self.html)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_password_confirmation_is_required_before_post(self):
        handler = self.html[
            self.html.index("const pDialog=") : self.html.index("annotateStatic();")
        ]
        js = (
            r"""
        const assert = require('node:assert/strict');
        const fields = Object.fromEntries(
          ['pCur','pNew','pRepeat','pError','pConfirm','pCancel','pSave','pDialog',
           'pConfirmForm','toast'].map(id=>[id,{value:'',hidden:true,focus(){},select(){}}]));
        const $ = id=>fields[id], calls=[], toast=()=>{};
        fields.pDialog.showModal=function(){this.open=true};
        fields.pDialog.close=function(){this.open=false;this.onclose()};
        let success=true;
        const api=async (path,data)=>{calls.push({path,data});return success};
        """
            + re.search(r"^function submit\(.*$", self.html, re.M).group(0)
            + "\n"
            + handler
            + r"""
        (async()=>{
          const e={preventDefault(){}};
          fields.pCur.value='current-test';
          fields.pNew.value='replacement-test';
          fields.pSave.onclick();
          assert(fields.pDialog.open);
          assert.equal(calls.length,0);
          fields.pRepeat.value='not-the-same';
          await fields.pConfirmForm.onsubmit(e);
          assert.equal(fields.pError.hidden,false);
          assert.equal(calls.length,0);
          fields.pCancel.onclick();
          assert.equal(fields.pDialog.open,false);
          for(const id of ['pCur','pNew','pRepeat'])assert.equal(fields[id].value,'');
          assert.equal(calls.length,0);
          fields.pCur.value='current-test';fields.pNew.value='replacement-test';
          fields.pSave.onclick();fields.pRepeat.value='replacement-test';
          success=false;fields.toast.textContent='Current password is wrong';
          await fields.pConfirmForm.onsubmit(e);
          assert(fields.pDialog.open);
          assert.equal(fields.pError.textContent,'Current password is wrong');
          assert.equal(fields.pConfirm.disabled,false);
          success=true;
          await fields.pConfirmForm.onsubmit(e);
          assert.equal(calls.length,2);
          assert.deepEqual(calls[1],{path:'/api/password',data:{
            current:'current-test',next:'replacement-test'}});
          assert.equal(fields.pDialog.open,false);
          for(const id of ['pCur','pNew','pRepeat'])assert.equal(fields[id].value,'');
        })().catch(e=>{console.error(e);process.exitCode=1});
        """
        )
        r = subprocess.run(["node", "-e", js], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_measurement_abbreviations_and_nonbreaking_space(self):
        helper = self.html[
            self.html.index("function el(") : self.html.index("function pct(")
        ]
        js = (
            r"""
        const assert=require('node:assert/strict');
        const node=tag=>({tag,children:[],append(...items){this.children.push(...items)}});
        const document={createElement:node,createDocumentFragment:()=>node('fragment')};
        """
            + helper
            + r"""
        const display = text=>annotated(text).children.map(
          n=>typeof n==='string'?n:n.textContent).join('');
        const labels = text=>annotated(text).children.filter(n=>n.tag==='abbr')
          .map(n=>[n.textContent,n.title]);
        assert.equal(display('34.9 °C, −61 dBm, 160 MHz, 100 B, 5%'),
          '34.9\u00a0°C, −61\u00a0dBm, 160\u00a0MHz, 100\u00a0B, 5\u00a0%');
        assert.equal(display(uptimeText('0d 2h 15m')),'0\u00a0d 2\u00a0h 15\u00a0min');
        assert.equal(mib(4*1048576),'4.0\u00a0MiB');
        assert.deepEqual(labels('10 MB and 10 Mb'),[['MB','megabytes'],['Mb','megabits']]);
        assert.deepEqual(labels('DNSSEC, DHCP, MAC, PSRAM'),
          [['DNSSEC','DNS Security Extensions'],['DHCP','Dynamic Host Configuration Protocol'],
          ['MAC','Media Access Control'],['PSRAM','Pseudo-static random-access memory']]);
        assert.equal(display('<img src=x>'),'<img src=x>');
        """
        )
        r = subprocess.run(["node", "-e", js], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_mac_address_is_read_only_and_not_sent_in_settings(self):
        update = self.html[
            self.html.index("const mac=/") : self.html.index("document.title=")
        ]
        js = (
            r"""
        const assert=require('node:assert/strict');
        const fields={deviceMac:{value:''},copyMac:{}}, $=id=>fields[id];
        function update(s){"""
            + update
            + r"""}
        update({mac:'02:00:00:00:01:53'});
        assert.equal(fields.deviceMac.value,'02:00:00:00:01:53');
        assert.equal(fields.copyMac.disabled,false);
        for(const mac of [undefined,'00:00:00:00:00:00','bad']){
          update({mac});assert.equal(fields.deviceMac.value,'');
          assert.equal(fields.copyMac.disabled,true);
        }
        """
        )
        r = subprocess.run(["node", "-e", js], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        src = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
        stats = src.split("void Dashboard::handleStats()", 1)[1].split(
            "void Dashboard::handleStatsSettings()", 1
        )[0]
        self.assertIn("guard(Access::kRead)", stats)
        self.assertIn("q(WiFi.macAddress())", stats)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_shared_rendering_helpers_preserve_text_and_stable_nodes(self):
        helpers = self.html[
            self.html.index("function el(") : self.html.index("const themes=")
        ]
        clients = self.html[
            self.html.index("const ipNum=") : self.html.index("function left(")
        ]
        js = (
            r"""
        const assert = require('node:assert/strict');
        const node = tag => ({
          tag, children: [], style:{}, replacements:0,
          append(...items){this.children.push(...items)},
          replaceChildren(...items){this.children=items;this.replacements++}
        });
        const tb=node('tbody'), fields={clientT:{tBodies:[tb]},cFilter:{value:''}};
        const $ = id=>fields[id];
        const document={createElement:node,createDocumentFragment:()=>node('fragment')};
        let last={clients:[]};
        """
            + helpers
            + clients
            + r"""
        const e=node('span');
        setRich(e,'32 °C');const first=e.children[0];
        setRich(e,'32 °C');assert.equal(e.children[0],first);
        setRich(e,'33 °C');assert.equal(e.replacements,2);
        const unsafe='<img src=x>';
        const b=badge('is-good',unsafe);
        assert.equal(b.children[1].children[0].children.join(''),unsafe);
        const op=option('03');assert.equal(op.value,'03');
        assert.equal(option('Custom','').value,'');
        renderClients();assert.equal(tb.children[0].children[0].colSpan,6);
        last.clients=[{ip:'192.168.1.2',mac:'aa:bb:cc:dd:ee:ff',allowed:2,blocked:1,banned:false}];
        renderClients();const tr=tb.children[0];assert.equal(tr.children.length,6);
        last.clients=last.clients.map(c=>({...c}));
        renderClients();assert.equal(tb.children[0],tr);
        last.clients=[{...last.clients[0],blocked:2}];renderClients();
        assert.notEqual(tb.children[0],tr);
        fields.cFilter.value='no match';renderClients();
        assert.equal(tb.children[0].children[0].textContent,'No matching clients');
        """
        )
        r = subprocess.run(["node", "-e", js], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)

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
        self.assertIn("writeRules(", settings)
        self.assertIn("writeBlocklistSettings(", settings)
        self.assertNotIn("ctx_.dns->", settings)
        self.assertNotIn("ctx_.clients->", settings)
        self.assertNotIn("ctx_.rewrites->", settings)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_blocklist_save_and_import_clear_edits_before_refresh(self):
        api = self.html[
            self.html.index("async function api(") : self.html.index("// Login:")
        ]
        imp = self.html[
            self.html.index("function fileBody(") : self.html.index("let cfgLoaded=")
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
            + re.search(r"^function submit\(.*$", self.html, re.M).group(0)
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

    def test_page_csp(self):
        for d in (
            "frame-ancestors 'none'",
            "base-uri 'none'",
            "form-action 'self'",
            "object-src 'none'",
        ):
            self.assertIn(d, self.src)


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
    def test_works_offline_without_script(self):
        head = portal_head()
        self.assertIn("<meta name=viewport", head)
        # iOS opens captive portals in a mini-browser: plain HTML forms, no script tags.
        self.assertNotIn("<script", head)
        self.assertEqual(external_loads(head), [])

    def test_two_step_join_asks_for_the_password(self):
        # Regressions: a hidden SSID typed under "Other" was saved as a preselected
        # network, and a secured network could be saved without a password (it never
        # joined and took DNS down). Networks are now buttons that open a join page,
        # which asks for the password, and the board checks it before saving.
        src = (ROOT / "src/web/portal.cpp").read_text(encoding="utf-8")
        loop = src[src.index('portalNetworks = "";') : src.index("uint8_t mac[6];")]
        self.assertNotIn("checked", loop)
        self.assertIn("<button class=net name=s", loop)
        self.assertIn('server.on("/join"', src)
        self.assertIn('" required minlength=8"', src)
        save = src[src.index('server.on("/wifisave"') :]
        self.assertLess(
            save.index("util::checkCredentials"), save.index("pendingPass = pw")
        )

    def test_first_password_step(self):
        src = (ROOT / "src/web/portal.cpp").read_text(encoding="utf-8")
        # Offered only while the store allows it, never on a configured board.
        save = src[src.index('server.on("/wifisave"') :]
        self.assertIn("if (passwords.canSetInitial())", save)
        # Typed twice (no JavaScript to show it), checked before anything is saved.
        step = src[src.index('server.on("/password", HTTP_POST') :]
        self.assertLess(
            step.index('server.arg("k") != pendingToken'),
            step.index("passwords.setInitial("),
        )
        self.assertLess(step.index("don't match"), step.index("passwords.setInitial("))
        self.assertLess(step.index("passwords.setInitial("), step.index("finish();"))
        page = src[src.index("String passwordPage(") : src.index("runSetupPortal(")]
        self.assertNotIn("<script", page)
        self.assertNotIn("onclick", page)
        # The password is final once Wi-Fi has joined.
        main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        self.assertLess(
            main.index("web::connectWifi("), main.index("gPasswords->lockInitial()")
        )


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
  out.live = !!live.dns && !!live.clients && !!live.rewrites && !('rules' in live) &&
    !('restart' in live) && !('updateUrl' in live) && !('url' in live.blocklist) &&
    !('time' in live.blocklist) && Number.isInteger(live.uptimeSec);
  const settings = await get('/api/stats/settings');
  out.settings = Object.keys(settings).every(k => ['updateUrl', 'restart', 'blocklist', 'rules'].includes(k))
    && settings.updateUrl === s0.updateUrl && JSON.stringify(settings.rules) === JSON.stringify(s0.rules)
    && settings.blocklist.url === s0.blocklist.url && settings.blocklist.time === s0.blocklist.time
    && Object.keys(settings.blocklist).length === 2;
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
  await post('/api/rewrites/add', {d: 'printer.home', t: '192.168.1.60', m: 15});
  out.rewrite = (await get('/api/stats')).rewrites.items.find(r => r.d === 'printer.home');
  out.ban = (await post('/api/clients/ban', {ip: '192.168.1.10'}))[1];
  out.firmware = (await post('/api/firmware'))[0];
  await post('/api/reboot');
  out.rebootReset = (await get('/api/stats')).dns.queries < s0.dns.queries;
  await post('/api/logout');
  out.loggedOut = await get('/api/stats');
  out.loggedOutLive = await get('/api/stats?view=live');
  out.loggedOutSettings = await get('/api/stats/settings');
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
        page_script = inline_scripts(minify_page(dashboard()))[0]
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
        self.assertEqual(res["rewrite"]["k"], "ipv4")
        self.assertGreater(res["rewrite"]["s"], 14 * 60)
        self.assertEqual(res["ban"], "banned")
        self.assertEqual(res["firmware"], 400)  # never pretends to flash
        self.assertTrue(res["rebootReset"])
        self.assertEqual(res["loggedOut"], 401)
        self.assertEqual(res["loggedOutLive"], 401)
        self.assertEqual(res["loggedOutSettings"], 401)
        self.assertEqual(res["login"], 200)
        self.assertTrue(res["back"])


if __name__ == "__main__":
    unittest.main()
