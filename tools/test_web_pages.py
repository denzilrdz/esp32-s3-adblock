"""Guards for the web pages (skill web-ui): the dashboard in src/web/page/, the setup
portal in lib/core/portal and src/web/portal.cpp, and the installer site in installer/.
What the script of the dashboard does is tested in test_dashboard_script.py.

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
import unittest.mock

import mdns_wrap
from web_page import (
    FONT,
    HELP,
    PAGE,
    SCRIPT,
    app_script,
    compress,
    dashboard,
    font_name,
    help_page,
    inline_scripts,
    script_name,
    script_sources,
    small_script,
    small_style,
    write_header,
)

ROOT = pathlib.Path(__file__).resolve().parent.parent
# Bytes of flash and of every visit: the page is stored and sent gzipped.
PAGE_GZ_BUDGET = 12 * 1024
SCRIPT_GZ_BUDGET = 80 * 1024  # sent once per browser and firmware version
RAW_BUDGET = 256 * 1024  # both, as the browser parses them; stops growth nobody notices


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
        script = header_bytes(first, "kScriptGz")
        self.assertEqual(gzip.decompress(script), app_script().encode())
        self.assertEqual(data[:4], b"\x1f\x8b\x08\x00")  # no file name (flags 0)
        self.assertEqual(data[4:8], bytes(4))  # mtime 0
        self.assertEqual(data[8], 2)  # level 9

    def test_header_is_rewritten_only_when_the_page_changes(self):
        with tempfile.TemporaryDirectory() as d:
            path = pathlib.Path(d) / "page_gz.h"
            write_header(path, "<p>one</p>", "1", b"font")
            os.utime(path, (1, 1))
            write_header(path, "<p>one</p>", "1", b"font")
            self.assertEqual(path.stat().st_mtime, 1)
            write_header(path, "<p>two</p>", "1", b"font")
            self.assertNotEqual(path.stat().st_mtime, 1)
            data = header_bytes(path.read_text(encoding="utf-8"))
            self.assertEqual(gzip.decompress(data), b"<p>two</p>")
            os.utime(path, (1, 1))
            write_header(path, "<p>two</p>", "2", b"font")
            self.assertNotEqual(path.stat().st_mtime, 1)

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

    def test_script_is_its_own_file_that_browsers_keep(self):
        with tempfile.TemporaryDirectory() as d:
            text = self.build(pathlib.Path(d)).read_text(encoding="utf-8")
        path = re.search(r'kScriptPath = "([^"]*)"', text).group(1)
        self.assertEqual(path, "/" + script_name(app_script()))
        self.assertNotEqual(script_name("a"), script_name("b"))
        # The page asks for this one, with the only thing that may load a script.
        self.assertEqual(dashboard().count(f'"{path}"'), 1)
        self.assertEqual(dashboard().count('createElement("script")'), 1)
        self.assertNotIn('createElement("script")', app_script())
        # Another device can have used this address before and left a script of its own in the
        # browser's cache for years: only the one that was built may run.
        digest = hashlib.sha256(app_script().encode()).digest()
        integrity = "sha256-" + base64.b64encode(digest).decode()
        self.assertEqual(dashboard().count(f's.integrity="{integrity}"'), 1)
        cpp = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
        body = cpp[cpp.index("route(kScriptPath, HTTP_GET") :]
        body = body[: body.index("\n  });")]
        self.assertIn("if (!guard(Access::kPublic)) return;", body)  # the Host check
        self.assertIn("sendVersionedHeaders();", body)  # kept for a year
        self.assertIn('sendHeader("Content-Encoding", "gzip")', body)
        self.assertIn(
            "sendBody(reinterpret_cast<const char*>(kScriptGz), sizeof(kScriptGz)", body
        )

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
        self.assertIn("sendVersionedHeaders();", body)  # kept for a year
        self.assertIn(
            "sendBody(reinterpret_cast<const char*>(kFont), sizeof(kFont)", body
        )
        # The licence asks to be kept with the font.
        licence = (FONT.parent / "OFL.txt").read_text(encoding="utf-8")
        self.assertIn("Copyright 2021 The Outfit Project Authors", licence)
        self.assertIn("SIL OPEN FONT LICENSE Version 1.1", licence)

    def test_browsers_without_light_dark_get_plain_colours(self):
        css = "".join(re.findall(r"<style>(.*?)</style>", dashboard(), re.S))
        new, old = css.split("@supports not (color:light-dark(#000,#fff)){")
        self.assertNotIn("light-dark(", old)
        auto = old.index("@media (prefers-color-scheme:light){")
        chosen = old.index(":where([data-theme=light])")
        dark, light, auto = old[:chosen], old[chosen:auto], old[auto:]
        # Every colour of every accent, in the order of the original: dark, light, by the device.
        accents = re.findall(r'(:root(?:\[data-pal="p\d"\])?)\{(--a1:[^}]*)\}', new)
        self.assertEqual(len(accents), 6)
        for selector, body in accents:
            pairs = re.findall(r"(--[\w]+):light-dark\((#\w+),(#\w+)\)", body)
            self.assertGreater(len(pairs), 5)
            for part, theme, half in (
                (dark, "", 2),
                (light, ":where([data-theme=light])", 1),
                (auto, ":where([data-theme=auto])", 1),
            ):
                rule = selector.replace(":root", ":root" + theme) + "{"
                rules = [
                    x[: x.index("}")]
                    for x in part.split(rule)[1:]
                    if x.startswith(("--a", "--g"))
                ]
                self.assertEqual(len(rules), 1, rule)
                for p in pairs:
                    self.assertIn(f"{p[0]}:{p[half]}", rules[0].split(";"))
        self.assertEqual(old.count("{") + 1, old.count("}"))
        # A list in brackets is one selector, and <html> itself carries the choice.
        self.assertNotRegex(old, r":not\([^)]*:where")
        self.assertNotRegex(old, r"\] html\{")

    def test_one_unknown_selector_does_not_take_others_with_it(self):
        # A browser that doesn't know one selector of a list drops the whole rule. The parts of
        # a customizable select are new; without this, reduced motion was off in Safari and Firefox.
        css = "".join(re.findall(r"<style>(.*?)</style>", dashboard(), re.S))
        while (at := css.find("@supports (appearance:")) >= 0:
            end, depth = css.index("{", at) + 1, 1
            while depth:
                depth += {"{": 1, "}": -1}.get(css[end], 0)
                end += 1
            css = css[:at] + css[end:]  # in there every browser knows them
        for selector in re.findall(r"([^{};]+)\{", css):
            if re.search(r"::(picker|checkmark)", selector):
                self.assertNotIn(",", selector)
        reduced = css[css.index("@media (prefers-reduced-motion:") :]
        self.assertIn(
            "*,::before,::after,::backdrop{transition:none !important", reduced
        )

    def test_other_sites_cannot_load_script_or_font(self):
        cpp = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
        for path in ("kScriptPath", "kFontPath"):
            body = cpp[cpp.index(f"route({path}, HTTP_GET") :]
            body = body[: body.index("\n  });")]
            self.assertIn("sendVersionedHeaders();", body)
        body = cpp[cpp.index("void Dashboard::sendVersionedHeaders()") :]
        body = body[: body.index("\n}\n")]
        for name, value in (
            ("Cache-Control", "public, max-age=31536000, immutable"),
            ("Cross-Origin-Resource-Policy", "same-origin"),
            ("X-Content-Type-Options", "nosniff"),
        ):
            self.assertIn(f'sendHeader("{name}", "{value}");', body)
        # A missing file answers alike, or a site could try the names of known versions.
        body = cpp[cpp.index("route(nullptr, HTTP_ANY") :]
        body = body[: body.index("\n  });")]
        self.assertLess(
            body.index('sendHeader("Cross-Origin-Resource-Policy", "same-origin");'),
            body.index("sendText(404"),
        )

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
        self.app = app_script()
        self.all = self.html + self.app

    def test_the_hatch_of_a_day_lies_over_its_column(self):
        # Behind it, it can't be seen on the tallest day.
        rule = re.search(r"\.bars \.hatch::?before\{([^}]*)\}", self.html).group(1)
        self.assertRegex(rule, r"z-index:1(;|$)")
        self.assertIn("repeating-linear-gradient", rule)

    def test_fits_budgets(self):
        page, script = self.html.encode(), self.app.encode()
        self.assertLessEqual(len(page) + len(script), RAW_BUDGET)
        self.assertLessEqual(len(compress(page)), PAGE_GZ_BUDGET)
        self.assertLessEqual(len(compress(script)), SCRIPT_GZ_BUDGET)

    def test_is_made_of_every_source_file(self):
        names = {f.stem for f in PAGE.glob("*.js")}
        self.assertEqual(names, {"head", "load", *SCRIPT})
        self.assertNotIn("{{", self.html)
        self.assertNotRegex(self.html, r"// \w+\.js|/\*")

    def test_text_never_becomes_markup_or_code(self):
        for word in (
            "innerHTML",
            "outerHTML",
            "insertAdjacentHTML",
            "setHTML",
            "document.write",
            "createContextualFragment",
            "DOMParser",
            "srcdoc",
            "javascript:",
        ):
            self.assertNotIn(word, self.all)
        self.assertNotRegex(self.all, r"\beval\(|\bFunction\(|\bimport\(")
        self.assertNotRegex(self.all, r"set(Timeout|Interval)\(\s*[\"'`]")

    def test_loads_nothing_from_other_sites(self):
        self.assertEqual(external_loads(self.html), [])
        self.assertNotIn("<link", self.html)
        # Its own API, update.json with the file it names, lists.json, changes.json, and the check's one-time names, which
        # get nothing but the name: no path, cookies, referrer or anything about this browser.
        calls = re.findall(r"\bfetch\((.{0,60})", self.app)
        for c in calls:
            self.assertRegex(
                c,
                r'^(path,|"/api/|S\.updateUrl\+"(?:update|lists|changes)\.json"|new URL\(want\.|'
                r'"http://"\+n\+"/",\{mode:"no-cors",credentials:"omit",referrerP)',
            )
        self.assertEqual(len(calls), 7)
        self.assertNotRegex(self.all, r"WebSocket|EventSource|sendBeacon")

    def test_every_change_goes_through_post(self):
        # post() is the only place that POSTs, and it always adds the CSRF header.
        self.assertEqual(self.all.count("XMLHttpRequest("), 1)
        self.assertEqual(self.all.count('.open("POST"'), 1)
        self.assertNotRegex(self.all, r"method\s*:|\.submit\(|requestSubmit")
        body = self.app[self.app.index("function post(") :]
        body = body[: body.index("x.send(")]
        self.assertIn('x.setRequestHeader("X-Requested-With","adblock")', body)

    def test_light_and_dark(self):
        self.assertIn("light-dark(", self.html)
        self.assertIn(':root[data-theme="light"]{color-scheme:light}', self.html)
        self.assertIn(':root[data-theme="auto"]{color-scheme:light dark}', self.html)
        self.assertIn("prefers-reduced-motion", self.html)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_scripts_parse(self):
        scripts = inline_scripts(self.html)
        self.assertEqual(len(scripts), 2)
        for script in (*scripts, self.app):
            with tempfile.TemporaryDirectory() as d:
                f = pathlib.Path(d) / "page.js"
                f.write_text(script, encoding="utf-8")
                r = subprocess.run(
                    ["node", "--check", str(f)], capture_output=True, text=True
                )
                self.assertEqual(r.returncode, 0, r.stderr)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_making_it_small_changes_nothing(self):
        script = r"""
