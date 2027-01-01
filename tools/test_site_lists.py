"""The three lists of the Pages site (site_lists.py), against a pretend web."""

import contextlib
import hashlib
import io
import json
import pathlib
import struct
import tempfile
import time
import unittest
from unittest import mock

import build_blocklist
import site_lists
from build_blocklist import encode_v2

ROOT = pathlib.Path(__file__).resolve().parent.parent
PAGES = "https://denzilrdz.github.io/esp32-s3-adblock/"
LEGACY = "https://github.com/denzilrdz/esp32-s3-adblock/releases/download/blocklist/blocklist.bin"
STEVENBLACK, LIGHT = build_blocklist.DEFAULT_SOURCES
HAGEZI = "https://gitlab.com/hagezi/mirror/-/raw/main/dns-blocklists/wildcard/"
HAGEZI_2 = (
    "https://codeberg.org/hagezi/mirror2/raw/branch/main/dns-blocklists/wildcard/"
)
PRO = HAGEZI + "pro-onlydomains.txt"
STRONGER = HAGEZI + "pro.plus-onlydomains.txt"
THREATS = HAGEZI + "tif.mini-onlydomains.txt"
FILES = ["blocklist.bin", "blocklist-balanced.bin", "blocklist-strong.bin"]


def names(prefix, n):
    return {"%s%d.example" % (prefix, i) for i in range(n)}


def text(domains):
    return "\n".join(sorted(domains)).encode()


def hosts(domains):
    return "\n".join("0.0.0.0 " + d for d in sorted(domains)).encode()


def second(url):
    return url.replace(HAGEZI, HAGEZI_2)


class FakeWeb:
    """URL -> body, or an HTTP status, or a list of those: one per request. Everything else
    is a 404. Counts the requests. Hagezi's lists get today's date, unless `made` says another day.
    His second address answers only if a test gives it a page."""

    def __init__(self):
        self.pages = {
            STEVENBLACK: hosts(names("sb", 40)),
            LIGHT: text(names("light", 60)),
            PRO: text(names("pro", 80)),
            STRONGER: text(names("plus", 40)),
            THREATS: text(names("threat", 50)),
        }
        self.asked = []
        self.urls = []  # with the query string
        self.slow = {}  # URL -> seconds until it answers
        self.clock = 0.0
        self.cached = {}  # Pages' CDN: what it serves without a query string
        self.now = lambda: 0  # the time of the run
        self.made = {}  # URL -> age in days, None: no date
        self.lines = {}  # URL -> more lines for its header

    def __call__(self, url, seconds, second=False):
        plain = url.split("?")[0]
        if "?" not in url and url in self.cached:
            return 200, self.cached[url]
        self.clock += min(self.slow.get(plain, 0), seconds)
        if self.slow.get(plain, 0) > seconds:
            return 0, b""
        self.asked.append(plain)
        self.urls.append(url)
        page = self.pages.get(plain, 404)
        if isinstance(page, list):
            page = page.pop(0)
        if isinstance(page, int):
            return page, b""
        days = self.made.get(plain, 0)
        if plain.startswith((HAGEZI, HAGEZI_2)) and days is not None:
            made = time.gmtime(self.now() - days * 86400)
            date = time.strftime("# Last modified: %d %b %Y %H:%M UTC\n", made)
            page = b"# Title: a list\n" + date.encode() + page
        page = self.lines.get(plain, b"") + page
        return 200, page

    def publish(self, site):
        """What a Pages deploy does: the whole site is replaced."""
        for url in [u for u in self.pages if u.startswith(PAGES)]:
            del self.pages[url]
        for f in site.iterdir():
            self.pages[PAGES + f.name] = f.read_bytes()


class SiteListsTest(unittest.TestCase):
    def setUp(self):
        self.web = FakeWeb()
        self.now = 1_800_000_000
        self.web.now = lambda: self.now
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.tmp = pathlib.Path(folder.name)
        # The real limits are slow to make up here.
        few = {STEVENBLACK: 20, LIGHT: 30, PRO: 40, STRONGER: 20, THREATS: 25}
        for name, value in (("MIN_ENTRIES", 50), ("MIN_NAMES", few)):
            patch = mock.patch.object(site_lists, name, value)
            patch.start()
            self.addCleanup(patch.stop)
        self.accept_jump = ""
        self.stale = ""

    def run_tool(self, rebuild=True, fails=False):
        """(folder, changed, what it printed) of one run."""
        site = pathlib.Path(tempfile.mkdtemp(dir=self.tmp)) / "site"
        output = self.tmp / "github_output"
        output.write_text("")
        env = {
            "GITHUB_OUTPUT": str(output),
            "GITHUB_REPOSITORY": "",
            "GITHUB_ACTIONS": "1",
            "ACCEPT_SIZE_JUMP": self.accept_jump,
        }
        said = io.StringIO()
        args = [str(site)] + (["--rebuild"] if rebuild else [])
        with (
            mock.patch.dict("os.environ", env),
            contextlib.redirect_stderr(said),
            contextlib.redirect_stdout(said),
        ):
            code = site_lists.main(
                args, web=self.web, now=self.now, clock=lambda: self.web.clock
            )
        self.assertEqual(code != 0, fails, said.getvalue())
        self.assertEqual(site.exists(), not fails)  # a failed run leaves nothing
        out = dict(x.split("=") for x in output.read_text().splitlines())
        self.stale = out.get("stale", "")
        return site, out.get("changed", ""), said.getvalue()

    def publish(self):
        site, changed, _ = self.run_tool()
        self.assertEqual(changed, "true")
        self.web.publish(site)
        self.web.asked.clear()
        return {f: self.web.pages[PAGES + f] for f in FILES}

    def index(self, site):
        return json.loads((site / "lists.json").read_text())

    # ---- what is built ----

    def test_three_lists_and_their_index(self):
        site, _, _ = self.run_tool()
        self.assertEqual(
            sorted(f.name for f in site.iterdir()), sorted(FILES + ["lists.json"])
        )
        index = self.index(site)
        self.assertEqual(index["schema"], 1)
        self.assertEqual(
            [x["id"] for x in index["lists"]], ["light", "balanced", "strong"]
        )
        self.assertEqual([x["file"] for x in index["lists"]], FILES)
        for entry in index["lists"]:
            data = (site / entry["file"]).read_bytes()
            self.assertEqual(set(entry), {"id", "file", "count", "size", "built"})
            self.assertEqual(entry["size"], len(data))
            self.assertEqual(entry["count"], struct.unpack_from("<I", data, 8)[0])
            self.assertEqual(entry["built"], self.now)
        self.assertEqual([x["count"] for x in index["lists"]], [100, 180, 270])

    def test_the_default_list_is_the_one_of_today(self):
        # Same sources, same names, nothing left out: every board out there uses it.
        site, _, _ = self.run_tool()
        want = encode_v2(names("sb", 40) | names("light", 60), self.now)
        self.assertEqual((site / "blocklist.bin").read_bytes(), want)

    def test_every_list_has_all_names_of_the_one_before(self):
        sources = [set(x.sources) for x in site_lists.LISTS]
        self.assertLess(sources[0], sources[1])
        self.assertLess(sources[1], sources[2])

    def test_covered_names_are_left_out_of_the_new_lists(self):
        # The firmware blocks everything under a listed name anyway.
        more = {"ads.example", "a.ads.example", "x.y.ads.example", "bads.example"}
        self.web.pages[LIGHT] = text(names("light", 60) | more)
        site, _, _ = self.run_tool()
        self.assertEqual(
            [x["count"] for x in self.index(site)["lists"]], [104, 182, 272]
        )
        want = encode_v2(
            names("sb", 40)
            | names("light", 60)
            | names("pro", 80)
            | {"ads.example", "bads.example"},
            self.now,
        )
        self.assertEqual((site / "blocklist-balanced.bin").read_bytes(), want)

    def test_each_source_is_downloaded_once(self):
        self.publish()
        self.run_tool()
        for url in (STEVENBLACK, LIGHT, PRO, STRONGER, THREATS):
            self.assertEqual(self.web.asked.count(url), 1, url)
        # A source that fails isn't asked again for the next list either.
        self.web.pages[PRO] = 503
        self.web.asked.clear()
        self.run_tool()
        self.assertEqual(self.web.asked.count(PRO), 1)

    def test_every_list_is_checked_for_protected_names(self):
        bad = {"github.io", "co.uk", "whatsapp.net", "paypal.com"}
        fine = {"ads.co.uk", "dit.whatsapp.net"}
        self.web.pages[PRO] = text(names("pro", 80) | bad | fine)
        site, _, said = self.run_tool()
        for name in bad:
            self.assertIn("::warning::dropped %s: it would block " % name, said)
        self.assertIn("whatsapp.net: it would block g.whatsapp.net,", said)
        self.assertEqual(
            [x["count"] for x in self.index(site)["lists"]], [100, 182, 272]
        )

    def test_names_that_must_work_in_the_first_lists(self):
        for name in (
            "web.whatsapp.com",
            "signal.org",
            "www.amazon.com",
            "www.paypal.com",
            "js.stripe.com",
            "m.media-amazon.com",
            "accounts.google.com",
            "login.microsoftonline.com",
            "appleid.apple.com",
            "captive.apple.com",
            "connectivitycheck.gstatic.com",
            "a.pages.dev",
        ):
            for parent in (name, name.split(".", 1)[1]):
                if "." in parent:
                    self.assertTrue(
                        build_blocklist.blocks_protected(
                            parent, site_lists.KEEP_WORKING
                        ),
                        parent,
                    )

    def test_a_known_entry_is_left_out_without_a_warning(self):
        # A daily warning would hide the ones that matter.
        self.web.pages[STRONGER] += b"\nmysynology.net\nbad.mysynology.net\n"
        site, _, said = self.run_tool()
        self.assertNotIn("::warning::", said)
        self.assertEqual(self.index(site)["lists"][2]["count"], 271)
        want = set().union(
            names("sb", 40),
            names("light", 60),
            names("pro", 80),
            names("plus", 40),
            names("threat", 50),
            {"bad.mysynology.net"},
        )
        self.assertEqual((site / FILES[2]).read_bytes(), encode_v2(want, self.now))

    # ---- nothing changed, or only one ----

    def test_unchanged_lists_keep_their_bytes_and_nothing_is_deployed(self):
        old = self.publish()
        index = self.web.pages[PAGES + "lists.json"]
        self.now += 86400
        site, changed, _ = self.run_tool()
        self.assertEqual(changed, "false")
        for f in FILES:
            self.assertEqual((site / f).read_bytes(), old[f], f)  # the build time too
        self.assertEqual((site / "lists.json").read_bytes(), index)

    def test_one_changed_list_leaves_the_others_as_they_are(self):
        old = self.publish()
        self.now += 86400
        self.web.pages[THREATS] = text(names("threat", 51))
        site, changed, _ = self.run_tool()
        self.assertEqual(changed, "true")
        self.assertEqual((site / FILES[0]).read_bytes(), old[FILES[0]])
        self.assertEqual((site / FILES[1]).read_bytes(), old[FILES[1]])
        self.assertEqual(
            [x["built"] for x in self.index(site)["lists"]],
            [self.now - 86400, self.now - 86400, self.now],
        )

    def test_the_index_is_published_again_if_it_is_missing(self):
        self.publish()
        del self.web.pages[PAGES + "lists.json"]
        self.assertEqual(self.run_tool()[1], "true")
        # An outage is no reason to deploy.
        self.web.pages[PAGES + "lists.json"] = 503
        self.assertEqual(self.run_tool()[1], "false")

    # ---- failures ----

    def test_a_failing_list_keeps_its_last_version_and_the_others_go_on(self):
        for broken in (404, text(names("threat", 4000)), b"<html>oops</html>"):
            with self.subTest(broken=str(broken)[:20]):
                self.setUp()
                old = self.publish()
                self.now += 86400
                self.web.pages[THREATS] = broken
                self.web.pages[LIGHT] = text(names("light", 61))
                if broken == b"<html>oops</html>":  # the list would be far smaller
                    self.web.pages[STRONGER] = broken
                    self.web.pages[PAGES + FILES[2]] = old[FILES[2]] = encode_v2(
                        names("many", 900), self.now - 86400
                    )
                site, changed, said = self.run_tool()
                self.assertEqual(changed, "true")
                self.assertEqual((site / FILES[2]).read_bytes(), old[FILES[2]])
                self.assertEqual(
                    [x["built"] for x in self.index(site)["lists"]],
                    [self.now, self.now, self.now - 86400],
                )
                self.assertIn("::warning::strong", said)

    def test_a_list_that_was_never_published_is_left_out(self):
        self.web.pages[PRO] = 404
        site, changed, said = self.run_tool()
        self.assertEqual(changed, "true")
        self.assertEqual([x["id"] for x in self.index(site)["lists"]], ["light"])
        self.assertFalse((site / FILES[1]).exists())
        self.assertIn("::warning::balanced", said)

    def test_the_default_list_fails_as_before(self):
        # Nothing is deployed: the site stays as it is, all three lists included.
        self.publish()
        for source in (STEVENBLACK, LIGHT):
            keep = self.web.pages[source]
            self.web.pages[source] = 503
            self.run_tool(fails=True)
            self.web.pages[source] = keep
        self.web.pages[LIGHT] = text(names("light", 1000))
        self.assertIn("not replacing the list", self.run_tool(fails=True)[2])

    def test_too_many_or_too_few_names(self):
        with mock.patch.object(build_blocklist, "MAX_ENTRIES", 200):
            site, _, said = self.run_tool()
        self.assertEqual(
            [x["id"] for x in self.index(site)["lists"]], ["light", "balanced"]
        )
        self.assertIn("more than the firmware accepts", said)
        with mock.patch.object(site_lists, "MIN_ENTRIES", 120):
            self.run_tool(fails=True)

    def test_a_pages_outage_deploys_nothing_rather_than_lose_a_list(self):
        # A deploy replaces the whole site, so a list that may be there can't be left out.
        self.publish()
        for f in FILES[1:]:
            keep = self.web.pages[PAGES + f]
            for status in (0, 500, 503):
                self.web.pages[PAGES + f] = status
                self.run_tool(fails=True)
                self.run_tool(rebuild=False, fails=True)
            self.web.pages[PAGES + f] = keep

    def test_the_default_list_is_rebuilt_during_a_pages_error(self):
        # As before: the frozen release list then only serves for the size check.
        self.publish()
        self.web.pages[PAGES + FILES[0]] = 503
        self.web.pages[LEGACY] = encode_v2(names("old", 90), 1)
        self.assertEqual(self.run_tool()[1], "true")
        self.web.pages[LEGACY] = encode_v2(names("old", 900), 1)
        self.run_tool(fails=True)

    def test_a_damaged_published_list_is_replaced(self):
        old = self.publish()
        damaged = bytearray(old[FILES[1]])
        damaged[-1] ^= 1
        self.web.pages[PAGES + FILES[1]] = bytes(damaged)
        site, changed, _ = self.run_tool()
        self.assertEqual(changed, "true")
        self.assertEqual((site / FILES[1]).read_bytes(), old[FILES[1]])
        # A release doesn't build one, so it isn't deployed.
        self.run_tool(rebuild=False, fails=True)

    def test_a_damaged_extra_does_not_stop_the_daily_run(self):
        # Boards refuse that file anyway, so leaving it out takes nothing from them.
        self.publish()
        self.web.pages[PAGES + FILES[2]] = self.web.pages[PAGES + FILES[2]][:-4]
        self.web.pages[THREATS] = 503
        self.web.pages[LIGHT] = text(names("light", 61))
        self.web.urls.clear()
        site, changed, said = self.run_tool()
        # Asked twice, each time past any cache.
        asked = [u for u in self.web.urls if u.startswith(PAGES + FILES[2] + "?")]
        self.assertEqual(len(set(asked)), 2)
        self.assertEqual(changed, "true")
        self.assertEqual(
            [x["id"] for x in self.index(site)["lists"]], ["light", "balanced"]
        )
        self.assertEqual(self.stale, "strong")
        self.assertIn("::warning::strong: left out", said)
        # An outage says nothing about the file, which may be fine.
        self.web.pages[PAGES + FILES[2]] = 503
        self.run_tool(fails=True)

    def test_a_source_that_became_a_stub_is_refused(self):
        # HTTP 200 with next to nothing in it. On the first run there is no published list
        # to compare with.
        stub = b"# moved\nads.example\n"
        for source, left in (
            (STEVENBLACK, None),
            (LIGHT, None),
            (PRO, ["light"]),
            (STRONGER, ["light", "balanced"]),
            (THREATS, ["light", "balanced"]),
        ):
            for published in (False, True):
                with self.subTest(source=source, published=published):
                    self.setUp()
                    old = self.publish() if published else {}
                    self.web.pages[source] = stub
                    site, _, said = self.run_tool(fails=left is None)
                    self.assertIn("only 1 names in " + source, said)
                    if left is None:
                        continue
                    ids = [x["id"] for x in self.index(site)["lists"]]
                    self.assertEqual(
                        ids, ["light", "balanced", "strong"] if published else left
                    )
                    for f, data in old.items():
                        self.assertEqual((site / f).read_bytes(), data)

    def test_the_real_minimums(self):
        # About half of what each source had in Dec 2026.
        mock.patch.stopall()
        self.doCleanups()
        self.assertEqual(site_lists.MIN_ENTRIES, 50_000)
        now = {
            STEVENBLACK: 85_525,
            LIGHT: 101_850,
            PRO: 242_279,
            STRONGER: 284_420,
            THREATS: 130_220,
        }
        self.assertEqual(set(site_lists.MIN_NAMES), set(now))
        for source, count in now.items():
            self.assertTrue(
                0.45 * count <= site_lists.MIN_NAMES[source] <= 0.55 * count, source
            )

    def test_a_real_jump_can_be_accepted_by_hand(self):
        old = self.publish()
        self.web.pages[LIGHT] = text(names("light", 1000))
        self.run_tool(fails=True)
        # "none" is what the workflow passes on normal days. Another list's id doesn't help.
        for no in ("none", "true", "strong"):
            self.accept_jump = no
            self.run_tool(fails=True)
        self.accept_jump = "light"
        site, changed, _ = self.run_tool()
        self.assertEqual(changed, "true")
        self.assertNotEqual((site / FILES[0]).read_bytes(), old[FILES[0]])
        self.web.pages[LIGHT] = text(names("light", 2))  # still no stub
        self.run_tool(fails=True)

    def test_a_jump_is_accepted_for_that_list_only(self):
        old = self.publish()
        self.web.pages[PRO] = text(names("more", 1000))  # both lists more than double
        self.accept_jump = "strong"
        site, _, said = self.run_tool()
        self.assertEqual((site / FILES[1]).read_bytes(), old[FILES[1]])
        self.assertNotEqual((site / FILES[2]).read_bytes(), old[FILES[2]])
        self.assertIn("::warning::balanced: not updated", said)

    def test_the_minimum_per_source_is_exact(self):
        self.web.pages[THREATS] = text(names("threat", 24))
        site, _, _ = self.run_tool()
        self.assertFalse((site / FILES[2]).exists())
        self.web.pages[THREATS] = text(names("threat", 25))
        site, _, _ = self.run_tool()
        self.assertTrue((site / FILES[2]).exists())

    def test_half_to_double_is_the_limit(self):
        for count, good in ((49, False), (50, True), (200, True), (201, False)):
            if good:
                build_blocklist.check_count(count, 100)
            else:
                with self.assertRaises(build_blocklist.BuildError):
                    build_blocklist.check_count(count, 100)

    # ---- the second address ----

    def test_the_second_address_is_not_asked_on_a_normal_day(self):
        self.web.pages[second(LIGHT)] = text(names("other", 60))
        _, _, said = self.run_tool()
        self.assertNotIn(second(LIGHT), self.web.asked)
        self.assertNotIn("::warning::", said)

    def test_the_second_address_helps_if_the_first_is_gone_broken_or_old(self):
        good = self.web.pages[LIGHT]
        for broken, days, why in (
            (404, 0, "HTTP 404"),
            (503, 0, "HTTP 503"),
            (0, 0, "HTTP 0"),
            (b"<html>moved</html>", 0, "only 0 names"),
            (text(names("old", 60)), 8, "old copy"),
            (text(names("old", 60)), 150, "old copy"),
            (text(names("old", 60)), None, "no date"),
        ):
            with self.subTest(why=why, days=days):
                self.setUp()
                self.web.pages[LIGHT] = broken
                self.web.made[LIGHT] = days
                self.web.pages[second(LIGHT)] = good
                site, _, said = self.run_tool()
                want = encode_v2(names("sb", 40) | names("light", 60), self.now)
                self.assertEqual((site / FILES[0]).read_bytes(), want)
                self.assertIn("::warning::used " + second(LIGHT), said)
                self.assertIn(why, said)

    def test_two_bad_copies_fail_and_nothing_is_deployed(self):
        # An old list must not be published as a new one, day after day.
        self.publish()
        for first, days in ((404, 8), (503, None), (text(names("old", 60)), 8)):
            self.web.pages[LIGHT] = first
            self.web.pages[second(LIGHT)] = text(names("old", 60))
            self.web.made = {LIGHT: 8, second(LIGHT): days}
            said = self.run_tool(fails=True)[2]
            self.assertIn(LIGHT, said)
            self.assertIn(second(LIGHT), said)

    def test_no_error_in_an_extra_stops_the_default_list(self):
        self.publish()
        self.now += 86400
        self.web.pages[LIGHT] = text(names("light", 61))
        for lines in (
            b"# Last modified: 32 Dec 2026 23:00 UTC\n",
            b"# Last modified: 30 Foo 2026 23:00 UTC\n",
            b"# Last modified: 30 Dec 2026 25:61 UTC\n",
            b"# Last modified: 30 Dec 2126 23:00 UTC\n",
            b"# Number of entries: 82\n",
        ):
            self.web.lines = {THREATS: lines}
            site, _, said = self.run_tool()
            self.assertEqual(self.index(site)["lists"][0]["built"], self.now)
            self.assertIn("::warning::strong: not updated", said)
        # Also one that nobody thought of, while reading or while building.
        self.web.lines = {}
        for where in ("check_copy", "encode_v2"):
            real = getattr(build_blocklist, where)
            built = []

            def broken(first, *args, real=real, built=built):
                if (
                    isinstance(first, str)
                    and "light" not in first
                    and "hagezi" in first
                ):
                    raise RuntimeError("surprise")
                if not isinstance(first, str):
                    built.append(1)
                    if len(built) > 1:  # the default list comes first
                        raise RuntimeError("surprise")
                return real(first, *args)

            with mock.patch.object(build_blocklist, where, broken):
                site, _, said = self.run_tool()
            self.assertEqual(self.index(site)["lists"][0]["built"], self.now)
            self.assertIn("surprise", said)

    def test_a_cut_copy_is_not_used(self):
        # Without a Content-Length only the header tells.
        self.web.lines[LIGHT] = b"# Number of entries: 90\n"
        self.web.pages[second(LIGHT)] = self.web.pages[LIGHT]
        self.web.lines[second(LIGHT)] = b"# Number of entries: 60\n"
        self.assertIn("only 60 of 90 names", self.run_tool()[2])

    def test_the_second_address_needs_enough_names_too(self):
        self.web.pages[LIGHT] = 404
        self.web.pages[second(LIGHT)] = text(names("light", 29))
        self.assertIn("only 29 names", self.run_tool(fails=True)[2])

    def test_a_copy_may_be_seven_days_old(self):
        self.web.made = {LIGHT: 6.99}
        self.run_tool()
        self.web.made = {LIGHT: 7.01}
        self.run_tool(fails=True)

    def test_a_first_address_that_hangs_leaves_time_for_the_second(self):
        for url in (LIGHT, PRO, STRONGER, THREATS):
            self.web.pages[second(url)] = self.web.pages[url]
            self.web.slow[url] = 1e9
            self.web.slow[second(url)] = 40
        site, _, _ = self.run_tool()
        # 30 + 40 s each: the default list, then three extras in their 240 s.
        self.assertEqual(len(self.index(site)["lists"]), 3)
        self.assertEqual(self.web.clock, 4 * 70)
        # Both hang: together no longer than one address before.
        for url in (LIGHT, PRO, STRONGER, THREATS):
            self.web.slow[second(url)] = 1e9
        self.web.clock = 0
        self.run_tool(fails=True)
        self.assertEqual(self.web.clock, site_lists.MAX_SECONDS)

    def test_allow_rules_of_a_source_count(self):
        self.web.pages[PRO] += b"\n@@||light1.example^\n"
        site, _, _ = self.run_tool()
        self.assertEqual(
            [x["count"] for x in self.index(site)["lists"]], [100, 179, 269]
        )

    def test_slow_extras_leave_the_default_list_its_time(self):
        self.publish()
        self.now += 86400
        self.web.pages[LIGHT] = text(names("light", 61))
        for source in (PRO, STRONGER, THREATS):
            self.web.slow[source] = 1e9
        site, changed, said = self.run_tool()
        self.assertEqual(changed, "true")
        self.assertEqual(
            [x["built"] for x in self.index(site)["lists"]],
            [self.now, self.now - 86400, self.now - 86400],
        )
        self.assertLess(self.web.clock, 5 * 60)
        # Everything hangs: still far inside the job's 20 minutes.
        self.web.clock = 0
        for url in list(self.web.pages) + [LEGACY]:
            self.web.slow[url] = 1e9
        self.run_tool(fails=True)
        for url in (STEVENBLACK, LIGHT, *(PAGES + f for f in FILES)):
            self.web.slow[url] = site_lists.MAX_SECONDS
        self.web.slow[LIGHT] = site_lists.FIRST_SECONDS
        self.web.slow[second(LIGHT)] = 1e9
        self.web.clock = 0
        self.run_tool()
        self.assertLess(self.web.clock, 17 * 60)

    def test_slow_sources_that_answer_use_up_the_time_of_the_extras(self):
        # 90 s each: two fit into the 240 s, the third gets only the 60 s that are left.
        for source in (PRO, STRONGER, THREATS):
            self.web.pages[second(source)] = self.web.pages.pop(source)
            self.web.slow[second(source)] = 90
        site, _, _ = self.run_tool()
        self.assertEqual(
            [x["id"] for x in self.index(site)["lists"]], ["light", "balanced"]
        )
        self.assertEqual(self.web.clock, site_lists.EXTRA_SECONDS)

    def test_an_answer_that_is_no_list_stops_the_run_only_without_a_new_one(self):
        # It says nothing about the published list, which may be fine: leaving it out could
        # delete it. A new one repairs the site if that file really is broken.
        old = self.publish()[FILES[2]]
        for body in (b"<html>oops</html>", b""):
            with self.subTest(body=body):
                self.web.pages[PAGES + FILES[2]] = body
                self.run_tool(rebuild=False, fails=True)
                site, changed, _ = self.run_tool()
                self.assertEqual(changed, "true")
                self.assertEqual((site / FILES[2]).read_bytes(), old)
                self.assertEqual(self.stale, "")
                self.web.pages[THREATS] = 503
                self.assertIn("cannot tell whether", self.run_tool(fails=True)[2])
                self.web.pages[THREATS] = text(names("threat", 50))

    def test_the_second_request_gets_30_seconds(self):
        old = self.publish()[FILES[2]]
        self.web.pages[THREATS] = 503
        for seconds, fails in ((29, False), (31, True)):
            self.web.slow[PAGES + FILES[2]] = seconds  # fine for the first request
            self.web.pages[PAGES + FILES[2]] = [old[:-4], old]
            self.run_tool(fails=fails)

    def test_a_list_is_left_out_only_if_it_is_damaged_twice(self):
        old = self.publish()[FILES[2]]
        self.web.pages[THREATS] = 503
        cut = old[:-4]
        for second in (503, 404, 0, b"<html>oops</html>", old[:-8]):
            with self.subTest(second=str(second)[:20]):
                self.web.pages[PAGES + FILES[2]] = [cut, second]
                self.run_tool(fails=True)
        # The first answer was cut off: the list itself is fine, so nothing has changed.
        self.web.pages[PAGES + FILES[2]] = [cut, old]
        site, changed, _ = self.run_tool()
        self.assertEqual((site / FILES[2]).read_bytes(), old)
        self.assertEqual((changed, self.stale), ("false", ""))
        # Its age still counts.
        self.now += 4 * 86400
        self.web.pages[PAGES + FILES[2]] = [cut, old]
        self.run_tool()
        self.assertEqual(self.stale, "strong")

    def test_an_extra_that_fails_for_days_is_reported(self):
        self.publish()
        self.web.pages[THREATS] = 503
        self.now += 2 * 86400
        self.run_tool()
        self.assertEqual(self.stale, "")
        self.now += 2 * 86400
        self.run_tool()
        self.assertEqual(self.stale, "strong")
        # Old but fine: its sources just didn't change.
        self.web.pages[THREATS] = text(names("threat", 50))
        self.run_tool()
        self.assertEqual(self.stale, "")

    def test_an_extra_that_could_never_be_built_is_reported(self):
        self.web.pages[PRO] = 404
        self.run_tool()
        self.assertEqual(self.stale, "balanced strong")

    def test_only_a_404_means_that_a_list_is_not_there(self):
        self.publish()
        for status in (403, 410):
            self.web.pages[PAGES + FILES[1]] = status
            self.run_tool(fails=True)
            self.run_tool(rebuild=False, fails=True)

    def test_the_cdn_cache_is_bypassed(self):
        self.publish()
        for f in FILES:
            self.web.cached[PAGES + f] = encode_v2(names("old", 90), 1)
        site, _, _ = self.run_tool(rebuild=False)
        self.assertEqual(
            [x["count"] for x in self.index(site)["lists"]], [100, 180, 270]
        )

    # ---- deploys that don't build lists (release.yml, a manual pages.yml run) ----

    def test_other_deploys_carry_all_lists_over(self):
        old = self.publish()
        index = self.web.pages[PAGES + "lists.json"]
        self.now += 5
        site, _, _ = self.run_tool(rebuild=False)
        for f in FILES:
            self.assertEqual((site / f).read_bytes(), old[f])
        self.assertEqual((site / "lists.json").read_bytes(), index)
        self.assertNotIn(LIGHT, self.web.asked)

    def test_carrying_over_before_the_first_daily_build(self):
        # Today's site: only blocklist.bin. The two others come with the next daily run.
        self.web.pages[PAGES + FILES[0]] = encode_v2(names("old", 90), 7)
        site, _, _ = self.run_tool(rebuild=False)
        self.assertEqual([x["id"] for x in self.index(site)["lists"]], ["light"])
        self.assertEqual(self.index(site)["lists"][0]["built"], 7)

    def test_the_frozen_list_stands_in_only_for_a_404(self):
        self.web.pages[LEGACY] = encode_v2(names("old", 90), 7)
        site, _, _ = self.run_tool(rebuild=False)
        self.assertEqual((site / FILES[0]).read_bytes(), self.web.pages[LEGACY])
        self.web.pages[PAGES + FILES[0]] = 503
        self.run_tool(rebuild=False, fails=True)
        del self.web.pages[PAGES + FILES[0]]
        self.web.pages[LEGACY] = b"<html>not a list</html>"
        self.run_tool(rebuild=False, fails=True)
        del self.web.pages[LEGACY]
        self.run_tool(rebuild=False, fails=True)

    # ---- where it is used ----

    def test_urls_and_workflows(self):
        self.assertEqual(
            site_lists.pages_url("Owner/repo"), "https://owner.github.io/repo/"
        )
        manager = (ROOT / "src/app/blocklist_manager.cpp").read_text(encoding="utf-8")
        self.assertIn('"%sblocklist.bin"' % PAGES, manager)
        backup = (ROOT / "lib/core/config/backup.h").read_text(encoding="utf-8")
        self.assertIn('"%s"' % LEGACY, backup)
        # The page may fetch lists.json only from the update site (its CSP).
        dashboard = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")
        self.assertIn('UPDATE_BASE_URL "%s"' % PAGES, dashboard)
        wf = ROOT / ".github/workflows"
        pages = (wf / "pages.yml").read_text(encoding="utf-8")
        release = (wf / "release.yml").read_text(encoding="utf-8")
        daily = (wf / "blocklist.yml").read_text(encoding="utf-8")
        self.assertIn("uses: ./.github/workflows/pages.yml", daily)
        self.assertIn("rebuild-blocklist: true", daily)
        self.assertIn("run: python3 tools/site_lists.py lists --rebuild\n", pages)
        # Every Pages deploy replaces the whole site, so each one carries the lists.
        self.assertIn("run: python3 tools/site_lists.py site\n", pages)
        self.assertIn("run: python3 tools/site_lists.py site\n", release)
        # The licences travel with the lists.
        script = (ROOT / "tools/build_site.sh").read_text(encoding="utf-8")
        self.assertIn('cp "$root/installer/lists-license.txt"', script)
        # The GPL wants its whole text along: byte for byte the FSF's.
        self.assertIn('cp "$root/installer/gpl-3.0.txt"', script)
        self.assertEqual(
            hashlib.sha256((ROOT / "installer/gpl-3.0.txt").read_bytes()).hexdigest(),
            "3972dc9744f6499f0f9b2dbf76696f2ae7ad8af9b23dde66d6af86c9dfb36986",
        )
        # By hand only: a list that really changed its size. Never through ${{ }} in run:.
        self.assertIn("ACCEPT_SIZE_JUMP: ${{ inputs.accept-size-jump }}", pages)
        self.assertIn(
            "accept-size-jump: ${{ inputs.accept-size-jump || 'none' }}", daily
        )
        ids = ", ".join(x.id for x in site_lists.LISTS)
        self.assertIn("options: [none, %s]\n" % ids, daily)
        # A list that stays old turns the run red, after the others were deployed.
        self.assertIn("stale: ${{ steps.bl.outputs.stale }}\n", pages)
        self.assertIn("needs.blocklist.outputs.stale != ''", pages)
        notice = (ROOT / "installer/lists-license.txt").read_text(encoding="utf-8")
        for source in {s for x in site_lists.LISTS for s in x.sources}:
            for address in build_blocklist.addresses(source):
                self.assertIn(address, notice)
        for needed in (
            "GPL-3.0",
            "MIT",
            "Steven Black",
            "Permission is hereby granted",
            "CC BY-NC-SA 4.0",
            "someonewhocares.org",
            "gpl-3.0.txt",
        ):
            self.assertIn(needed, notice)