// a comment with 'quotes' and `ticks`
const a = "two  spaces // no comment", b = 'it\'s /* none */', re = /[/"'] +\/\/x/g; /* gone */
const t = `line  one // kept
  ${[1, 2].map((x) => `<${x + 1}>`).join("  ")} two`;
let n = 8 / 2 / 2, i = 1;
const list = [1, 2,], holes = [, ,].length + [1, , ].length, sum = ((a, b,) => { return a + b; })(1, 2,), o = {a: 1,};
const c = n - -i, d = n + +i, e = typeof a, f = (x) => { return x; };
console.log(JSON.stringify([a, b, re.source, re.flags, t, n, c, d, e, f(1), list, holes, sum, o, ",)", ";}", "a  // b".replace(/ +\/\/ /, "-")]));
"""
        small = small_script(script)
        self.assertLess(len(small), len(script) - 60)
        self.assertNotIn("gone", small)
        out = [
            subprocess.run(["node", "-e", x], capture_output=True, text=True)
            for x in (script, small)
        ]
        self.assertEqual(out[0].returncode, 0, out[0].stderr)
        self.assertEqual(out[1].returncode, 0, out[1].stderr + small)
        self.assertEqual(out[0].stdout, out[1].stdout)
        self.assertNotRegex(small, r"sum=\(\(a,b,\)|a\+b;\}|,2,\]|1,\}")
        self.assertIn('",)",";}"', small)
        css = small_style('a  >  b { content: "x  /* y */"; width: calc(1px + 2px); }')
        self.assertIn('"x  /* y */"', css)
        self.assertIn("calc(1px + 2px)", css)
        self.assertEqual(small_style('a { b: "x" ; /* " */ c: d; }'), 'a{b:"x";c:d}')
        self.assertEqual(
            small_style('a { b: 0.5 -0.25s 10.5px 0 "0.5"; }'),
            'a{b:.5 -.25s 10.5px 0 "0.5"}',
        )

    def test_a_permanent_rewrite_is_told_from_a_waiting_one(self):
        # "s":0 alone is not enough: a restored one that waits for the clock has it too.
        # What the page makes of it: test_dashboard_script.py.
        self.assertIn(
            '<< r.secondsLeft << ",\\"wait\\":" << b(r.pending)',
            (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8"),
        )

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

    def test_a_reload_does_not_flash_another_screen(self):
        # Nothing is drawn before the first answer, or "Connecting" (it looks like the login) flashes up.
        main = (PAGE / "main.js").read_text(encoding="utf-8")
        end = main[main.index("if (POP) document.body.append(menu);") :]
        self.assertNotRegex(end, r"(?m)^draw\(\)")
        self.assertIn('setTimeout(() => st.ph === "conn" && draw(), 1000);', end)

    def test_no_function_name_is_used_twice(self):
        # The files become one script, where the later function silently wins. The menu for the
        # colours opened in the corner because another file also had a place().
        names = []
        for f in sorted(PAGE.glob("*.js")):
            names += re.findall(
                r"^(?:async )?function\*? ?([\w$]+)",
                f.read_text(encoding="utf-8"),
                re.M,
            )
        self.assertGreater(len(names), 100)
        self.assertEqual(sorted({n for n in names if names.count(n) > 1}), [])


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
        health = self.src[
            self.src.index("diag::HealthInput Dashboard::healthInput()") :
        ]
        health = health[: health.index("return in;")]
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

    def test_the_scheduled_restart_waits_for_every_upload(self):
        # A list or a settings file was cut off, or a settings import stopped halfway.
        for fn in ("handleListUpload", "handleFirmwareUpload", "handleImportUpload"):
            body = self.src[self.src.index(f"void Dashboard::{fn}()") :]
            body = body[: body.index("\n}\n")]
            # Only once the login was checked: nobody else can put the restart off.
            self.assertLess(
                body.index("rejectUpload(c);"),
                body.index("uploading_.store(true);"),
                fn,
            )
        main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        # Cleared in one place, however the request ended, and after its last handler.
        self.assertRegex(
            main, r"gServer\.handleClient\(\);\s+gDashboard->requestEnded\(\);"
        )
        restart = main[main.index("void maybeScheduledReboot()") :]
        restart = restart[: restart.index("\n}\n")]
        # Still due() for the rest of its hour: not marked as done.
        self.assertRegex(
            restart,
            r"if \(Update\.isRunning\(\) \|\| gDashboard->uploading\(\)\) return;",
        )
        self.assertLess(restart.index("uploading()"), restart.index("markRebooting()"))

    def test_the_uptime_does_not_start_again_after_49_days(self):
        # millis() has 32 bits; the page also takes a smaller number for a restart.
        self.assertNotRegex(self.src, r"millis\(\) / 1000")
        self.assertEqual(self.src.count("ctx_.clock->monotonicMs() / 1000"), 1)

    def test_a_list_read_from_flash_is_reported_once_it_stays_there(self):
        # Every update passes through the file for a moment, which isn't worth a warning.
        manager = (ROOT / "src/app/blocklist_manager.cpp").read_text(encoding="utf-8")
        install = manager[manager.index("bool BlocklistManager::install(") :]
        self.assertRegex(
            install[: install.index("\n}\n")],
            r"loading_\.store\(true\);\s+const bool ok = load\(path, h\);\s+loading_\.store\(false\);\s+return ok;",
        )
        # Under the lock that publish() takes: read before it, one answer could still say "on flash".
        report = manager[manager.index("BlocklistHealth BlocklistManager::health()") :]
        report = report[: report.index("\n}\n")]
        self.assertLess(
            report.index("LockGuard g(stateMutex_);"),
            report.index("h.loading = loading_.load();"),
        )
        health = self.src[
            self.src.index("diag::HealthInput Dashboard::healthInput()") :
        ]
        health = health[: health.index("return in;")]
        self.assertIn("in.inMemory = bl.inMemory;", health)
        self.assertIn("in.listLoading = bl.loading;", health)

    def test_damaged_bans_and_redirects_are_reported(self):
        # A paused device was online again after a damaged file, and nothing said so.
        stats = self.src[self.src.index("void Dashboard::handleStats()") :]
        stats = stats[: stats.index("\n}\n")]
        self.assertRegex(  # outside "if (!live)", like its neighbour
            stats,
            r'\n  j << "\],\\"devicesIncomplete\\":" << b\([^;]*namesIncomplete\(\)\)'
            r'\s+<< ",\\"bansIncomplete\\":" << b\(ctx_\.clients->devices\(\)\.bansIncomplete\(\)\)',
        )
        health = self.src[
            self.src.index("diag::HealthInput Dashboard::healthInput()") :
        ]
        health = health[: health.index("return in;")]
        for line in (
            "in.bansIncomplete = ctx_.clients->devices().bansIncomplete();",
            "in.rewritesIncomplete = ctx_.rewrites && ctx_.rewrites->incomplete();",
        ):
            self.assertIn(line, health)
        for path, bans in (("devices", "false"), ("bans", "true")):
            self.assertIn(
                f'route("/api/{path}/reset", HTTP_POST, [this]() {{ handleDevicesReset({bans}); }});',
                self.src,
            )
        reset = self.src[self.src.index("void Dashboard::handleDevicesReset(") :]
        reset = reset[: reset.index("\n}\n")]
        self.assertIn('what = bans ? "bans" : "device names";', reset)
        self.assertIn("startAgain(bans, readable)", reset)
        policy = (ROOT / "src/app/app_policy.h").read_text(encoding="utf-8")
        self.assertIn(
            "whyBansIncomplete() override { return clients_.devices().bansIncomplete(); }",
            policy,
        )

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

    def test_without_storage_update_now_is_refused(self):
        at = self.src.index('route("/api/blocklist/update", HTTP_POST,')
        body = self.src[at : self.src.index("requestUpdate();", at)]
        self.assertRegex(
            body,
            r"if \(!storageOk\(\)\) \{\s+sendText\(507, kNoStorage\);\s+return;\s+\}\s+ctx_",
        )

    def test_the_page_knows_the_old_default_list(self):
        old = re.search(
            r'kLegacyBlocklistUrl\[\] =\s+"([^"]+)";',
            (ROOT / "lib/core/config/backup.h").read_text(encoding="utf-8"),
        )
        page = (ROOT / "src/web/page/settings.js").read_text(encoding="utf-8")
        self.assertRegex(page, r"const OLDLIST =\s+" + re.escape(f'"{old.group(1)}";'))

    def test_without_storage_refused_changes_say_so(self):
        def body(sig):
            b = self.src[self.src.index(sig) :]
            return b[: b.index("\n}\n")]

        rewrite = body("void Dashboard::handleRewrite(bool add)")
        self.assertRegex(
            rewrite,
            r"if \(st == rules::RewriteStatus::kNotLoaded && !storageOk\(\)\) msg = kNoStorage;",
        )
        self.assertIn(
            "case DeviceStatus::kNotLoaded: text = storage ? kDevicesNotLoaded : kNoStorage;",
            body("int deviceError("),
        )
        for sig, work in (
            ("void Dashboard::handleRewritesReset()", "startAgain()"),
            ("void Dashboard::handleRulesLoad()", "reloadRules("),
            ("void Dashboard::handleDevicesReset(bool bans)", "startAgain("),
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
        # Working storage is never erased, whoever asks.
        self.assertRegex(
            body, r'if \(storageOk\(\)\) \{\s+sendText\(409, "[^"]+"\);\s+return;\s+\}'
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

        def body(sig, src=self.src):
            text = src[src.index(sig) :]
            return text[: text.index("\n}\n")]

        self.assertRegex(
            body("int Dashboard::ruleAnswer("),
            r"RuleStatus::kNotSaved: msg = kNotSaved; return 507;",
        )
        # Its code reaches the browser from the dashboard's own route...
        add = body("int Dashboard::addAllowRule(")
        self.assertIn("const int code = ruleAnswer(st, seconds != 0, true, msg);", add)
        self.assertIn("if (code != 200) return code;", add)
        rule = body("void Dashboard::handleRule(bool add)")
        self.assertIn("code = addAllowRule(d, seconds, client, msg);", rule)
        self.assertRegex(rule, r"code = ruleAnswer\(add \? ")
        self.assertTrue(rule.endswith("sendText(code, msg);"))
        # ...and from the answer to a request, which then stays open.
        help_src = (ROOT / "src/web/dashboard_help.cpp").read_text(encoding="utf-8")
        answer = body("void Dashboard::handleHelpAnswer()", help_src)
        # (test_help: any status but 200 leaves it waiting, and the words are these).
        self.assertIn("return d.addAllowRule(name, seconds, ip, text);", answer)
        self.assertRegex(
            answer,
            r"out = d\.ctx_\.blocklist->completeRules\(false, why\);\s+"
            r"return out \? 200 : d\.ruleAnswer\(why, false, true, text\);",
        )
        self.assertRegex(answer, r"sendText\(r\.code, rules\.text \+ r\.text\);$")
        errors = self.src[self.src.index("int deviceError(") :]
        errors = errors[: errors.index("\n}\n")]
        self.assertIn("default: text = kNotSaved; return 507;", errors)
        for fn in ("handleBan()", "handleDevice()", "handleDevicesReset(bool bans)"):
            body = self.src[self.src.index(f"void Dashboard::{fn} {{") :]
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
        self.assertRegex(
            body,
            r"if \(b\.hasBlocklistUrl\)[^\n]*\s+part\(\"blocklist URL\",\s+"
            r"ctx_\.blocklist->setUrl\([^;]* == app::BlocklistManager::SetUrl::kSaved\);",
        )
        self.assertRegex(
            body,
            r"if \(b\.hasBlocklistTime\)\s+"
            r"part\(\"blocklist time\", ctx_\.blocklist->setTime\(",
        )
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
        health = self.src[
            self.src.index("diag::HealthInput Dashboard::healthInput()") :
        ]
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
        self.assertIn(
            "gBlocklist->begin(!platform::guardStart(platform::pendingVerify()),", main
        )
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

    # Scripts: only by hash, and what those load themselves, never a <script src> in the markup. Styles
    # may be inline, as they can't run code. Answers come from the device; added are only the place of the
    # updates, and the names of "Is it working?", which are new each time.
    PAGE_CSP = r"""String pageCsp(const char* checkZone) {
  String csp = "default-src 'none'; script-src ";
  csp += kPageScriptSources;
  csp += " 'strict-dynamic'; style-src 'unsafe-inline'; img-src data:; font-src 'self'; connect-src 'self'";
  char origin[96];
  if (auth::urlOrigin(UPDATE_BASE_URL, origin, sizeof(origin))) {
    csp += ' ';
    csp += origin;
  }
  if (*checkZone) {
    csp += " http://*.";
    csp += checkZone;
  }
  csp += "; frame-ancestors 'none'; base-uri 'none'; form-action 'self'; object-src 'none'";
  return csp;
}
"""

    def test_page_csp(self):
        # Every change here is a decision: a source that is added, or a line that opens it.
        self.assertIn(self.PAGE_CSP, self.src)
        self.assertIn('pageCsp(ctx_.check ? ctx_.check->zone() : "")', self.src)
        self.assertEqual(self.src.count("pageCsp("), 2)


class HelpPageTest(unittest.TestCase):
    """The page for people without the password. It has the origin of the dashboard, so a fault
    in its script would act with the owner's session."""

    def setUp(self):
        self.page = help_page()
        self.js = (HELP / "help.js").read_text(encoding="utf-8")

    def test_size(self):
        self.assertLess(len(compress(self.page.encode())), 6 * 1024)
        self.assertLess(len(compress(help_page("off.html").encode())), 2 * 1024)

    def test_nothing_left_out_and_nothing_from_elsewhere(self):
        for page in (self.page, help_page("off.html")):
            self.assertEqual(external_loads(page), [])
            self.assertNotRegex(page, r"help\.(js|css)|\{\{|/\*")
            self.assertIn("prefers-color-scheme:", page.replace(": light", ":"))
        # An SVG element that isn't closed swallows the next one: half the logo was missing.
        self.assertEqual(
            self.page.count("/>"), self.page.count("<circle") + self.page.count("<path")
        )
        self.assertEqual(len(inline_scripts(self.page)), 1)
        self.assertEqual(inline_scripts(help_page("off.html")), [])

    def test_script_makes_no_markup_and_reads_no_address(self):
        for bad in (
            "innerHTML",
            "outerHTML",
            "insertAdjacentHTML",
            "document.write",
            "eval(",
            "Function(",
            "location",
            "document.URL",
            "baseURI",
            "referrer",
            "href",
        ):
            self.assertNotIn(bad, self.js)
        # Only of what was typed.
        self.assertEqual(self.js.count("URL("), 1)
        self.assertIn(
            r'new URL(/^[a-z][a-z\d+.-]*:\/\//i.test(s) ? s : "http://" + s).hostname',
            self.js,
        )

    def test_script_knows_every_state_of_the_firmware(self):
        src = (ROOT / "lib/core/help/help_page.cpp").read_text(encoding="utf-8")
        states = re.search(r"kStates\[\] = \{(.*?)\};", src, re.S).group(1)
        notes = self.js[self.js.index("const NOTES") : self.js.index("const BUTTONS")]
        for name in re.findall(r'"(\w+)"', states):
            self.assertRegex(notes, rf"\b{name}: ")
        desk = (ROOT / "lib/core/help/help_desk.cpp").read_text(encoding="utf-8")
        answers = re.search(r"kAnswers\[\] = \{(.*?)\};", desk).group(1)
        for name in re.findall(r'"(\w+)"', answers):
            self.assertRegex(self.js, rf"\b{name}: \[")

    # A browser with its own clock: run(ms) lets it pass. Each answer takes `takes` ms.
    BROWSER = r"""
    const assert = require('node:assert/strict');
    let now = 0, timers = [], ids = 0, takes = 50, open = 0, most = 0, calls = [], onVisibility;
    const later = (fn, ms, every) => { timers.push({id: ++ids, at: now + ms, fn, every}); return ids };
    globalThis.setTimeout = (fn, ms) => later(fn, ms);
    globalThis.setInterval = (fn, ms) => later(fn, ms, ms);
    globalThis.clearTimeout = id => { timers = timers.filter(t => t.id !== id) };
    Object.defineProperty(globalThis, 'performance', {value: {now: () => now}});
    Object.defineProperty(globalThis, 'localStorage', {value: {getItem: () => '00000000000000a1', setItem() {}}});
    const flush = async () => { for (let i = 0; i < 5; i++) await new Promise(r => setImmediate(r)) };
    const run = async ms => {
      const end = now + ms;
      for (await flush(); ; await flush()) {
        const t = timers.filter(t => t.at <= end).sort((a, b) => a.at - b.at || a.id - b.id)[0];
        if (!t) break;
        now = t.at;
        if (t.every) t.at += t.every; else timers = timers.filter(x => x !== t);
        t.fn();
      }
      now = end;
    };
    class El {
      constructor() { Object.assign(this, {at: {}, kids: [], classList: {er: false, toggle(_, on) { this.er = on }, contains() { return this.er }}, textContent: '', value: ''}) }
      setAttribute(k, v) { this.at[k] = v }
      getAttribute(k) { return this.at[k] ?? null }
      removeAttribute(k) { delete this.at[k] }
      append(...k) { this.kids.push(...k) }
      replaceChildren(...k) { this.kids = k }
    }
    const els = {}, $ = id => els[id] ??= new El();
    globalThis.document = {visibilityState: 'visible', getElementById: $, createElement: () => new El(),
      addEventListener: (_, fn) => { onVisibility = fn }};
    const show = v => { document.visibilityState = v ? 'visible' : 'hidden'; onVisibility() };
    let state = () => ({ip: '192.168.1.20', pause: 'ready', asks: []});
    globalThis.fetch = (path, o) => {
      calls.push([now, path, o.body && String(o.body)]); most = Math.max(most, ++open);
      const [code, text] = fails ? [0, ''] : o.method ? post(path, o.body) : [200, JSON.stringify(state(o))];
      return new Promise((ok, no) => {
        o.signal.addEventListener('abort', () => { open--; no(new Error('abort')) });
        later(() => { if (o.signal.aborted) return; open--; code ? ok({ok: code === 200, text: async () => text}) : no(new Error('down')) }, takes);
      });
    };
    let fails = false, post = () => [200, 'ok'];
    const words = e => e.textContent + ' ' + e.kids.map(words).join(' ');
    const waiting = () => ({ip: '192.168.1.20', pause: 'ready', asks: [{name: 'a.example', state: 'waiting'}]});
    """

    def run_page(self, body: str) -> None:
        js = self.BROWSER + "(async () => {\n%s\n})();" % body.replace("PAGE", self.js)
        r = subprocess.run(
            ["node", "-e", js], capture_output=True, text=True, timeout=30
        )
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_script_asks_only_while_somebody_looks_and_waits(self):
        self.run_page(r"""
        state = waiting;
        PAGE
        await run(1000);
        assert.equal(calls.length, 1);
        await run(60000);
        assert.equal(calls.length, 4);  // every 20 s
        show(false);
        await run(300000);
        assert.equal(calls.length, 4);  // nobody looks
        show(true);
        await run(1000);
        assert.equal(calls.length, 5);
        await run(3600000);
        assert.ok(calls.length >= 33 && calls.length <= 36, calls.length);  // for 10 minutes
        const n = calls.length;
        state = () => ({...waiting(), asks: [{name: 'a.example', state: 'no'}]});
        show(true);
        await run(300000);
        assert.equal(calls.length, n + 1);  // answered: nothing to ask for
        assert.equal(most, 1);
        """)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_script_goes_on_after_a_failed_look(self):
        self.run_page(r"""
        state = waiting;
        PAGE
        await run(1000);
        fails = true;
        await run(40000);
        assert.equal(calls.length, 3);
        assert.match(words($('al')), /Waiting for the owner/);  // not taken away
        assert.match($('pd').textContent, /^For this device/);
        fails = false;
        state = () => ({...waiting(), asks: [{name: 'a.example', state: 'always'}]});
        await run(20000);
        assert.match(words($('al')), /Open now. Load it again; it can take a minute/);
        // A pause that is over is no reason to ask a blocker that is away every second.
        state = () => ({ip: '192.168.1.20', pause: 'on', left: 5, asks: []});
        show(true);
        await run(1000);
        fails = true;
        const n = calls.length;
        await run(60000);
        assert.ok(calls.length - n <= 4, calls.length - n);
        """)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_script_starts_without_the_blocker(self):
        self.run_page(r"""
        fails = true;
        PAGE
        await run(1000);
        assert.match($('pd').textContent, /doesn’t answer/);
        assert.equal($('pp').textContent, 'Try again');
        fails = false;
        await run(20000);
        assert.match($('pd').textContent, /^For this device/);
        """)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_script_counts_an_open_hour_down(self):
        self.run_page(r"""
        const end = 150000;
        state = () => ({ip: '192.168.1.20', pause: 'ready',
          asks: now < end ? [{name: 'a.example', state: 'hour', left: Math.ceil((end - now) / 1000)}] : []});
        PAGE
        await run(1000);
        assert.match(words($('al')), /Open for 3 minutes more/);
        await run(100000);
        assert.match(words($('al')), /Open for 1 minute more/);
        assert.equal(calls.length, 1);
        await run(60000);
        assert.equal(words($('al')).trim(), '');
        assert.equal(calls.length, 2);
        """)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_script_looks_again_after_a_press_whose_look_failed(self):
        page = r"""
        let pause = 'ready', asks = [];
        state = () => ({ip: '192.168.1.20', pause, ...(pause === 'on' && {left: 280}), asks});
        post = path => {
          if (path === '/help/ask') asks = [{name: 'a.example', state: 'waiting'}]; else pause = 'on';
          later(() => { fails = true }, takes / 2);  // the look after it gets nothing
          return [200, 'Done.'];
        };
        PAGE
        await run(1000);
        """
        self.run_page(page + r"""
        $('pp').onclick();
        await run(1000);
        assert.equal($('pm').textContent, 'Done.');
        assert.equal($('pp').textContent, 'Pause for 5 minutes');  // not known yet
        fails = false;
        await run(20000);
        assert.equal($('pp').textContent, 'End the pause now');
        const n = calls.length;
        await run(60000);
        assert.equal(calls.length, n);  // known again: no more looks
        """)
        self.run_page(page + r"""
        $('d').value = 'a.example';
        $('f').onsubmit({preventDefault() {}});
        await run(1000);
        assert.equal(words($('al')).trim(), '');
        fails = false;
        await run(20000);
        assert.match(words($('al')), /Waiting for the owner/);
        """)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_script_when_the_pause_takes_too_long(self):
        for look in (3000, 12000):  # the look after it: also slow, or not
            self.run_page(r"""
            let pause = 'ready';
            state = () => { takes = LOOK; return {ip: '192.168.1.20', pause, ...(pause === 'on' && {left: 280}), asks: []} };
            post = () => { pause = 'on'; takes = 12000; return [200, 'Paused.'] };
            PAGE
            await run(15000);
            takes = 50;
            state = () => ({ip: '192.168.1.20', pause: 'ready', asks: []});
            show(true);
            await run(1000);
            state = () => { takes = LOOK; return {ip: '192.168.1.20', pause, ...(pause === 'on' && {left: 280}), asks: []} };
            $('pp').onclick();
            await run(10100);
            assert.match($('pm').textContent, /doesn’t answer/);
            await run(LOOK > 10000 ? 10000 : 3000);
            state = () => { takes = 50; return {ip: '192.168.1.20', pause, left: 260, asks: []} };
            await run(LOOK > 10000 ? 33000 : 0);
            assert.equal($('pp').textContent, 'End the pause now');
            assert.equal($('pm').textContent, '');  // it did answer
            """.replace("LOOK", str(look)))

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_script_keeps_what_the_blocker_said(self):
        # A screen reader needs time for it, also when the state has changed with it.
        for after in ("used", "ready"):
            self.run_page(r"""
            let pause = 'ready';
            state = () => ({ip: '192.168.1.20', pause, ...(pause === 'used' && {left: 1500}), asks: []});
            post = () => { pause = 'AFTER'; return [429, 'You have paused 4 times.'] };
            PAGE
            await run(1000);
            $('pp').onclick();
            await run(30000);
            assert.equal($('pm').textContent, 'You have paused 4 times.');
            """.replace("AFTER", after))
        # No answer, and nothing has changed: it stays as well.
        self.run_page(r"""
        PAGE
        await run(1000);
        post = () => [0, ''];
        $('pp').onclick();
        await run(30000);
        assert.match($('pm').textContent, /doesn’t answer/);
        """)
        # The next press has its own answer.
        self.run_page(r"""
        let pause = 'ready';
        state = () => ({ip: '192.168.1.20', pause, ...(pause === 'used' && {left: 1500}), asks: []});
        PAGE
        await run(1000);
        post = () => [0, ''];
        $('pp').onclick();
        await run(1000);
        assert.match($('pm').textContent, /doesn’t answer/);
        post = () => { pause = 'used'; return [429, 'You have paused 4 times.'] };
        $('pp').onclick();
        await run(1000);
        assert.equal($('pm').textContent, 'You have paused 4 times.');
        """)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_script_when_asking_takes_too_long(self):
        page = r"""
        let asks = [], took = true;
        state = () => ({ip: '192.168.1.20', pause: 'ready', asks});
        post = () => { if (took) asks = [{name: 'a.example', state: 'waiting'}]; return [0, ''] };
        PAGE
        await run(1000);
        const ask = () => { $('d').value = 'a.example'; $('f').onsubmit({preventDefault() {}}) };
        """
        self.run_page(page + r"""
        ask();
        await run(1000);
        assert.match(words($('al')), /Waiting for the owner/);
        assert.equal($('am').textContent, '');  // the list says it
        """)
        self.run_page(page + r"""
        ask();
        later(() => { fails = true }, 25);  // the look after it gets nothing either
        await run(1000);
        assert.match($('am').textContent, /doesn’t answer/);
        fails = false;
        await run(20000);
        assert.equal($('am').textContent, '');
        """)
        self.run_page(page + r"""
        took = false;
        ask();
        await run(1000);
        assert.match($('am').textContent, /doesn’t answer/);  // it didn't arrive
        """)
        # Nor does another site in the list say that it did, or an old answer for this one.
        for other in (
            "{name: 'b.example', state: 'waiting'}",
            "{name: 'a.example', state: 'no'}",
        ):
            self.run_page(page + r"""
            took = false;
            asks = [OTHER];
            ask();
            await run(1000);
            assert.match($('am').textContent, /doesn’t answer/);
            """.replace("OTHER", other))

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_script_gives_up_on_a_blocker_that_is_away(self):
        self.run_page(r"""
        let left = 300;
        state = () => ({ip: '192.168.1.20', pause: 'on', left, asks: []});
        PAGE
        await run(1000);
        fails = true;
        await run(1200000);
        const n = calls.length;
        assert.ok(n > 5, n);
        await run(3600000);
        assert.equal(calls.length, n);
        // With the blocker there one look is enough, however late it is due.
        fails = false;
        state = () => ({ip: '192.168.1.20', pause: 'used', left: 1500, asks: []});
        show(true);
        await run(1000);
        state = () => ({ip: '192.168.1.20', pause: 'ready', asks: []});
        await run(1502000);
        assert.equal(calls.length, n + 2);
        assert.equal($('pp').textContent, 'Pause for 5 minutes');
        """)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_script_recovers_from_one_failed_look_after_a_long_time(self):
        for before in (
            "pause: 'used', left: 1500, asks: []",
            "pause: 'ready', asks: [{name: 'a.example', state: 'hour', left: 1500}]",
        ):
            page = r"""
            state = () => ({ip: '192.168.1.20', BEFORE});
            PAGE
            await run(1490000);
            const n = calls.length;
            assert.equal(n, 1);
            fails = true;
            """.replace("BEFORE", before)
            self.run_page(page + r"""
            await run(20000);
            assert.equal(calls.length, n + 1);
            fails = false;
            state = () => ({ip: '192.168.1.20', pause: 'ready', asks: []});
            await run(30000);
            assert.equal($('pp').textContent, 'Pause for 5 minutes');
            assert.equal(words($('al')).trim(), '');
            """)
            self.run_page(page + r"""
            await run(75000);
            const m = calls.length;
            assert.ok(m > n + 1 && m <= n + 8, m - n);
            await run(3600000);
            assert.equal(calls.length, m);  // away: quiet after a minute
            """)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_script_after_a_restart_of_the_blocker(self):
        self.run_page(r"""
        let asks = [];
        state = () => ({ip: '192.168.1.20', pause: 'ready', asks});
        post = () => { asks = [{name: 'a.example', state: 'waiting'}]; return [200, 'Asked. The answer appears here.'] };
        PAGE
        await run(1000);
        $('d').value = 'a.example';
        $('f').onsubmit({preventDefault() {}});
        await run(25000);
        assert.match($('am').textContent, /^Asked/);
        asks = [];
        await run(20000);
        assert.equal($('am').textContent, '');  // no answer will appear
        $('d').value = '';
        $('f').onsubmit({preventDefault() {}});
        show(true);
        await run(1000);
        assert.match($('am').textContent, /^Type the address/);  // an error stays
        """)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_script_when_the_hour_ends_without_the_blocker(self):
        self.run_page(r"""
        state = () => ({ip: '192.168.1.20', pause: 'ready', asks: [{name: 'a.example', state: 'hour', left: 30}]});
        PAGE
        await run(1000);
        fails = true;
        await run(40000);
        assert.match(words($('al')), /The hour is over/);
        """)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_script_buttons(self):
        self.run_page(r"""
        let pause = 'unseen';
        state = () => ({ip: '192.168.1.20', pause, ...(pause === 'on' && {left: 300}), asks: []});
        post = (path, b) => {
          if (path === '/help/ask') return [200, 'Asked.'];
          pause = b.get('on') === '1' ? 'on' : 'ready';
          return [200, pause === 'on' ? 'Paused.' : 'On again.'];
        };
        PAGE
        await run(1000);
        assert.equal($('pp').textContent, 'Try again');
        assert.match($('pd').textContent, /^Open any site, then try again/);
        pause = 'ready';
        const press = async () => { $('pp').onclick(); await run(1000); return calls.filter(c => c[2]).at(-1)?.[2] };
        assert.equal(await press(), undefined);  // only looks again
        assert.equal(await press(), 'on=1');
        assert.equal($('pm').textContent, 'Paused.');  // in the live region, for screen readers
        assert.equal($('pp').textContent, 'End the pause now');
        assert.equal(await press(), 'on=0');
        assert.equal($('pm').textContent, 'On again.');
        assert.equal(await press(), 'on=1');
        pause = 'ready';
        show(true);
        await run(1000);
        assert.equal($('pm').textContent, '');  // "Paused." isn't true any more

        const ask = async typed => {
          const n = calls.length;
          $('d').value = typed;
          $('f').onsubmit({preventDefault() {}});
          await run(1000);
          return calls.length > n ? new URLSearchParams(calls[n][2]).get('d') : null;
        };
        const long = 'https://shop.example/' + 'x'.repeat(2000) + '?q=' + 'y'.repeat(2000);
        for (const typed of ['shop.example', ' Shop.Example ', 'shop.example/cart', 'shop.example:8080', 'shop.example?x',
            'shop.example.', 'https://shop.example./cart', 'https://user:secret@shop.example:8443/a?b=c#d', 'shop.example/?u=https://other.example/', long])
          assert.equal(await ask(typed), 'shop.example', typed);
        for (const typed of ['bücher.example', 'https://bücher.example/'])
          assert.equal(await ask(typed), 'xn--bcher-kva.example', typed);
        for (const typed of ['', '  ', 'my shop', 'http://', 'shop.example:x']) {
          assert.equal(await ask(typed), null, typed);
          assert.match($('am').textContent, /^Type the address/);
        }
        post = () => [413, ''];
        await ask('shop.example');
        assert.match($('am').textContent, /^The blocker refused this/);
        """)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_script_waits_for_a_slow_answer(self):
        # The pause ends: the page looks again. With answers slower than a second it asked every
        # second, dropped every answer for the next one and never showed the button.
        self.run_page(r"""
        const from = now, end = 5000;
        state = () => now < end ? {ip: '192.168.1.20', pause: 'on', left: Math.ceil((end - now) / 1000), asks: []}
          : {ip: '192.168.1.20', pause: 'ready', asks: []};
        PAGE
        await run(1000);
        assert.equal($('pp').textContent, 'End the pause now');
        takes = 3000;
        await run(65000);
        assert.equal($('pp').textContent, 'Pause for 5 minutes');
        assert.equal(most, 1);
        assert.ok(calls.length <= 3, calls.length);
        show(true), show(true);
        await run(1000);
        assert.equal(open, 1);
        // An answer to a press comes from after it, also if a look was on its way.
        await run(5000);
        show(true);
        await run(500);
        const n = calls.length;
        $('pp').onclick();
        await run(10000);
        assert.deepEqual(calls.slice(n).map(c => c[1]), ['/help/pause', '/help/state?k=00000000000000a1']);
        """)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_script_parses(self):
        with tempfile.NamedTemporaryFile("w", suffix=".js", encoding="utf-8") as f:
            f.write(inline_scripts(self.page)[0])
            f.flush()
            subprocess.run(["node", "--check", f.name], check=True)


class RouteAccessTest(unittest.TestCase):
    """Who may call each route of the dashboard. A new route has to be listed here."""

    ACCESS = {
        # Everybody in the network (the Host check applies to them too).
        "GET /": "kPublic",
        "GET kScriptPath": "kPublic",
        "GET kFontPath": "kPublic",
        "ANY nullptr": "kPublic",  # 404
        "ANY /api/health": "kPublic",
        "POST /api/login": "kPublic, from this page",
        "POST /api/logout": "kPublic, from this page",
        # The help page: only while the owner has it on.
        "GET /help": "kHelp",
        "GET /help/state": "kHelp",
        "POST /help/pause": "kHelpPost",
        "POST /help/ask": "kHelpPost",
        # Totals: with a login or the read-only key. No other route may ever be here.
        "GET /metrics": "kReadKey",
        "GET /api/summary": "kReadKey",
        # With the pause key alone, not even with a login. No other route may ever be here.
        "GET /api/pause": "kPauseKey",
        "POST /api/pause": "kPauseKey",
        # Another blocker: a sealed request instead of a login (lib/core/follow).
        "POST /api/follow/pull": "kPublic, from this page",
        # Reading, with a login.
        "GET /api/follow": "kRead",
        "GET /api/help": "kRead",
        "GET /api/stats": "kRead",
        "GET /api/stats/settings": "kRead",
        "GET /api/config": "kRead",
        "GET /api/why": "kRead",
        "GET /api/check": "kRead",
        "GET /api/log": "kRead",
        "GET /api/history": "kRead",
        "GET /api/settings/export": "kRead",
        "GET /api/profiles": "kRead",
        # Changing something: login, own password and the header other sites can't send.
        "POST /api/password": "kAuthDuringSetup",
        "POST /api/config": "kAuth",
        "POST /api/key/new": "kAuth",
        "POST /api/key/remove": "kAuth",
        "POST /api/key/pause/new": "kAuth",
        "POST /api/key/pause/remove": "kAuth",
        "POST /api/rules/add": "kAuth",
        "POST /api/rules/remove": "kAuth",
        "POST /api/rules/load": "kAuth",
        "POST /api/help/answer": "kAuth",
        "POST /api/help/clear": "kAuth",
        "POST /api/check/start": "kAuth",
        "POST /api/rewrites/add": "kAuth",
        "POST /api/rewrites/remove": "kAuth",
        "POST /api/rewrites/reset": "kAuth",
        "POST /api/log/clear": "kAuth",
        "POST /api/clients/ban": "kAuth",
        "POST /api/devices/set": "kAuth",
        "POST /api/devices/reset": "kAuth",
        "POST /api/bans/reset": "kAuth",
        "POST /api/blocking/pause": "kAuth",
        "POST /api/blocking/resume": "kAuth",
        "POST /api/blocklist/settings": "kAuth",
        "POST /api/blocklist/update": "kAuth",
        "POST /api/blocklist/upload": "kAuth",
        "POST /api/cache/flush": "kAuth",
        "POST /api/upstreams/test": "kAuth",
        "POST /api/wifi/forget": "kAuth",
        "POST /api/selftest": "kAuth",  # not in released firmware
        "POST /api/reboot": "kAuth",
        "POST /api/storage/reset": "kAuth",
        "POST /api/profiles": "kAuth",
        "POST /api/profiles/remove": "kAuth",
        "POST /api/profiles/pause": "kAuth",
        "POST /api/profiles/device": "kAuth",
        "POST /api/profiles/reset": "kAuth",
        "POST /api/settings/import": "kAuth",
        "POST /api/follow/key": "kAuth",
        "POST /api/follow/key/remove": "kAuth",
        "POST /api/follow/start": "kAuth",
        "POST /api/follow/stop": "kAuth",
        "POST /api/follow/now": "kAuth",
        "POST /api/firmware": "kAuth",
    }
    # The first thing in a handler. Uploads ask at the start (test_uploads) and at the end.
    GUARDS = (
        r"if \(!guard\(Access::(\w+)\)\) return;",
        r"const Check c = check\(Access::(kHelp)\);",  # answers "off" with a page
        r"if \(!uploadDoneAllowed\(\)\)()",
        r"if \(!profilesWritable\(\)\) return;()",  # asks for kAuth first (its own test)
    )

    def setUp(self):
        text = "".join(
            f.read_text(encoding="utf-8")
            for f in sorted((ROOT / "src/web").glob("dashboard*.cpp"))
        )
        self.src = re.sub(r"//[^\n]*", "", text)

    def access(self, body: str) -> str:
        # Two handlers have one of these before the check.
        body = re.sub(
            r"^\s*(WebServer& s = \*ctx_\.server|uploadDeadline_\.stop\(\));", "", body
        )
        if "check(Access::kPublic);\n  if (c.ok) c = postChecks();" in body:
            return "kPublic, from this page"
        if "!guard(Access::kPublic) || !reply(postChecks())) return;" in body:
            return "kPublic, from this page"
        for guard in self.GUARDS:
            m = re.match(r"\s*" + guard, body)
            if m:
                return m.group(1) or "kAuth"
        return "none: " + body[:60]

    def handler(self, name: str) -> str:
        found = re.findall(
            rf"\nvoid Dashboard::{name}\([^)]*\) \{{\n(.*?)\n\}}\n", self.src, re.S
        )
        self.assertEqual(len(found), 1, name)
        return found[0]

    maxDiff = None

    def test_every_route(self):
        begin = self.src[self.src.index("void Dashboard::begin() {") :]
        begin = begin[: begin.index("\n}\n")]
        starts = [m.start() for m in re.finditer(r"\broute\(", begin)]
        found = {}
        for at, end in zip(starts, starts[1:] + [len(begin)]):
            m = re.match(
                r'route\(\s*"?([\w/]+)"?,\s*HTTP_(\w+),\s*\[this\]\(\) \{(.*)',
                begin[at:end],
                re.S,
            )
            self.assertIsNotNone(m, begin[at : at + 80])
            path, method, body = m.groups()
            called = re.match(r"\s*(handle\w+)\(\w*\); \}", body)
            key = f"{method} {path}"
            self.assertNotIn(key, found)
            found[key] = self.access(self.handler(called.group(1)) if called else body)
        self.assertEqual(found, self.ACCESS)

    # While this board follows another one, what is copied can't be changed here. A new route that
    # changes something belongs into one of these two lists. LOCKED: the line that asks, which comes
    # before anything else but the login; for some routes only a part is copied.
    EDIT = "if (!mayEdit()) return;"
    LOCKED = {
        "POST /api/config": "if (!follow::sameCopied(*ctx_.config, next) && !mayEdit()) return;",
        "POST /api/rules/add": "if (!timed && (add || !allow || ctx_.blocklist->lastingRule(true, d)) "
        "&& !mayEdit()) return;",
        "POST /api/rules/remove": "if (!timed && (add || !allow || ctx_.blocklist->lastingRule(true, d)) "
        "&& !mayEdit()) return;",
        "POST /api/rewrites/add": 'if (((add && s.arg("m") == "0") || '
        "ctx_.rewrites->permanentAt(d, t)) && !mayEdit()) return;",
        "POST /api/rewrites/remove": 'if (((add && s.arg("m") == "0") || '
        "ctx_.rewrites->permanentAt(d, t)) && !mayEdit()) return;",
        "POST /api/rewrites/reset": EDIT,
        "POST /api/clients/ban": EDIT,
        "POST /api/devices/set": EDIT,
        "POST /api/devices/reset": EDIT,
        "POST /api/bans/reset": EDIT,
        "POST /api/blocklist/settings": EDIT,
        "POST /api/profiles": EDIT,
        "POST /api/profiles/remove": EDIT,
        "POST /api/profiles/device": EDIT,
        "POST /api/profiles/reset": EDIT,
        "POST /api/settings/import": EDIT,
    }
    # Its own (Wi-Fi, password, firmware, the follow settings), or it ends by itself.
    FREE = {
        "POST /api/password",
        "POST /api/key/new",
        "POST /api/key/remove",
        "POST /api/key/pause/new",
        "POST /api/key/pause/remove",
        "POST /api/pause",
        "POST /api/rules/load",
        "POST /api/help/answer",  # "always" goes through addAllowRule(), see below
        "POST /api/help/clear",
        "POST /api/check/start",
        "POST /api/log/clear",
        "POST /api/blocking/pause",
        "POST /api/blocking/resume",
        "POST /api/blocklist/update",
        "POST /api/blocklist/upload",
        "POST /api/cache/flush",
        "POST /api/upstreams/test",
        "POST /api/wifi/forget",
        "POST /api/selftest",
        "POST /api/reboot",
        "POST /api/storage/reset",
        "POST /api/profiles/pause",
        "POST /api/follow/key",
        "POST /api/follow/key/remove",
        "POST /api/follow/start",
        "POST /api/follow/stop",
        "POST /api/follow/now",
        "POST /api/firmware",
    }
    # What changes something, in the handlers that ask.
    CHANGES = (
        r"config::save\(|config::parseBackup\(|->(?:add|remove|toggleBan|setName|startAgain|setUrl|setTime"
        r"|put|assign|addRule|removeRule|addTimedAllow)\(|addAllowRule\("
    )

    def test_a_follower_changes_nothing_that_is_copied(self):
        changing = {
            k
            for k, v in self.ACCESS.items()
            if v.startswith("kAuth") or (v == "kPauseKey" and k.startswith("POST"))
        }
        self.assertEqual(changing, self.LOCKED.keys() | self.FREE)
        self.assertFalse(self.LOCKED.keys() & self.FREE)
        names = dict(
            re.findall(
                r'route\(\s*"([\w/]+)", HTTP_POST, \[this\]\(\) \{ (handle\w+)\(',
                self.src,
            )
        )
        for key, line in self.LOCKED.items():
            with self.subTest(route=key):
                body = " ".join(self.handler(names[key.split()[1]]).split())
                self.assertEqual(body.count("mayEdit()"), 1)
                self.assertIn(line, body)
                self.assertIsNone(re.search(self.CHANGES, body[: body.index(line)]))
        # The answers of the help page make allow rules too.
        body = re.search(
            r"\nint Dashboard::addAllowRule\([^)]*\) \{\n(.*?)\n\}\n", self.src, re.S
        )[1]
        self.assertTrue(
            body.lstrip().startswith(
                "if (!seconds && ctx_.follow && ctx_.follow->locked()) {"
            )
        )

    def test_every_change_makes_a_follower_ask_again(self):
        """The main board keeps the revision of its copy until somebody logged in has posted something:
        in check(), which every such route goes through."""
        body = self.src[self.src.index("Dashboard::check(Access access) {") :]
        body = body[: body.index("\n}\n")]
        # Not for what only reads, whoever asks: /metrics every minute would mean a new copy each time.
        line = (
            "if (access != Access::kRead && access != Access::kReadKey && ctx_.follow) "
            "ctx_.follow->changed();"
        )
        self.assertIn(line, body)
        self.assertNotIn(
            "return", body[body.index(line) :].split("return {true, 200")[0]
        )

    def test_starting_a_list_again_ends_the_copies(self):
        """All three go through Service::startAgain(), which test_sim_board.py tests."""
        calls = re.findall(r"(\w+)->startAgain\((?!\[|start)", self.src)
        self.assertEqual(sorted(calls), ["clients", "profiles", "rewrites"])
        for name in (
            "handleRewritesReset",
            "handleDevicesReset",
            "handleProfilesReset",
        ):
            with self.subTest(handler=name):
                body = " ".join(
                    re.search(
                        rf"\nvoid Dashboard::{name}\([^)]*\) \{{\n(.*?)\n\}}\n",
                        self.src,
                        re.S,
                    )[1].split()
                )
                self.assertRegex(
                    body, r"[ (!]startAgain\(\[&\]\(\) \{[^}]*->startAgain\("
                )
                self.assertEqual(body.count("pairAgain()"), 1)

    def test_no_question_while_the_button_is_down(self):
        main = " ".join((ROOT / "src/main.cpp").read_text().split())
        self.assertRegex(main, r"&& !platform::bootButtonDown\(\)\) gFollower->poll\(")

    def test_the_request_of_another_blocker(self):
        begin = " ".join(self.src.split())
        self.assertIn(
            'route( "/api/follow/pull", HTTP_POST, [this]() { handleFollowPull(); }, nullptr, 1024);',
            begin,
        )
        body = self.handler("handleFollowPull")
        self.assertTrue(
            body.lstrip().startswith(
                "if (!guard(Access::kPublic) || !reply(postChecks())) return;"
            )
        )
        self.assertLess(body.index("!util::isPrivateIpv4(from)"), body.index("->pull("))
        # The key is in one answer and never in a log line.
        own = (ROOT / "src/web/dashboard_follow.cpp").read_text()
        self.assertEqual(own.count('{\\"key\\":'), 1)
        for call in re.findall(r"log->log\((.*?)\);", self.src, re.S):
            self.assertNotRegex(call, r'[,(] *key\b|arg\("(?:key|m)"\)')

    def test_routes_are_added_in_one_place(self):
        # begin() is what test_every_route() reads: none may be added anywhere else or another way.
        count = len(re.findall(r"\broute\(", self.src))
        self.assertEqual(count, len(self.ACCESS) + 1)  # and route() itself
        self.assertEqual(self.src.count("addHandler("), 1)
        added = (
            r"addHandler\(|\bon\(|onNotFound\(|onFileUpload\(|serveStatic\(|addHook\("
        )
        for f in sorted((ROOT / "src").rglob("*.*")):
            if f.suffix not in (".h", ".cpp"):
                continue
            text = re.sub(r"//[^\n]*", "", f.read_text(encoding="utf-8"))
            want = f.name in ("dashboard.cpp", "portal.cpp")
            self.assertEqual(len(re.findall(added, text)), want, f.name)

    def test_read_only_key(self):
        """It is looked at in one place, for one kind of route, before anything a login opens."""
        self.assertEqual(self.src.count("bearerKey("), 2)  # and for the pause key
        self.assertEqual(self.src.count("verifyKey(*ctx_.readKey"), 1)
        self.assertNotRegex(self.src, r"(->|\.)verify\((?!user)")
        self.assertEqual(self.src.count(".check(given"), 1)
        body = self.src[self.src.index("Dashboard::check(Access access) {") :]
        body = body[: body.index("\n}\n")]
        body = body[: body.index("if (access == Access::kPauseKey) {")] + (
            body[body.index("if (access == Access::kReadKey) {") :]
        )
        steps = (
            "hostAllowed(",
            "if (access == Access::kReadKey) {",
            'const String header = s.header("Authorization");',  # header() returns a copy
            "bearerKey(header.c_str())",
            'if (key) return verifyKey(*ctx_.readKey, key, "read-only");',
            "} else if (access != Access::kRead) {",
            "postChecks();",
            "!hasSession()",
            "owner_.loggedIn()",  # a key is no evidence of the owner
        )
        at = [body.find(x) for x in steps]
        self.assertNotIn(-1, at)
        self.assertEqual(at, sorted(at))
        # What opens is decided in auth::RandomKey::check() (test_auth). Here only: its answer is passed
        # on, without a delay (any LAN host could hold up the dashboard with it), and what was sent
        # isn't logged.
        wrong = self.src[self.src.index("Dashboard::verifyKey(") :]
        wrong = " ".join(wrong[wrong.index("{") + 1 : wrong.index("\n}\n")].split())
        self.assertEqual(
            wrong,
            "const IPAddress from = ctx_.server->client().remoteIP(); uint32_t retryAfter = 0; "
            "switch (key.check(given, static_cast<uint32_t>(from), retryAfter)) { "
            'case auth::KeyCheck::kOpen: return {true, 200, ""}; '
            "case auth::KeyCheck::kLocked: "
            'return {false, 429, "too many wrong keys; try again later", retryAfter}; '
            "case auth::KeyCheck::kWrong: break; } "
            'ctx_.log->log(LogLevel::kWarn, kTag, "wrong %s key from %s", name, '
            'from.toString().c_str()); return {false, 401, "wrong key"};',
        )
        key = (ROOT / "lib/core/auth/random_key.cpp").read_text(encoding="utf-8")
        self.assertEqual(key.count("util::constantTimeEqual(h, hash_, sizeof(h))"), 1)
        self.assertNotIn("memcmp", key)

    def test_each_key_is_made_and_removed_by_its_own_routes(self):
        """A mix-up would say "removed" while the key goes on working."""
        routes = re.findall(
            r'"(/api/key/[\w/]+)", HTTP_POST, \[this\]\(\) \{ (\w+\(\w*\));', self.src
        )
        self.assertEqual(
            dict(routes),
            {
                "/api/key/new": "handleKeyNew(false)",
                "/api/key/remove": "handleKeyRemove(false)",
                "/api/key/pause/new": "handleKeyNew(true)",
                "/api/key/pause/remove": "handleKeyRemove(true)",
            },
        )
        self.assertRegex(
            self.src,
            r"Dashboard::keyFor\(bool pause\) \{\s+if \(pause\) return \*ctx_\.pauseKey;"
            r"\s+return \*ctx_\.readKey;\s+\}",
        )
        self.assertIn(
            "auth::RandomKey& own = keyFor(pause); "
            'if (own.exists() && ctx_.server->arg("replace") != "1") { sendText(409, '
            '"there is a key already; a new one replaces it"); return; }',
            " ".join(self.handler("handleKeyNew").split()),
        )
        self.assertIn("if (!keyFor(pause).remove()) {", self.handler("handleKeyRemove"))

    def test_pause_key(self):
        """Its routes open with the key in the header and nothing else: a cookie or a password is what
        a browser adds to the requests of any website."""
        self.assertEqual(self.src.count("kPauseKey"), 3)  # check() and two handlers
        self.assertEqual(self.src.count("verifyKey(*ctx_.pauseKey"), 1)
        body = self.src[self.src.index("Dashboard::check(Access access) {") :]
        body = body[: body.index("\n}\n")]
        at = body.index("if (access == Access::kPauseKey) {")
        self.assertLess(body.index("hostAllowed("), at)
        self.assertLess(at, body.index("hasSession()"))
        self.assertLess(at, body.index("follow->changed()"))
        block = body[at : body.index("\n  }\n", at)]
        for never in ("hasSession", "parseBasicAuth", "verifyPassword", "owner_"):
            self.assertNotIn(never, block)
        # The block always ends the check, so the key never gets on to what a login opens.
        last = block.strip().splitlines()[-1].strip()
        self.assertEqual(
            last,
            'return key ? verifyKey(*ctx_.pauseKey, key, "pause") : '
            'Check{false, 401, "pause key required"};',
        )
        self.assertLess(block.index("auth::originAllowed("), block.index("bearerKey("))
        # No site may read an answer or get leave to send the header.
        for f in sorted((ROOT / "src").rglob("*.cpp")):
            self.assertNotRegex(
                f.read_text(encoding="utf-8"), r"Access-Control|enableCORS"
            )

    def test_what_the_pause_key_can_do(self):
        """The pause of the dashboard and its end: no profile, ban, device or setting, and a line in the
        log for each. What it may ask for and what it sees: test_clients."""
        state = " ".join(self.handler("handlePauseState").split())
        self.assertEqual(
            re.findall(r"ctx_\.(?!server)(\w+->\w+)", state), ["clients->pauseState"]
        )
        change = " ".join(self.handler("handlePauseSet").split())
        self.assertEqual(
            re.findall(r"ctx_\.(?!server)(\w+->\w+)", change),
            ["clients->resume", "log->log", "clients->pause", "log->log"],
        )
        self.assertEqual(change.count("hal::LogLevel::kInfo"), 2)
        self.assertIn(
            "case clients::PauseRequest::kBad: sendText(400, clients::kPauseUsage); return;",
            change,
        )
        self.assertIn("ctx_.clients->pause(r.minutes * 60);", change)  # never 0
        self.assertNotIn("Authorization", state + change)
        api = (ROOT / "lib/core/clients/pause_api.h").read_text(encoding="utf-8")
        self.assertIn("kMaxPauseKeyMinutes = 24 * 60;", api)
        self.assertIn("secs > 86400", self.handler("handlePause"))

    def test_the_key_leaves_the_board_once(self):
        """In the answer to the request that made it: not in the settings file, a log line or stats."""
        for key in ("readKey", "pauseKey"):
            uses = re.findall(rf"\b{key}->(\w+)", self.src)
            self.assertEqual(sorted(uses), ["exists", "usedSecondsAgo"])
            # And in check(), and where one is made or removed.
            self.assertEqual(self.src.count(f"*ctx_.{key}"), 2)
        self.assertEqual(self.src.count("keyFor(pause)"), 2)
        for path in (
            "lib/core/config/backup.cpp",
            "lib/core/config/config.cpp",
            "lib/core/follow/copy.cpp",
        ):
            text = (ROOT / path).read_text(encoding="utf-8")
            self.assertNotRegex(text, r"(read|pause)_key|(Read|Pause)Key")
        made = self.handler("handleKeyNew")
        self.assertEqual(
            re.findall(r"log->log\([^;]*;", made),
            [
                'log->log(hal::LogLevel::kInfo, "web", pause ? "pause key made" : "read-only key made");'
            ],
        )
        self.assertLess(made.index('"no-store"'), made.index("send(200"))

    def test_totals_hold_no_devices_or_names(self):
        """What the read-only key opens is made from counters alone."""
        text = (ROOT / "src/web/dashboard_metrics.cpp").read_text(encoding="utf-8")
        for bad in ("clients->", "queryLog", "rewrites", "profiles", "snapshot("):
            self.assertNotIn(bad, text)
        used = set(re.findall(r"ctx_\.(\w+)", text))
        self.assertEqual(
            used,
            {
                "dns",
                "health",
                "history",
                "version",
                "server",
            },
        )

    def test_help_page_checks(self):
        """Without a login, so the order counts: headers, Host, on, own network, then the
        checks of a POST. Another site must not learn whether the page is on."""
        body = self.src[self.src.index("Dashboard::check(Access access) {") :]
        body = body[: body.index("\n}\n")]
        steps = (
            'sendHeader("Cross-Origin-Resource-Policy", "same-origin")',
            "hostAllowed(",
            "if (!helpOn()) return",
            "isPrivateIpv4(ntohl(static_cast<uint32_t>(s.client().remoteIP())))",
            "access == Access::kHelpPost ? postChecks()",
            "!hasSession()",
        )
        at = [body.find(x) for x in steps]
        self.assertNotIn(-1, at)
        self.assertEqual(at, sorted(at))
        on = self.src[self.src.index("bool Dashboard::helpOn()") :]
        self.assertIn("!ctx_.passwords->mustChange()", on[: on.index("\n}\n")])
        # Everything about the device and the answer is decided in lib/core/help (test_help). Here
        # only: that it gets the real things, and that nothing goes around it.
        src = (ROOT / "src/web/dashboard_help.cpp").read_text(encoding="utf-8")
        code = re.sub(r"\s+", " ", re.sub(r"//[^\n]*", "", src))
        self.assertIn(
            "why(*ctx.clients, ctx.profiles->store(), *ctx.blocklist, *ctx.rewrites, ctx.help, "
            "*ctx.dns, ctx.config->checks), "
            "blocker{ctx.clients->devices(), ctx.profiles->store(), why, ctx.dns->localZones(), "
            "static_cast<uint32_t>(WiFi.gatewayIP()), ctx.blocklist->health().entries != 0, "
            "ctx.clients->blockingOn()} {}",
            code,
        )
        for call in (
            "help::writeState(body, *ctx_.help, help::situationOf(Now(ctx_).blocker, visitorIp(s)), "
            "key.c_str(), key.length(), room->list)",
            "help::setPause(*ctx_.help, help::situationOf(Now(ctx_).blocker, visitorIp(s)), "
            's.arg("on").c_str())',
            "sendReply(help::askFrom(*ctx_.help, Now(ctx_).blocker, visitorIp(s), site.c_str(), "
            "site.length(), key.c_str(), key.length()));",
            "help::writeRequests(body, ctx_.help, helpOn(), Now(ctx_).blocker)",
            "help::waiting(*ctx_.help, Now(ctx_).blocker)",
            "help::clear(*ctx_.help, Now(ctx_).blocker, unknown);",
            'help::answerRequest(ctx_.help, Now(ctx_).blocker, rules, s.arg("id").c_str(), '
            's.arg("name").c_str(), s.arg("answer").c_str());',
        ):
            self.assertIn(call, code)
        self.assertNotRegex(
            code, r"help::Situation|\.(mayPause|known|closed|banned|router)\b"
        )
        self.assertNotRegex(code, r"help::(mayAllow|LastingSources)|diag::explain\(")
        self.assertIn(
            "return static_cast<uint32_t>(s.client().remoteIP());",
            code[code.index("visitorIp(") :],
        )
        # What the page may load and do.
        self.assertIn(
            "static const String csp = String(\"default-src 'none'; script-src \") + "
            "kHelpScriptSources + \"; style-src 'unsafe-inline'; connect-src 'self'; "
            "frame-ancestors 'none'; base-uri 'none'; \" \"form-action 'none'\"; "
            'ctx_.server->sendHeader("Content-Security-Policy", csp); '
            'ctx_.server->sendHeader("Content-Encoding", "gzip"); if (off)',
            code,
        )

    def test_help_answers_reach_the_client(self):
        src = (ROOT / "src/web/dashboard_help.cpp").read_text(encoding="utf-8")

        def body(sig):
            text = src[src.index(sig) :]
            return re.sub(r"\s+", " ", text[: text.index("\n}\n")])

        self.assertIn(
            'if (off) ctx_.server->send_P(c.code, "text/html", '
            "reinterpret_cast<const char*>(kHelpOffGz), sizeof(kHelpOffGz)); else",
            body("void Dashboard::handleHelp()"),
        )
        self.assertIn(
            '{ sendText(503, "The blocker is busy. Try again."); return; } '
            's.send(200, "application/json", body);',
            body("void Dashboard::handleHelpState()"),
        )
        self.assertIn(
            'if (r.retryS) ctx_.server->sendHeader("Retry-After", String(r.retryS)); '
            "sendText(r.code, r.text);",
            body("void Dashboard::sendReply("),
        )
        self.assertIn(
            '{ sendText(503, "not enough memory for the requests"); return; } '
            'ctx_.server->sendHeader("Cache-Control", "no-store"); '
            'ctx_.server->send(200, "application/json", body);',
            body("void Dashboard::handleHelpRequests()"),
        )
        self.assertIn(
            "int storage() override { if (d.storageOk()) return 200; text = kNoStorage; return 507; }",
            body("void Dashboard::handleHelpAnswer()"),
        )
        clear = body("void Dashboard::handleHelpClear()")
        self.assertIn(
            'const bool unknown = ctx_.server->arg("unknown") == "1"; '
            "if (ctx_.help) help::clear(*ctx_.help, Now(ctx_).blocker, unknown);",
            clear,
        )
        self.assertIn(
            'unknown ? "the requests of devices without a name from you or a profile are gone" : "all',
            clear,
        )

    def test_a_site_somebody_asks_for_is_never_logged(self):
        files = [ROOT / "src/web/dashboard_help.cpp"]
        files += sorted((ROOT / "lib/core/help").glob("*.*"))
        for f in files:
            code = re.sub(r"//[^\n]*", "", f.read_text(encoding="utf-8"))
            self.assertNotRegex(
                code,
                r"\b(log_[a-z]+|ESP_LOG\w*|ets_printf|v?f?printf|puts|Serial\w*|gLog|ILogger)\b|\blog\b",
                f.name,
            )

    def test_the_pause_and_the_switch_reach_the_blocker(self):
        policy = (ROOT / "src/app/app_policy.h").read_text(encoding="utf-8")
        code = re.sub(r"\s+", " ", policy)
        # Only the main list is paused: the owner's rules go on.
        self.assertIn(
            "bool listed(const dns::Query& q, bool rulesOnly) override { return "
            "blocklist_.matcher().blocks(q.qname, q.qnameLen, rulesOnly); }",
            code,
        )
        self.assertIn(
            "bool listPaused(uint32_t ip, uint8_t profile) override { return help_ && "
            "help::listPaused(*help_, clients_.devices(), profiles_, ip, profile); }",
            code,
        )
        main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        live = main[main.index("void applyLiveConfig(") :]
        self.assertIn(
            "\n  if (gHelp) gHelp->setOn(c.helpPage);\n", live[: live.index("\n}\n")]
        )
        self.assertIn("\n    gHelp->setOn(gConfig.helpPage);\n", main)
        self.assertIn("*gBlocklist, *gRewrites, gHelp);", main)
        self.assertIn("\n  ctx.help = gHelp;\n", main)
        self.assertIn("\n  ctx.applyLive = applyLiveConfig;\n", main)

    def test_help_page_bodies(self):
        for name in ("pause", "ask"):
            self.assertRegex(
                self.src, rf'"/help/{name}", HTTP_POST,[^;]*;[^;]*help::kMaxBody\)'
            )

    def test_uploads(self):
        done = self.src[self.src.index("bool Dashboard::uploadDoneAllowed() {") :]
        self.assertIn(
            "if (!guard(Access::kAuth)) return false;", done[: done.index("\n}\n")]
        )
        for name in ("handleListUpload", "handleImportUpload", "handleFirmwareUpload"):
            body = self.handler(name)
            start = body[body.index("UPLOAD_FILE_START") :]
            self.assertIn("const Check c = check(Access::kAuth);", start[:200], name)
            self.assertIn("uploadAuthorized_ = c.ok;", start[:300], name)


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
            r"platform::feedWatchdog\(\);\s*showLight\(i == 0\);\s*"
            r"vTaskDelay\(pdMS_TO_TICKS\(500\)\);\s*\}",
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
        page = (ROOT / "src/web/page/settings.js").read_text(encoding="utf-8")
        self.assertIn('r.headers.get("X-Not-Exported")', page)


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
        change = body.index("addAllowRule(")
        for check in ("only allow rules", "parseAllowSeconds(", "diag::whyClient("):
            self.assertLess(body.index(check), change, check)
        self.assertIn(
            "seconds ? ctx_.blocklist->addTimedAllow(",
            self.body(self.dash, "int Dashboard::addAllowRule("),
        )

    def test_the_owner_hears_what_an_allow_rule_goes_over(self):
        # After a failed start the own rules are off, and the page can't show them.
        add = self.body(self.dash, "int Dashboard::addAllowRule(")
        steps = (
            "before = ctx_.blocklist->ruleProblems();",
            "ctx_.blocklist->addRule(true, domain)",
            "rules::warnGoesOver(before, ctx_.blocklist->ruleProblems(),",
            'if (over[0]) msg += String("; ") + over;',
        )
        at = [add.index(x) for x in steps]
        self.assertEqual(at, sorted(at))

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
        # An import doesn't replace that file. How the text gets out, for both routes:
        # test_rule_and_ban_changes_that_are_not_saved_are_errors.
        body = self.body(self.dash, "int Dashboard::ruleAnswer(")
        self.assertRegex(
            body,
            r"kTimedNotLoaded:\s+msg = !storageOk\(\) \? kNoStorage : add \? kTimedNotAdded : kTimedNotRemoved;\s+return 507;",
        )
        for name in ("kTimedNotAdded", "kTimedNotRemoved"):
            text = self.dash[self.dash.index(f"constexpr const char* {name}") :]
            text = text[: text.index(";\n")]
            self.assertIn('choose \\"Try again\\" on the Blocking page', text)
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

    def test_a_down_upstream_shows_if_it_will_be_tried_again(self):
        dash = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
        stats = self.body(dash, "void Dashboard::handleStats()")
        self.assertRegex(stats, r'\\"retryDue\\":" << b\(u\.retryDue\)')

    def test_the_dns_socket_gets_its_larger_mailbox_before_it_can_receive(self):
        src = (ROOT / "src/tasks/dns_service.cpp").read_text(encoding="utf-8")
        start = src[
            src.index("bool DnsService::start(") : src.index("xTaskCreatePinnedToCore(")
        ]
        made, grown = start.index("udpFd_ = socket("), start.index(
            "platform::growUdpMailbox(udpFd_)"
        )
        self.assertLess(made, grown)
        self.assertLess(grown, start.index("bind(udpFd_"))
        # DNS starts without it too: a line in the log, no fail().
        self.assertRegex(
            start,
            r"if \(udpFd_ >= 0 && !platform::growUdpMailbox\(udpFd_\)\)\s+log_\.log\([^;]+;\s+if \(udpFd_ < 0",
        )
        # Only this socket: more waiting packets would hold more of the Wi-Fi receive buffers.
        calls = [
            p.name
            for p in (ROOT / "src").rglob("*.cpp")
            if "growUdpMailbox(" in p.read_text(encoding="utf-8")
        ]
        self.assertEqual(sorted(calls), ["dns_service.cpp", "udp_mailbox.cpp"])

    def test_the_mailbox_is_only_swapped_when_everything_is_as_expected(self):
        src = (ROOT / "src/platform/udp_mailbox.cpp").read_text(encoding="utf-8")
        self.assertRegex(
            src,
            r"static_assert\(ESP_IDF_VERSION == ESP_IDF_VERSION_VAL\(\d+, \d+, \d+\)",
        )
        body = src[src.index("bool growUdpMailbox(int fd) {") :]
        new = body.index(
            "if (sys_mbox_new(&bigger, kUdpMailboxSize) != ERR_OK) return false;"
        )
        swap = body.index("conn->recvmbox = bigger;")
        self.assertLess(new, swap)
        self.assertLess(
            swap, body.index("sys_mbox_free(&old);")
        )  # the old one doesn't leak
        self.assertNotIn("return false", body[swap:])
        # Every part counts: a wrong number would switch the swap off without a failing test.
        guard = re.search(r"if \((!conn \|\|.*?)\)\s+return false;", body, re.S)
        self.assertEqual(
            re.split(r"\s*\|\|\s*", guard[1]),
            [
                "!conn",
                "conn->callback_arg.socket != fd",
                "NETCONNTYPE_GROUP(netconn_type(conn)) != NETCONN_UDP",
                "!conn->pcb.udp",
                "conn->pcb.udp->local_port != 0",
                "!sys_mbox_valid(&conn->recvmbox)",
                "uxQueueMessagesWaiting(conn->recvmbox->os_mbox) != 0",
                "uxQueueSpacesAvailable(conn->recvmbox->os_mbox) != CONFIG_LWIP_UDP_RECVMBOX_SIZE",
            ],
        )
        self.assertLess(guard.end(), new)
        old = body.index("sys_mbox_t old = conn->recvmbox;")  # not `bigger`
        self.assertTrue(new < old < swap)

    def test_the_mailbox_leaves_wifi_buffers_for_the_upstreams(self):
        src = (ROOT / "src/platform/udp_mailbox.cpp").read_text(encoding="utf-8")
        self.assertRegex(
            src,
            r"static_assert\(platform::kUdpMailboxSize <= CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM / 2,",
        )

    def test_every_udp_reply_that_could_not_be_sent_is_counted(self):
        src = (ROOT / "src/tasks/dns_service.cpp").read_text(encoding="utf-8")
        loop = src[
            src.index("void DnsService::ioLoop()") : src.index(
                "// dns_tcp task: TCP/53"
            )
        ]
        self.assertNotIn("sendto(", loop)
        self.assertEqual(loop.count("sendUdp("), 2)
        send = self.body(src, "void DnsService::sendUdp(")
        self.assertRegex(
            send, r"if \(sendto\(udpFd_, [^;]+ < 0\)\s+stats_\.sendFailed\+\+;"
        )
        dash = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
        self.assertRegex(
            self.body(dash, "void Dashboard::handleStats()"),
            r'\\"sendFailed\\":" << d\.sendFailed',
        )
        self.assertIn(
            "s.sendFailed = stats_.sendFailed.load();",
            self.body(src, "DnsService::stats() const {"),
        )
        demo = (ROOT / "installer/demo/api.js").read_text(encoding="utf-8")
        self.assertRegex(demo, r"rewritten: f\(n\.rw\),\s+sendFailed: 0,")

    def test_the_time_in_the_queue_counts(self):
        # During an outage lookups failed after up to 14 s: the deadline began at submit().
        src = (ROOT / "src/tasks/dns_service.cpp").read_text(encoding="utf-8")
        self.assertRegex(
            src[src.index("void DnsService::upstreamLoop()") :],
            r"const uint32_t ageMs = \(nowUs\(\) - pool_\[idx\]\.client\.arrivalUs\) / 1000;"
            r"\s+if \(!forwarder_->submit\(idx, pool_\[idx\]\.q, ageMs\)\)",
        )

    def test_old_answers_only_when_no_upstream_answers(self):
        """ARCHITECTURE.md §7.4. The steps are upstream::OutageGate's, tested with the real parts in
        test/test_stale. This is what dns_service.cpp gives to them."""
        src = (ROOT / "src/tasks/dns_service.cpp").read_text(encoding="utf-8")

        def flat(fn):
            return " ".join(self.body(src, fn).split())

        query, rewrite = flat("size_t DnsService::processQuery("), flat(
            "size_t DnsService::processRewrite("
        )
        for body, call in (
            (query, "return notCached(q, cacheKey, client, nullptr, nullptr, work,"),
            # The target is looked up, the client's own name is only for the reply.
            (rewrite, "return notCached(work.target, cacheKey, client, &q, &rw, work,"),
        ):
            self.assertLess(body.index("cache_->lookup("), body.index(call))
        miss = flat("size_t DnsService::notCached(")
        self.assertIn(
            "return outage_.onMiss( [&]() { return staleReply(q, cacheKey, client, rewriteOf, rewrite, "
            "false, work.scratch, work.scratchCap, work.verdict, out, outCap); }, [&](bool answered) { "
            "return forward(q, cacheKey, client, rewriteOf, rewrite, answered, forwarded, overShare); },",
            miss,
        )
        # Every lookup takes its slot and its client's share, also one that has its reply.
        forward = flat("bool DnsService::forward(")
        self.assertEqual(forward.count("answered"), 6)  # nothing else depends on it
        self.assertIn("p.answered = answered;", forward)
        self.assertEqual(forward.count("udpInFlight_.release("), 2)  # no room after all
        self.assertIn("if (!answered) stats_.forwarded++;", forward)
        # Without p.replyLen = 0 an answered lookup sends the reply of the slot's last client.
        for line in (
            "p.q = q;",
            "p.cacheKey = cacheKey;",
            "p.client = client;",
            "p.replyLen = 0;",
        ):
            self.assertIn(line, forward)
        # Over TCP it doesn't hold up its connection, but all of them together have a limit.
        for line in (
            "const bool tcpAnswered = !udp && answered;",
            "if (tcpAnswered && tcpAnswered_ >= kTcpMaxInFlightTotal) return false;",
            "if (tcpAnswered) tcpAnswered_++; if (forwarded) *forwarded = !answered; return true;",
        ):
            self.assertIn(line, forward)
        self.assertIn(
            "if (p.answered) { // the connection didn't count it tcpAnswered_--; "
            "xQueueSend(freeQ_, &idx, 0); continue; } if (tcpPending_) tcpPending_--;",
            flat("void DnsService::tcpLoop("),
        )
        answer, failed = flat("void DnsService::onAnswer("), flat(
            "void DnsService::onFailure("
        )
        done = "if (p.answered) return completeSlot(static_cast<uint16_t>(token));"
        # What comes back is for the cache, and its slot goes back the way of all others.
        self.assertRegex(
            answer,
            r"if \(authenticated\) \{ platform::LockGuard g\(cacheMutex_\); cache_->insert\(",
        )
        self.assertLess(answer.index("cache_->insert("), answer.index(done))
        self.assertLess(answer.index(done), answer.index("policy_.refuses("))
        self.assertIn("{ Pending& p = pool_[token]; " + done, failed)
        self.assertIn(
            "outage_.onFailure( why, [&]() { return staleReply(p.q, p.cacheKey, p.client, "
            "p.rewritten ? &p.clientQ : nullptr, &p.rewrite, true, upScratch_, cfg_.replyCap, "
            "upVerdict_, p.reply, cfg_.replyCap); },",
            failed,
        )
        self.assertEqual(src.count("staleReply("), 3)
        old = flat("size_t DnsService::staleReply(")
        self.assertIn(
            "n = cache_->lookupStale(q, scratch, scratchCap, co.stale, &cacheKey);", old
        )
        self.assertIn(
            "n = dns::buildStoredReply(q, rewriteOf, rewrite, scratch, n, co, out, outCap);",
            old,
        )
        self.assertIn(
            "if (!sentOn) stats_.cacheHits++; // else it is in stats_.forwarded: each lookup counts once "
            "if (co.stale) { stats_.stale++; client.reason = diag::QueryReason::kStale; }",
            old,
        )
        self.assertEqual(old.count("co.stale"), 2)
        self.assertIn("co.maxTtl = client.maxTtl;", old)  # the limit of a profile
        # After everything that can change what is known about the upstreams.
        loop = src[src.index("void DnsService::upstreamLoop()") :]
        self.assertEqual(loop.count("noteOutage();"), 2)
        self.assertIn(
            "outage_.update(forwarder_->unreachable());",
            flat("void DnsService::noteOutage("),
        )
        main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        self.assertEqual(main.count("->setServeStale("), 2)
        dash = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
        stats = self.body(dash, "void Dashboard::handleStats()")
        self.assertRegex(stats, r'\\"stale\\":" << d\.stale')
        self.assertIn('\\"oldAnswers\\":" << b(ctx_.config->serveStale)', stats)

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
            self.assertLess(body.index("logged("), body.rindex("completeSlot("), fn)


class AnswerCheckTest(unittest.TestCase):
    """Every answer is checked for the device that gets it (lib/core/dns/answer_check)."""

    service = (ROOT / "src/tasks/dns_service.cpp").read_text(encoding="utf-8")
    policy = (ROOT / "src/app/app_policy.h").read_text(encoding="utf-8")
    main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")

    def body(self, name: str) -> str:
        src = self.service[self.service.index(name) :]
        return src[: src.index("\n}\n")]

    def test_from_the_cache_and_from_an_upstream(self):
        cached = self.body("size_t DnsService::processQuery(")
        self.assertLess(
            cached.index("cache_->lookup(q, "), cached.index("policy_.refuses(q, ")
        )
        self.assertLess(
            cached.index("policy_.refuses(q, "), cached.index("finalizeForClient(")
        )
        answer = self.body("void DnsService::onAnswer(")
        # The cache gets the answer of the upstream: a decision is for one device, now.
        self.assertLess(
            answer.index("cache_->insert(p.q, answer, "),
            answer.index("policy_.refuses(q, "),
        )
        self.assertLess(
            answer.index("policy_.refuses(q, "), answer.index("finalizeForClient(")
        )
        self.assertRegex(answer, r"!p\.rewritten &&\s+policy_\.refuses\(")
        old = self.body("size_t DnsService::staleReply(")
        self.assertLess(
            old.index("cache_->lookupStale(q, "), old.index("policy_.refuses(q, ")
        )
        self.assertLess(
            old.index("policy_.refuses(q, "), old.index("buildStoredReply(")
        )
        self.assertIn("if (!rewriteOf && policy_.refuses(", old)
        self.assertEqual(self.service.count("policy_.refuses("), 3)
        self.assertNotIn("refuses(", self.body("size_t DnsService::processRewrite("))
        self.assertEqual(self.service.count("cache_->insert("), 1)

    def test_the_settings_apply_at_once_and_from_the_start(self):
        live = self.main[self.main.index("void applyLiveConfig(") :]
        self.assertIn(
            "if (gPolicy) gPolicy->setChecks(c.checks);", live[: live.index("\n}\n")]
        )
        self.assertRegex(
            self.main,
            r"gPolicy = new app::AppPolicy\([^;]+;\n\s+gPolicy->setChecks\(gConfig\.checks\);",
        )

    def test_a_refused_query_is_not_counted_twice(self):
        # decide() has counted it and noted the device.
        refuse = self.policy[self.policy.index("bool refuses(") :]
        refuse = refuse[: refuse.index("\n  }\n")]
        self.assertNotIn("record(", refuse)
        self.assertNotIn("checkBanned", refuse)
        self.assertEqual(self.policy.count("clients_.recordRefused(ip)"), 1)


class MdnsNsecTest(unittest.TestCase):
    """The NSEC record in our mDNS replies (src/platform/mdns_nsec.cpp, ARCHITECTURE.md §14)."""

    def setUp(self):
        self.src = (ROOT / "src/platform/mdns_nsec.cpp").read_text(encoding="utf-8")

    def test_only_the_checked_library_is_wrapped(self):
        with tempfile.TemporaryDirectory() as tmp:
            lib = pathlib.Path(tmp) / "libespressif__mdns.a"
            self.assertIn("can't read", mdns_wrap.problem(lib))
            lib.write_bytes(b"another version")
            self.assertIn("is not the espressif/mdns", mdns_wrap.problem(lib))
            known = hashlib.sha256(b"another version").hexdigest()
            with unittest.mock.patch.object(mdns_wrap, "SHA256", known):
                self.assertIsNone(mdns_wrap.problem(lib))

    def test_the_build_stops_or_wraps(self):
        for wrong in ("another library", None):
            env = unittest.mock.MagicMock()
            env.PioPlatform().get_package_dir.return_value = "/libs"
            env.BoardConfig().get.return_value = "esp32s3"
            env.Exit.side_effect = SystemExit
            with (
                unittest.mock.patch.object(
                    mdns_wrap, "problem", return_value=wrong
                ) as p,
                unittest.mock.patch("sys.stderr"),
            ):
                if wrong:
                    self.assertRaises(SystemExit, mdns_wrap.main, env)
                    env.Append.assert_not_called()
                else:
                    mdns_wrap.main(env)
                    env.Append.assert_called_once_with(
                        LINKFLAGS=["-Wl,--wrap=mdns_priv_if_write"]
                    )
            p.assert_called_once_with(
                pathlib.Path("/libs/esp32s3/lib/libespressif__mdns.a")
            )

    def test_the_wrap_is_part_of_the_firmware_build(self):
        ini = (ROOT / "platformio.ini").read_text(encoding="utf-8")
        self.assertIn("    pre:tools/mdns_wrap.py\n", ini)
        self.assertIn(f"espressif/mdns {mdns_wrap.VERSION}", self.src)
        main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
        self.assertRegex(
            main,
            r"platform::setMdnsNsecHost\(gHostname\);\s+if \(MDNS\.begin\(gHostname\)\)",
        )

    def test_anything_unexpected_goes_out_as_it_came(self):
        body = self.src[self.src.rindex("size_t __wrap_mdns_priv_if_write(") :]
        self.assertIn(
            "if (gHost && data && ip_protocol == MDNS_IP_PROTOCOL_V4 && port == 5353 && "
            "len <= sizeof(copy)) {",
            re.sub(r"\s+", " ", body),
        )
        self.assertIn("static uint8_t copy[512];", body)
        # The component's own buffer stays as it is: only a copy grows.
        self.assertIn("dns::appendMdnsNsec(copy, len, sizeof(copy), gHost)", body)
        self.assertRegex(
            body,
            r'if \(longer > len && !hasIpv6\("WIFI_STA_DEF"\) && !hasIpv6\("WIFI_AP_DEF"\)\)\s+'
            r"return __real_mdns_priv_if_write\([^;]+, copy, longer\) == longer \? len : 0;",
        )
        self.assertTrue(
            body.rstrip().endswith(
                "return __real_mdns_priv_if_write(tcpip_if, ip_protocol, ip, port, data, len);\n}"
            )
        )

    def test_any_ipv6_address_counts(self):
        start = self.src.index("bool hasIpv6(")
        body = self.src[start : self.src.index("\n}\n", start)]
        self.assertEqual(
            [line.strip() for line in body.splitlines()[3:]],
            [
                "if (!n) return false;",
                "for (int i = 0; i < LWIP_IPV6_NUM_ADDRESSES; i++)",
                "if (netif_ip6_addr_state(n, i) != IP6_ADDR_INVALID) return true;",
                "return false;",
            ],
        )

    def test_the_station_has_no_ipv6(self):
        # The web server listens on `::`. ARCHITECTURE.md §14 lists what has to come first.
        for p in (ROOT / "src").rglob("*.[ch]*"):
            text = p.read_text(encoding="utf-8")
            self.assertNotRegex(text, r"enableIPv6\(|create_ip6_linklocal\(", p.name)


class PendingUpdateTest(unittest.TestCase):
    """A new image is on trial for its first minutes: the bootloader goes back to the previous
    version at any restart before that. Every restart that somebody asked for waits."""

    MAIN, DASH = "src/main.cpp", "src/web/dashboard.cpp"
    FOLLOW = "src/web/dashboard_follow.cpp"
    # Every way to a restart in src/. A new one belongs into one of these two lists.
    # (file, where its code starts, the call, the exact lines that ask and what follows them,
    #  what must not run before those lines)
    WAIT = [
        (
            MAIN,
            "void maybeScheduledReboot() {",
            "saveAndRestart(why)",
            "\nvoid maybeScheduledReboot() {\n  if (!gHealth.restartAllowed()) return;\n",
            "",
        ),
        (
            MAIN,
            "void webTask(void*) {",
            "ArduinoOTA.handle()",
            "\n    if (gHealth.restartAllowed()) ArduinoOTA.handle();\n",
            "",
        ),
        (
            MAIN,
            "void loop() {",
            "platform::restart(web::kResetReason)",
            "\n  switch (reset.tick(gHealth.restartAllowed(), millis())) {\n"
            "    case diag::WaitingReset::Due::kNow:\n"
            "      gHistory->saveNow();\n"
            "      if (web::resetAccess(gKv)) platform::restart(web::kResetReason);\n"
            "      break;\n",
            "",
        ),
        (
            MAIN,
            "void loop() {",
            'saveAndRestart("static IP not confirmed: back to DHCP")',
            "\n    if (gHealth.restartAllowed() && gIpTrial.expired(millis())) {\n",
            "gIpTrial.",
        ),
        (
            DASH,
            'route("/api/wifi/forget"',
            'saveAndRestart("Wi-Fi forgotten (dashboard)")',
            "\n    if (!guard(Access::kAuth)) return;\n    if (!mayRestart()) return;\n",
            "resetNetwork(|sendText(",
        ),
        (
            DASH,
            'route("/api/reboot"',
            'saveAndRestart("Reboot button (dashboard)")',
            "\n    if (!guard(Access::kAuth)) return;\n    if (!mayRestart()) return;\n",
            "sendText(",
        ),
        (
            DASH,
            "void Dashboard::handleSetConfig() {",
            "saveAndRestart(newIp",
            "\n  const bool restart = config::requiresRestart(*ctx_.config, next);\n"
            "  if (restart && !mayRestart()) return;\n",
            "config::save(|prepare(|addressAnswers(|applyLive(|*ctx_.config = ",
        ),
        (
            DASH,
            "void Dashboard::handleStorageReset() {",
            'saveAndRestart("Empty storage (dashboard)")',
            "\n  if (!mayRestart()) return;\n  if (!diag::allowStorageFormat(*ctx_.kv)) {\n",
            "",
        ),
        (
            DASH,
            "void Dashboard::handleImportDone() {",
            'saveAndRestart("settings imported (dashboard)")',
            "\n  const bool restart = b.hasSettings && config::requiresRestart(*ctx_.config, b.settings);\n"
            "  if (restart && !mayRestart()) return;\n",
            "config::save(|setUrl(|setTime(|applyLive(|*ctx_.config = ",
        ),
        # follow::Follower asks FollowBoard::restartAllowed() before it saves anything (test_follow);
        # this is the last look, in the same call.
        (
            FOLLOW,
            "void Dashboard::followTick() {",
            'saveAndRestart("settings copied from the main blocker")',
            "\n  if (restart && board.restartAllowed()) ",
            "",
        ),
        # Asked when the file starts: it would overwrite the version to go back to.
        (
            DASH,
            "void Dashboard::handleFirmwareUpload() {",
            'saveAndRestart("firmware update (dashboard)")',
            "\n    if (ctx_.health && !ctx_.health->restartAllowed()) {\n"
            "      firmware_.refuse(409, kBeingChecked);\n"
            "      return;\n"
            "    }\n"
            "    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) firmwareFailed();\n",
            "Update.write(|Update.end(",
        ),
    ]
    # Faults of the image that runs (going back is right), before Wi-Fi is up, or the helpers.
    FREE = [
        (MAIN, "platform::restart(why)", 2),  # saveAndRestart(), livenessCheck()
        (MAIN, "esp_ota_mark_app_invalid_rollback_and_reboot()", 2),
        (MAIN, 'platform::restart("Wi-Fi down for 10 min")', 1),
        (MAIN, 'platform::restart("software watchdog stopped")', 1),
        (DASH, "platform::restart(why)", 1),
        ("src/web/portal.cpp", "platform::restart(kResetReason)", 1),
        (
            "src/web/portal.cpp",
            'platform::restart("BOOT button: back to the previous firmware")',
            1,
        ),
        ("src/web/portal.cpp", 'platform::restart("Wi-Fi setup saved")', 1),
        (
            "src/web/portal.cpp",
            'platform::restart("setup portal: retrying Wi-Fi")',
            1,
        ),
        ("src/platform/hung_start.cpp", "esp_restart_noos()", 1),
        ("src/platform/restart_info.cpp", "esp_restart()", 1),
    ]
    CALLS = (
        r"(?<!void )(?<!Dashboard::)\b(?:platform::restart|saveAndRestart|ESP\.restart|esp_restart\w*"
        r"|esp_\w*reboot|ArduinoOTA\.handle)\((?:newIp|[^()]|\([^()]*\))*?\)"
    )

    @staticmethod
    def code(path):
        text = (ROOT / path).read_text(encoding="utf-8")
        return re.sub(r"(?m)(?:^|[ \t]+)//.*$", "", text)

    def test_every_way_to_a_restart_is_known(self):
        found = []
        for path in sorted((ROOT / "src").rglob("*")):
            if path.suffix not in (".cpp", ".h") or path.name.startswith("secrets"):
                continue
            name = path.relative_to(ROOT).as_posix()
            for call in re.findall(self.CALLS, self.code(name)):
                found.append((name, call[:20] if "newIp" in call else call))
        known = [(w[0], w[2]) for w in self.WAIT]
        known += [(f, c) for f, c, n in self.FREE for _ in range(n)]
        self.assertEqual(sorted(found), sorted(known))

    def test_a_restart_that_was_asked_for_waits_for_the_check(self):
        # The exact lines: a question whose answer is ignored, or that is only asked for some of
        # the settings, contains all the right words.
        for name, start, call, ask, later in self.WAIT:
            with self.subTest(call=call):
                src = self.code(name)
                self.assertEqual(src.count(start), 1)
                part = src[max(0, src.index(start) - 1) :]
                self.assertIn(ask, part[: part.index("\n}\n")])
                self.assertLess(part.index(ask), part.index(call) + len(call))
                before = part[: part.index(ask)]
                for word in filter(None, later.split("|")):
                    self.assertNotIn(word, before)

    def test_a_follower_asks_the_same(self):
        self.assertIn(
            "bool restartAllowed() override { return !d_.ctx_.health || "
            "d_.ctx_.health->restartAllowed(); }",
            self.code(self.FOLLOW),
        )

    def test_only_the_check_ends_the_trial(self):
        main = self.code(self.MAIN)
        self.assertEqual(main.count("esp_ota_mark_app_valid_cancel_rollback()"), 1)
        self.assertEqual(main.count("otaPending.store("), 3)  # at boot, and there twice
        self.assertIn("gHealth.otaPending.store(platform::pendingVerify());", main)
        self.assertRegex(
            main,
            r"static bool done = false;\s+if \(done\) return;\s+"
            r"if \(!platform::pendingVerify\(\)\) \{\s+gHealth\.otaPending\.store\(false\);\s+done = true;",
        )
        self.assertRegex(
            main,
            r"case diag::OtaVerdict::kMarkValid:\s+"
            r"if \(esp_ota_mark_app_valid_cancel_rollback\(\) != ESP_OK\) break;\s+"
            r"gHealth\.otaPending\.store\(false\);",
        )
        self.assertRegex(
            self.code("src/web/dashboard.h"),
            r"bool restartAllowed\(\) const \{ return !otaPending\.load\(\); \}",
        )
        dash = self.code(self.DASH)
        self.assertNotIn("otaPending.store(", dash)
        helper = dash[dash.index("bool Dashboard::mayRestart() {") :]
        self.assertRegex(
            helper[: helper.index("\n}\n")],
            r"^bool Dashboard::mayRestart\(\) \{\n"
            r"  if \(!ctx_\.health \|\| ctx_\.health->restartAllowed\(\)\) return true;\n"
            r"  sendText\(409, kBeingChecked\);\n  return false;$",
        )

    def test_a_busy_web_task_undoes_no_update(self):
        # Any LAN host can keep it busy. What the excuse does: test_diag.
        main = self.code(self.MAIN)
        self.assertIn(
            "\n  const char* stuck = gLiveness.check(gHealth.restartAllowed() ? -1 : gWebAlive);\n"
            "  if (!stuck) return;\n",
            main[main.index("void livenessCheck(void*) {") :],
        )

    def test_a_short_loss_of_wifi_undoes_no_update(self):
        # What OtaOutage does: test_diag.
        self.assertIn(
            "\n  static diag::OtaOutage outage;\n"
            "  in.outageMs = outage.tick(in.wifi && in.dnsRunning, in.uptimeMs);\n",
            self.code(self.MAIN),
        )

    def test_the_boot_button_is_remembered_until_then(self):
        # The hold is reported once, on release: asking after it would lose it. How long it is
        # remembered: diag::WaitingReset, tested natively.
        loop = self.code(self.MAIN)
        loop = loop[loop.index("void loop() {") :]
        self.assertRegex(
            loop,
            r"\n  static diag::WaitingReset reset;\n"
            r"  if \(platform::bootButtonHeld\(\)\) \{\n    reset\.ask\(millis\(\)\);",
        )
        self.assertEqual(loop.count("reset.tick("), 1)

    def test_the_boot_button_erases_nothing_before_the_wifi_is_up(self):
        # The restart goes back, and the setup of 0.10.0 can lose the Wi-Fi password.
        portal = self.code("src/web/portal.cpp")
        self.assertRegex(
            portal,
            r"\nvoid resetIfBootHeld\(hal::IKeyValueStore& kv\) \{\n"
            r"  if \(!platform::bootButtonHeld\(\)\) return;\n"
            r"  if \(platform::pendingVerify\(\)\) \{\n"
            r"    Serial\.println\([^\n]*\);\n"
            r"    platform::restart\([^\n]*\);\n  \}\n"
            r"  if \(resetAccess\(kv\)\) platform::restart\(kResetReason\);\n\}",
        )

    def test_the_owner_counts_only_after_a_whole_request(self):
        dash, main = self.code(self.DASH), self.code(self.MAIN)
        self.assertEqual(dash.count("owner_.loggedIn()"), 1)
        check = dash[
            dash.index("\nDashboard::Check Dashboard::check(Access access) {") :
        ]
        check = check[: check.index("\n}\n") + 3]
        # The last line but one: after the login, and never for the public or the help page.
        self.assertTrue(
            check.endswith('\n  owner_.loggedIn();\n  return {true, 200, ""};\n}\n')
        )
        self.assertLess(
            check.index("if (access == Access::kPublic) return {true"),
            check.index("owner_.loggedIn()"),
        )
        self.assertRegex(
            dash,
            r"\nbool Dashboard::uploadTimedOut\(\) \{\n  owner_\.dropped\(\);",
        )
        self.assertEqual(main.count("requestEnded()"), 1)
        self.assertIn(
            "\n    gServer.handleClient();\n    gDashboard->requestEnded();\n", main
        )
        self.assertRegex(
            self.code("src/web/dashboard.h"),
            r"void requestEnded\(\) \{\s+uploading_\.store\(false\);\s+owner_\.requestEnded\(millis\(\)\);",
        )
        self.assertRegex(
            main,
            r"in\.webAnswers = in\.wifi && in\.dnsRunning && in\.uptimeMs > diag::kOtaHealthyAfterMs &&\s+"
            r"\(gDashboard->ownerAnswered\(\) \|\| dashboardAnswers\(\)\);",
        )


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
        for later in (
            "stats_.",
            "logged(",
            "dns::planQuery(",
            "cache_->",
            "notCached(",
        ):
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
        scripts = [p.split("</script>")[0] for p in self.pages.split("<script>")[1:]]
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
            r"if \(!platform::bootButtonHeld\(\)\) return;[\s\S]{0,250}?\n  "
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
            r"case diag::WaitingReset::Due::kNow:\s+"
            r"gHistory->saveNow\(\);[^\n]*\s+"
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

    def test_strongest_access_point_without_hopping(self):
        # Chosen by the driver from what passes the threshold above, so the choice can't bypass it.
        src = (ROOT / "src/web/portal.cpp").read_text(encoding="utf-8")
        join = src[src.index("\nbool connectWifi(") :]
        join = join[: join.index("\n}\n")]
        for call in (
            "WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);",
            "WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);",
        ):
            self.assertLess(join.index(call), join.index("WiFi.begin("))
        # No fixed access point, or the board waits for that one when another is there.
        self.assertIn("WiFi.begin(saved.ssid, saved.password);", join)
        # A working connection is never given up for a better one: only the supervisor
        # disconnects, and only when its retry is due. Searches belong to the setup.
        code = {
            p.name: p.read_text(encoding="utf-8")
            for ext in ("cpp", "h")
            for p in sorted((ROOT / "src").rglob("*." + ext))
        }
        both = "".join(code.values())
        for call in ("esp_wifi_disconnect(", "esp_wifi_connect("):
            self.assertEqual(both.count(call), code["main.cpp"].count(call) or -1, call)
        self.assertRegex(
            code["main.cpp"],
            r"if \(st\.action == util::WifiAction::kReconnect\) \{\n[^}]*esp_wifi_disconnect\(\);"
            r"[^}]*esp_wifi_connect\(\);",
        )
        self.assertNotIn("WiFi.reconnect(", both)
        for name, text in code.items():
            if name != "portal.cpp":
                self.assertNotIn("esp_wifi_scan_start(", text, name)
                self.assertNotIn("scanNetworks(", text, name)


class BoardButtonAndLightTest(unittest.TestCase):
    MAIN = (ROOT / "src/main.cpp").read_text(encoding="utf-8")

    def body(self, signature):
        text = self.MAIN[self.MAIN.index("\n" + signature) :]
        return text[: text.index("\n}\n")]

    def test_a_short_press_pauses_only_from_the_running_blocker(self):
        press = self.body("void waitForPauseButton() {")
        # Off: nothing is read, and a press before switching it on doesn't count later.
        self.assertRegex(
            press,
            r"if \(!gButtonPause\.load\(\)\) \{\n    button\.reset\(\);\n    delay\(50\);\n    return;",
        )
        self.assertIn("else if (button.mayPause(millis())) {", press)
        loop = self.MAIN[self.MAIN.index("\nvoid loop() {") :]
        self.assertTrue(loop.rstrip().endswith("waitForPauseButton();\n}"))
        # The hold for the reset is looked at first, in the same round.
        self.assertLess(
            loop.index("platform::bootButtonHeld()"),
            loop.index("waitForPauseButton();"),
        )
        # In the setup a short press confirms it, and means nothing else.
        portal = (ROOT / "src/web/portal.cpp").read_text(encoding="utf-8")
        self.assertNotIn("pauseButton", portal)
        self.assertNotIn("PauseButton", portal)
        self.assertEqual(self.MAIN.count("pauseButtonPressed("), 1)

    def test_settings_apply_at_once(self):
        live = self.body("void applyLiveConfig(const config::AppConfig& c) {")
        self.assertIn("gButtonPause.store(c.buttonPause);", live)
        self.assertIn("platform::statusLight().configure(c.light, c.lightPin);", live)

    def test_the_light_never_holds_up_dns(self):
        # Not from the DNS tasks, and no wait without a limit.
        for path in sorted((ROOT / "src/tasks").glob("*")):
            self.assertNotIn("statusLight", path.read_text(encoding="utf-8"), path)
        light = (ROOT / "src/platform/status_light.cpp").read_text(encoding="utf-8")
        self.assertIn("rmtWrite(pin, bits, 24, kWriteTimeoutMs)", light)
        for call in ("rgbLedWrite(", "neopixelWrite(", "RMT_WAIT_FOR_EVER"):
            self.assertNotIn(call, light)
        self.assertEqual(self.MAIN.count("statusLight().tick("), 1)
        self.assertIn(
            "showLight(i == 0);", self.body("void wifiSupervisorTask(void*) {")
        )

    def test_the_access_point_is_only_shown_after_the_login(self):
        dash = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
        self.assertEqual(dash.count("ap.bssid"), 1)
        stats = dash[dash.index("\nvoid Dashboard::handleStats() {") :]
        self.assertTrue(
            stats.startswith(
                "\nvoid Dashboard::handleStats() {\n  if (!guard(Access::kRead)) return;"
            )
        )
        self.assertLess(stats.index("ap.bssid"), stats.index("\n}\n"))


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

    def test_pictures_of_the_installer_are_deployed(self):
        page = (ROOT / "installer/index.html").read_text()
        script = (ROOT / "tools/build_site.sh").read_text()
        names = re.findall(r'<img\b[^>]*\bsrc="([^"]+)"', page)
        self.assertIn("hero.webp", names)
        for name in names:
            self.assertTrue((ROOT / "docs/img" / name).is_file(), name)
            self.assertIn(f'docs/img/{name}" "$site/"', script)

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
  const help0 = await get('/api/help');
  const reply = (id, name, answer) => post('/api/help/answer', {id, name, answer});
  out.help = [help0.on, help0.asks.length, help0.asks.map(q => [q.state, q.outcome, !!q.limited].join()), (await get('/api/stats')).help.waiting];
  // While an hour runs only "always" is left.
  await post('/api/rules/add', {list: 'allow', d: 'app-measurement.com', s: '3600'});
  out.helpOpen = (await reply(1, 'app-measurement.com', 'hour')).join(' ');
  await post('/api/rules/remove', {list: 'allow', d: 'app-measurement.com'});
  out.helpAnswers = [(await reply(2, 'www.tiktok.com', 'always'))[0], (await reply(1, 'other.example', 'no'))[0],
    (await reply(1, 'app-measurement.com', 'maybe'))[0], (await reply(1, 'app-measurement.com', 'hour')).join(' '),
    (await reply(1, 'app-measurement.com', 'no'))[0], (await reply(2, 'www.tiktok.com', 'no'))[0]];
  const help1 = (await get('/api/help')).asks;
  out.helpAfter = [help1[0].state, help1[0].left > 3590, help1[1].state, (await get('/api/stats')).help.waiting];
  out.helpClear = (await post('/api/help/clear', {unknown: '1'}))[1];
  out.helpCleared = (await get('/api/help')).asks.map(q => q.id);
  await post('/api/rules/remove', {list: 'allow', d: 'app-measurement.com'});
  // The switch in the settings: off clears the requests, as on the board.
  await post('/api/config', {help: '0'});
  const off = await get('/api/help');
  out.helpOff = [off.on, off.asks.length, (await get('/api/stats')).help];
  await post('/api/config', {help: '1'});
  out.helpOn = [(await get('/api/help')).on, (await get('/api/help')).asks.length];
  out.version = s0.version;
  out.updateUrl = s0.updateUrl;
  out.lastAttempt = s0.blocklist.lastAttempt;
  const health = await get('/api/health');
  out.health = health.ok && health.issues.length === 0 && health.version === s0.version;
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
  await post('/api/rules/add', {list: 'block', d: 'pix*.example.net'});
  const star = await get('/api/why?name=a.pix7.example.net');
  out.pattern = [star.next.by, star.next.rule, (await post('/api/rules/add', {list: 'block', d: '*'}))[0]].join();
  await post('/api/rules/remove', {list: 'block', d: 'pix*.example.net'});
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
  // Removing what isn't there is refused, like on the board.
  out.gone = [(await post('/api/rules/remove', {list: 'block', d: 'nobody.example'}))[0],
    (await post('/api/rewrites/remove', {d: 'nobody.home', t: '192.168.1.1'}))[0]];
  // A backup brings back names and pauses, and leaves both alone if it has neither.
  const people = async () => JSON.stringify((await get('/api/stats')).clients.map(c => [c.ip, c.mac, c.name, c.type, c.banned]).sort());
  const bring = async o => { const fd = new FormData(); fd.append('f', new Blob([JSON.stringify({format: 'esp32-s3-adblock-settings', version: 1, ...o})]), 's.json'); return (await fetch('/api/settings/import', {method: 'POST', body: fd})).status };
  const before = await people(), kept = await get('/api/settings/export');
  await set('192.168.1.23', 'Other', 'phone'); await post('/api/clients/ban', {ip: '192.168.1.23'});
  const other = await people(); await bring({}); await bring({...kept, format: 'adblock-settings'}); await bring({...kept, version: 2}); const same = await people() === other;
  await bring(kept); out.restored = [before !== other, same, await people() === before];
  out.otherFormat = [exported.format, await bring({format: 'adblock-settings'}), await bring({format: undefined}), await bring({version: 2}), await bring({})];
  const ban = async o => (await post('/api/clients/ban', o)), now1 = async () => (await get('/api/stats')).clients.filter(c => !c.seen && c.banned).map(c => [c.ip, c.mac, c.key]);
  const some = (await get('/api/stats')).clients.length;
  out.unseen = [await ban({ip: '192.168.1.201'}), await ban({ip: '192.168.1.202'}), await ban({mac: '02:00:00:00:00:77'}), await now1(), await ban({ip: '192.168.1.201'}), await ban({ip: '192.168.1.202'}), await ban({mac: '02:00:00:00:00:77'}), (await get('/api/stats')).clients.length - some];
  out.unseenBad = [await ban({ip: '127.0.0.1'}), await ban({ip: '1.2.3'}), await ban({mac: '01:00:00:00:00:77'}), await ban({mac: 'x'})].map(r => r[0]);
  { const s = await get('/api/stats'), h = await get('/api/history'); out.allowedAndBlocked = h.today.top.map(x => x.d).filter(d => s0.rules.allow.includes(d)); out.allow0 = s0.rules.allow.length }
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
  out.removed = [(await pform('remove', {id: 1, was: 'Kids'}))[1], (await pform('remove', {id: 3, was: 'Guests'}))[1]];
  out.family = (await get('/api/stats')).family;
  const source = async () => (await get('/api/stats?view=live')).blocklist.source;
  const url = s0.blocklist.url, file = new FormData();
  file.append('f', new Blob(['x']), 'my.bin');
  const upload = () => fetch('/api/blocklist/upload', {method: 'POST', body: file});
  const imports = async u => {
    const fd = new FormData();
    fd.append('f', new Blob([JSON.stringify({format: 'esp32-s3-adblock-settings', version: 1, blocklist: {url: u, time: '03:00'}})]), 's.json');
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
  // Not simply the newest: at night that may be one of a device whose bedtime it is.
  const led = (await get('/api/log?q=data.shop.example&outcome=blocked')).records.find(r => r.by === 'cname') || {}; out.ledTo = [led.by, led.leadsTo];
  out.logSince = (await get('/api/log?since=' + l0.newest)).records.length < 10;
  out.logBad = [await get('/api/log?limit=0'), await get('/api/log?client=x'), await get('/api/log?nope=1')];
  const h0 = await get('/api/history');
  const keys = o => Object.keys(o).sort().join();
  out.histKeys = [keys(h0), keys(h0.today), keys(h0.today.devices[0] || {})];
  out.histHours = h0.hours.length === 192 && h0.hours.every((h, i, a) => h.length === 8 && h.every(Number.isInteger)
    && (!i || h[0] === a[i - 1][0] + 3600) && h[1] >= h[2] + h[3] + h[4]);
  const d0 = h0.days, dayNow = Math.floor((h0.now - new Date(h0.now * 1000).getTimezoneOffset() * 60) / 86400);
  out.histDays = d0.length === 30 && d0.every((d, i) => d.length === 5 && d.every(Number.isInteger) && d[0] === dayNow - 30 + i
    && d[1] > d[2] && d[2] > 0 && d[3] <= d[4] && d[4] >= 23 && d[4] <= 25) && d0.filter(d => d[3] < d[4]).length === 1;
  // Yesterday is the sum of its hours, as on the board (each hour is rounded down).
  const ymd = h0.hours.filter(h => Math.floor((h[0] - new Date(h[0] * 1000).getTimezoneOffset() * 60) / 86400) === dayNow - 1);
  out.histDaysFit = Math.abs(ymd.reduce((s, h) => s + h[1], 0) - d0[29][1]) <= 25;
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
  // What a tab of an older visit doesn't have, and what the dashboard reads for its newer parts.
  const cfg = await get('/api/config'), s9 = await get('/api/stats?view=live');
  out.stale = [cfg.stale, s0.dns.stale > 0 && s0.dns.stale < s0.dns.cacheHits];
  out.newer = [cfg.btn_pause, cfg.led, cfg.led_pin, cfg.cname, cfg.rebind, cfg.key, cfg.key_used, s9.signedUpdates, s9.follow, s9.wifi.weak, s9.wifi.bssid.startsWith('02:00:5e'), s9.dns.disguised > 0, s9.dns.rebind];
  out.settingTexts = [await post('/api/config', {led: 'x'}), await post('/api/config', {led_pin: 5}), (await post('/api/config', {led_pin: 38, led: 'always', btn_pause: 1}))[0]];
  const cfg2 = await get('/api/config'); out.settingsKept = [cfg2.btn_pause, cfg2.led, cfg2.led_pin];
  const lead = async n => { const w = await get('/api/why?name=' + n); return [w.outcome, w.by, w.leadsTo || ''] };
  out.leads = [await lead('data.shop.example'), await lead('camera.example')];
  await post('/api/config', {cname: 0, rebind: 1}); out.leads.push(await lead('data.shop.example'), await lead('camera.example')); await post('/api/config', {cname: 1, rebind: 0});
  await add({d: 'data.shop.example'}); out.leads.push(await lead('data.shop.example')); await post('/api/rules/remove', {list: 'allow', d: 'data.shop.example'});
  const foundOnes = async () => (await get('/api/stats')).clients.filter(c => 'found' in c || 'foundType' in c).map(c => [c.name, c.type, c.found || '', c.foundType || '']);
  const saved = async () => (await get('/api/settings/export')).devices.length;
  out.found = [cfg.find_names, await foundOnes(), await saved(), await post('/api/config', {find_names: 0}), await foundOnes(), (await get('/api/config')).find_names, (await post('/api/config', {find_names: 1}))[0], await foundOnes(), await saved()];
  const k1 = await post('/api/key/new'); out.key = [k1, (await post('/api/key/new'))[0], (await post('/api/key/new', {replace: 1}))[0], (await get('/api/config')).key, 'key' in (await get('/api/settings/export')).settings, (await post('/api/key/remove'))[0], (await get('/api/config')).key];
  const role = async () => { const x = await get('/api/follow'); return [x.role, (await get('/api/stats')).follow, x.main ? x.main.seen : x.follow ? x.follow.state : ''] };
  out.pair = [await role(), (await post('/api/follow/key'))[0], await role(), (await post('/api/follow/start', {address: '192.168.1.5', key: 'A'.repeat(28)}))[0], (await post('/api/follow/key/remove'))[0], await role()];
  const start = async (address, key = 'DEM0-2K7X-9QRT-4HNV-6WPB-3CJM-8YZA') => (await post('/api/follow/start', {address, key}))[0];
  out.pairBad = [await start('8.8.8.8'), await start('192.168.1.53'), await start('192.168.1.5', 'x'), (await post('/api/follow/now'))[0]];
  out.pairOn = [await start('192.168.1.5'), await role(), (await post('/api/follow/key'))[0]];
  const real = Date.now; Date.now = () => real() + 5000; out.pairOn.push(await role(), (await post('/api/follow/now'))[0], (await post('/api/follow/stop'))[0], await role()); Date.now = real;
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
  // The page posts with XMLHttpRequest, to see how far an upload is.
  out.xhr = await new Promise(done => {
    const x = new XMLHttpRequest(), parts = [];
    x.upload.onprogress = e => parts.push(e.loaded / e.total);
    x.open('POST', '/api/firmware');
    x.setRequestHeader('X-Requested-With', 'adblock');
    x.onload = () => done([x.status, parts.length > 3 && parts.at(-1) === 1, !!x.responseText]);
    const fd = new FormData();
    fd.append('f', new Blob(['0123456789']), 'firmware.bin');
    x.send(fd);
  });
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
        app = (self.out / "app.js").read_text(encoding="utf-8")
        self.assertEqual(app.strip(), app_script())
        head = (self.out / "head.js").read_text(encoding="utf-8")
        self.assertEqual(head.strip(), inline_scripts(dashboard())[0].strip())
        # The page is in a folder there: the font next to it, no address from the root.
        name = font_name(FONT.read_bytes())
        self.assertIn(f"url({name})", re.sub("[\"']", "", html))
        self.assertEqual((self.out / name).read_bytes(), FONT.read_bytes())
        self.assertNotRegex(html, r"""(src|href)=["']?/|url\(["']?/""")

    def test_links_into_the_demo_lead_somewhere(self):
        # An unknown name after the # opens Home without a word.
        main = (ROOT / "src/web/page/main.js").read_text(encoding="utf-8")
        nav = re.search(r"const NAV = \[(.*?)\n\];", main, re.S).group(1)
        pages = set(re.findall(r'\["(\w+)", "', nav))
        html = (self.out / "index.html").read_text(encoding="utf-8")
        banner = re.search(r"<div class=demo .*?</div>", html, re.S).group(0)
        links = re.findall(r"href=[\"']?(?:\?see=\w+)?#(\w+)", banner)
        self.assertEqual(links, ["devices", "activity", "settings"])
        for path in ("README.md", "installer/index.html"):
            found = re.findall(
                r"demo/(?:\?see=\w+)?#(\w+)", (ROOT / path).read_text("utf-8")
            )
            self.assertTrue(found, path)
            links += found
        self.assertEqual(set(links) - pages, set())
        # What the links promise is on these pages.
        api = (ROOT / "installer/demo/api.js").read_text(encoding="utf-8")
        self.assertIn('name: "Kids"', api)
        settings = (ROOT / "src/web/page/settings.js").read_text(encoding="utf-8")
        self.assertIn('head("Appearance")', settings)
        self.assertIn('head("Privacy")', settings)
        # ?see= names a card that api.js knows, on the page after the #.
        cards = dict(re.findall(r'(\w+): \["#(\w+)", "\w+"\]', api))
        texts = [banner] + [
            (ROOT / p).read_text("utf-8") for p in ("README.md", "installer/index.html")
        ]
        for see, page in re.findall(r"\?see=(\w+)#(\w+)", " ".join(texts)):
            self.assertEqual(cards.get(see), page)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_links_into_the_demo_scroll_once(self):
        api = (ROOT / "installer/demo/api.js").read_text(encoding="utf-8")
        block = api[api.index("  const CARDS = {") : api.rindex("})();")]
        js = r"""
        const assert = require('node:assert/strict');
        // Each step is what the page shows at one look: [scrollY, top of the card on the page].
        const visit = (search, hash, steps) => {
          let tick, jumps = 0, now = [0, 0];
          const card = {scrollIntoView: () => jumps++};
          const h2 = {textContent: 'Kids', closest: () => card,
            getBoundingClientRect: () => ({top: now[1] - now[0]})};
          new Function('location', 'document', 'setInterval', 'clearInterval', 'at', `
            with (at) { ${BLOCK} }`)({search, hash}, {querySelectorAll: () => [h2]},
            fn => { tick = fn; return 1 }, () => { tick = 0 }, {get scrollY() { return now[0] }});
          for (now of steps) if (tick) tick();
          return [jumps, !!tick];
        };
        const still = [[0, 700], [0, 700], [0, 700]];
        assert.deepEqual(visit('?see=family', '#devices', still), [1, false]);
        assert.deepEqual(visit('?see=family', '#devices', [[0, 500], [0, 700]]), [0, true]);
        // The visitor scrolled between two looks: no jump.
        assert.deepEqual(visit('?see=family', '#devices', [[0, 700], [90, 700], [0, 700]]), [0, false]);
        for (const see of ['', '?see=', '?see=other', '?see=constructor', '?see=__proto__', '?see=toString'])
          assert.deepEqual(visit(see, '#devices', still), [0, false], see);
        """.replace("${BLOCK}", "${" + json.dumps(block) + "}")
        r = subprocess.run(
            ["node", "-e", js], capture_output=True, text=True, timeout=30
        )
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])

    def test_deployed_and_linked(self):
        script = (ROOT / "tools/build_site.sh").read_text(encoding="utf-8")
        self.assertIn('tools/build_demo.py" "$site/demo"', script)
        html = (ROOT / "installer/index.html").read_text(encoding="utf-8")
        self.assertIn('href="demo/"', html)

    @unittest.skipUnless(shutil.which("node"), "node not installed")
    def test_states_of_the_profiles(self):
        code = r"""
        const out = {}, s = await get('/api/stats'), h = await get('/api/health'), p = await get('/api/profiles');
        out.is = [s.timeSynced, s.family.incomplete, p.clock, p.incomplete, h.issues];
        await post('/api/profiles/pause', {id: 1, minutes: 0});
        out.pause = [(await post('/api/profiles/pause', {id: 1, minutes: 30}))[0], (await post('/api/profiles/pause', {id: 1, minutes: 'until_resumed'}))[0]];
        const mac = '50:ec:50:0d:77:2a';
        out.shared = [(await post('/api/profiles/device', {id: 1, device: mac}))[0], (await post('/api/profiles/device', {id: 1, device: '192.168.1.41'}))[0], (await get('/api/stats')).clients.filter(c => c.mac === mac).map(c => c.profile || 0)];
        out.reset = [(await post('/api/profiles/reset'))[0], (await get('/api/profiles')).incomplete];
        console.log(JSON.stringify(out));
        })();"""
        start = DEMO_HARNESS.index("  const out = {}")
        for state, want in {
            "": {
                "is": [True, False, True, False, []],
                "pause": [200, 200],
                "shared": [400, 200, [0, 1]],
                "reset": [409, False],
            },
            "noclock": {
                "is": [False, False, False, False, ["clock_unsynced"]],
                "pause": [409, 200],
                "shared": [400, 200, [0, 1]],
                "reset": [409, False],
            },
            "damaged": {
                "is": [True, True, True, True, ["profiles_incomplete"]],
                "pause": [507, 507],
                "shared": [507, 507, [0, 0]],
                "reset": [200, False],
            },
        }.items():
            js = DEMO_HARNESS[:start].replace("/demo/')", f"/demo/?state={state}')")
            r = subprocess.run(
                ["node", "-e", js + code, str(self.out / "api.js")],
                capture_output=True,
                text=True,
            )
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(json.loads(r.stdout), want, state)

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
        self.assertTrue(res["health"])
        self.assertRegex(res["lastAttempt"], r"^\d{4}-\d\d-\d\d \d\d:\d\d")
        self.assertTrue(0.1 < res["blockedShare"] < 0.4, res)
        self.assertTrue(res["sumOk"])
        self.assertGreater(res["config"], 15)
        self.assertEqual(
            res["newer"],
            [False, "off", 48, True, False, False, -1, True, "none", False, True]
            + [True, 0],
        )
        # What was found is never the owner's, not in a backup, and gone with the setting.
        self.assertEqual(res["stale"], [True, True])
        on, some, saved, off, none, now, again, back, saved2 = res["found"]
        self.assertEqual([on, off[0], none, now, again], [True, 200, [], False, 200])
        self.assertEqual([back, saved2], [some, saved])
        self.assertGreaterEqual(len(some), 3)
        self.assertTrue(all(f[:2] == ["", ""] for f in some), some)
        # One of them only says what it is.
        self.assertIn(["", "", "", "smart"], some)
        self.assertEqual(
            res["settingTexts"],
            [
                [400, "Status light: choose off, problems or always."],
                [400, "Status light: its pin can only be 48 or 38."],
                200,
            ],
        )
        self.assertEqual(res["settingsKept"], [True, "always", 38])
        target = "eu.collect.adtech.example"
        self.assertEqual(
            res["leads"],
            [
                ["blocked", "blocklist", target],
                ["forwarded", "none", ""],
                ["forwarded", "none", ""],
                ["blocked", "rebind", "192.168.1.47"],
                ["forwarded", "allow", ""],
            ],
        )
        self.assertEqual(res["ledTo"], ["cname", target])
        self.assertEqual(
            res["key"][0],
            [200, '{"key":"ab_0123456789abcdef0123456789abcdef01234567"}'],
        )
        self.assertEqual(res["key"][1:], [409, 200, True, False, 200, False])
        none, main = ["none", "none", ""], ["main", "main", None]
        self.assertEqual(res["pair"], [none, 200, main, 409, 200, none])
        self.assertEqual(res["pairBad"], [400, 400, 400, 409])
        self.assertEqual(
            res["pairOn"],
            [200, ["none", "none", "connecting"], 409]
            + [["follower", "follower", "ok"], 200, 200, none],
        )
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
        self.assertEqual(res["exported"], "allow,allowPatterns,block,blockPatterns")
        self.assertEqual(res["pattern"], "block,pix*.example.net,400")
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
        self.assertEqual(
            sorted(res["exportedDevices"][2]), ["ip", "mac", "name", "type"]
        )
        self.assertEqual(res["gone"], [400, 404])
        self.assertEqual(res["restored"], [True, True, True])
        self.assertEqual(
            res["otherFormat"], ["esp32-s3-adblock-settings", 400, 400, 400, 200]
        )
        header = (ROOT / "lib/core/config/backup.h").read_text(encoding="utf-8")
        self.assertIn(f'kBackupFormat = "{res["otherFormat"][0]}"', header)
        on, off = [200, "banned"], [200, "unbanned"]
        rows = [
            ["192.168.1.201", "", "ip"],
            ["192.168.1.202", "", "ip"],
            ["", "02:00:00:00:00:77", "mac"],
        ]
        self.assertEqual(res["unseen"], [on, on, on, rows, off, off, off, 0])
        self.assertEqual(res["unseenBad"], [400] * 4)
        self.assertEqual([res["allow0"], res["allowedAndBlocked"]], [2, []])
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
                "allow,bedtimes,block,devices,helpPause,id,name,safeSearch,services,state,youtube",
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
        self.assertEqual(res["profileNew"], [200, '{"id":3}'])
        self.assertEqual(
            res["moved"],
            [["192.168.1.12", 3], ["192.168.1.31", 2], ["192.168.1.32", 1]],
        )
        self.assertEqual(
            res["exportedProfile"],
            "allow,bedtimes,block,devices,helpPause,name,safeSearch,services,youtube",
        )
        self.assertEqual(res["toEveryone"], "the device is at Everyone, without limits")
        self.assertEqual(
            res["removed"],
            [
                "Kids removed; 1 device is back at Everyone, without limits",
                "Guests removed",
            ],
        )
        self.assertEqual(res["family"], {"profiles": 1, "incomplete": False})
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
        self.assertEqual(res["histKeys"][0], "days,hours,now,today,you")
        self.assertEqual(res["histKeys"][1], "devices,devicesOn,names,since,top")
        self.assertIn(
            res["histKeys"][2], ("b,ip,mac,n,name,type", "")
        )  # "": just after midnight
        for k in ("Hours", "Days", "DaysFit", "Now", "Sorted", "Anon", "Off"):
            self.assertTrue(res["hist" + k], "hist" + k)
        self.assertEqual(res["loggedOutHistory"], 401)
        self.assertEqual(res["loggedOutLog"], 401)
        self.assertEqual(res["firmware"], 400)  # never pretends to flash
        self.assertEqual(
            res["help"],
            [True, 2, ["waiting,blocked,false", "waiting,blocked,true"], 2],
        )
        self.assertEqual(
            res["helpOpen"],
            "409 This site is open for 60 more minutes. Always allow it, or answer when they are over.",
        )
        self.assertEqual(
            res["helpAnswers"],
            [409, 404, 400, "200 app-measurement.com is allowed for 1 h", 409, 200],
        )
        self.assertEqual(res["helpAfter"], ["hour", True, "no", 0])
        self.assertEqual(
            res["helpClear"],
            "the requests of devices without a name from you or a profile are gone",
        )
        self.assertEqual(res["helpCleared"], [2])
        self.assertEqual(res["helpOff"], [False, 0, {"on": False, "waiting": 0}])
        self.assertEqual(res["helpOn"], [True, 0])
        self.assertEqual(res["xhr"], [400, True, True])
        self.assertTrue(res["rebootReset"])
        self.assertEqual(res["loggedOut"], 401)
        self.assertEqual(res["loggedOutLive"], 401)
        self.assertEqual(res["loggedOutSettings"], 401)
        self.assertEqual(res["login"], 200)
        self.assertTrue(res["back"])


if __name__ == "__main__":
    unittest.main()