class DownloadTest(unittest.TestCase):
    """The real download function, against a pretend urlopen."""

    class Answer(io.BytesIO):
        status = 200
        headers = {}

    def fetch(self, *answers):
        calls = []

        def urlopen(request, timeout):
            calls.append(timeout)
            answer = answers[len(calls) - 1]
            if isinstance(answer, Exception):
                raise answer
            return self.Answer(answer)

        with mock.patch("urllib.request.urlopen", urlopen), mock.patch("time.sleep"):
            with contextlib.redirect_stderr(io.StringIO()):
                return site_lists.download("https://x.example/a", 100), len(calls)

    @staticmethod
    def http(code):
        from urllib.error import HTTPError

        return HTTPError("https://x.example/a", code, "no", {}, None)

    def test_retries(self):
        self.assertEqual(self.fetch(b"ok"), ((200, b"ok"), 1))
        self.assertEqual(
            self.fetch(self.http(503), TimeoutError(), b"ok"), ((200, b"ok"), 3)
        )
        self.assertEqual(self.fetch(*[self.http(503)] * 3), ((503, b""), 3))
        self.assertEqual(self.fetch(*[OSError("reset")] * 3), ((0, b""), 3))
        self.assertEqual(
            self.fetch(self.http(404)), ((404, b""), 1)
        )  # an answer, not an error
        self.assertEqual(self.fetch(*[self.http(403)] * 3), ((403, b""), 3))

    def tries(self, second, wait, seconds=100):
        """(answer, [start of each try], when it gave up); each try fails after `wait` seconds at most."""
        clock, starts = [0.0], []

        def sleep(n):
            clock[0] += n

        def urlopen(request, timeout):
            starts.append(clock[0])
            clock[0] += min(wait, timeout)
            raise TimeoutError() if timeout < wait else self.http(504)

        with (
            mock.patch("urllib.request.urlopen", urlopen),
            mock.patch("time.monotonic", lambda: clock[0]),
            mock.patch("time.sleep", sleep),
            contextlib.redirect_stderr(io.StringIO()),
        ):
            answer = site_lists.download("https://x.example/a", seconds, second)
        return answer, starts, clock[0]

    def test_the_second_address_gets_many_short_tries(self):
        answer, starts, end = self.tries(True, wait=30)
        self.assertEqual(answer, (0, b""))
        self.assertEqual(starts, [0, 15, 30, 45, 60, 75, 90])
        self.assertLessEqual(end, 100)
        # 70 s are left if the first address hangs.
        self.assertEqual(len(self.tries(True, wait=30, seconds=70)[1]), 5)
        # An answer at once that says "not now": not more than one request every 5 s.
        answer, starts, end = self.tries(True, wait=0)
        self.assertEqual((answer, len(starts)), ((504, b""), 20))
        self.assertLessEqual(end, 100)

    def test_pauses_count_too(self):
        for wait in (0, 1, 27, 28, 30, 99, 1000):
            for seconds in (3, 30, 100):
                for second in (False, True):
                    _, starts, end = self.tries(second, wait, seconds)
                    self.assertTrue(starts)
                    self.assertLessEqual(end, seconds)
        self.assertEqual(self.tries(False, wait=1000)[1], [0, 35, 75])

    def test_a_cut_off_file_is_no_answer(self):
        with mock.patch.object(self.Answer, "headers", {"Content-Length": "3"}):
            self.assertEqual(self.fetch(b"ok", b"abc"), ((200, b"abc"), 2))

    def test_a_cut_off_list_without_a_length_is_not_valid(self):
        # Nobody can tell from the answer; the list's own header can.
        with mock.patch.object(site_lists, "MIN_ENTRIES", 50):
            whole = encode_v2(names("a", 60), 1)
            for data, good in ((whole, True), (whole[:-4], False), (whole[:20], False)):
                (status, body), _ = self.fetch(data)
                self.assertEqual((status, body), (200, data))
                self.assertEqual(site_lists.valid(body), good)

    def test_the_time_limit_holds_for_a_trickling_server(self):
        # Every byte in time for the socket's timeout, but no end in sight.
        clock = [0.0]

        class Trickle(self.Answer):
            def read1(self, n=-1):
                clock[0] += 5
                return b"x"

            read = None

        with (
            mock.patch("urllib.request.urlopen", lambda *a, **k: Trickle(b"")),
            mock.patch("time.monotonic", lambda: clock[0]),
            mock.patch("time.sleep"),
            contextlib.redirect_stderr(io.StringIO()),
        ):
            self.assertEqual(site_lists.download("https://x.example/a", 100), (0, b""))
        self.assertLess(clock[0], 120)


if __name__ == "__main__":
    unittest.main()
