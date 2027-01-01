"""Two simulated blockers (tools/sim_board) follow each other over real HTTP connections: separate
programs with their own folders, and the code of lib/core that the firmware runs. The details are in
test/test_follow; this is about the way between two boards, and a power cut."""

import contextlib
import io
import json
import pathlib
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import unittest
import unittest.mock
import urllib.error
import urllib.parse
import urllib.request

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent / "sim_board"))
import build  # noqa: E402

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import follow_board  # noqa: E402

MAIN_IP, OWN_IP = (
    "192.168.99.1",
    "192.168.99.2",
)  # what the boards think; all is on 127.0.0.1


class Sim:
    """One board. Its clock runs 40 times as fast."""

    def __init__(self, program, folder, *options):
        self.args = [program, "--state", str(folder), "--speed", "40", *options]
        folder.mkdir(exist_ok=True)
        self.port, self.process = 0, None
        self.start()

    def start(self, *more):
        self.process = subprocess.Popen(
            [*self.args, "--port", str(self.port), *more],
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
        )
        self.port = int(self.process.stdout.readline().split()[1])

    def stop(self):
        self.process.kill()
        self.process.wait()
        self.process.stdout.close()

    def call(self, path, **form):
        """A POST. Returns the status and the text."""
        url = f"http://127.0.0.1:{self.port}{path}"
        data = urllib.parse.urlencode(form).encode()
        return self.send(
            urllib.request.Request(url, data, {"X-Requested-With": "adblock"})
        )

    def get(self, path):
        request = urllib.request.Request(f"http://127.0.0.1:{self.port}{path}")
        code, text = self.send(request)
        assert code == 200, text
        return text

    @staticmethod
    def send(request):
        try:
            with urllib.request.urlopen(request, timeout=10) as r:
                return r.status, r.read().decode()
        except urllib.error.HTTPError as e:
            with e:
                return e.code, e.read().decode()

    def rules(self):
        return json.loads(self.get("/api/settings/export"))["rules"]["block"]

    def settings(self):
        return json.loads(self.get("/api/settings/export"))["settings"]

    def status(self):
        return json.loads(self.get("/api/follow"))


@unittest.skipUnless(shutil.which("c++"), "needs a C++ compiler")
class TwoBoardsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.program = str(build.build())

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = pathlib.Path(folder.name)
        self.main = self.board("main", "--hostname", "s3adblock", "--ip", MAIN_IP)
        self.second = self.board(
            "second", "--ip", OWN_IP, "--connect", f"127.0.0.1:{self.main.port}"
        )

    def board(self, name, *options):
        b = Sim(self.program, self.folder / name, *options)
        self.addCleanup(b.stop)
        return b

    def rule(self, name, action="add"):
        code, text = self.main.call(f"/api/rules/{action}", list="block", d=name)
        self.assertEqual(code, 200, text)

    def key(self, board=None):
        code, text = (board or self.main).call("/api/follow/key")
        self.assertEqual(code, 200, text)
        return json.loads(text)["key"]

    def begin(self, key):
        return self.second.call("/api/follow/start", address=MAIN_IP, key=key)

    def wait(self, state, board=None):
        """Until the last attempt of the follower ended like this."""
        until = time.monotonic() + 10
        while time.monotonic() < until:
            follow = (board or self.second).status().get("follow", {})
            if follow.get("state") == state:
                return follow
            time.sleep(0.05)
        self.fail(f"not {state}: {follow}")

    def again(self, state, **form):
        time.sleep(0.15)  # a copy at most every 5 s, on the boards' clocks
        self.assertEqual(self.second.call("/api/follow/now", **form)[0], 200)
        # From an "ok" the state doesn't change to "connecting": a few seconds of the board.
        time.sleep(0.15)
        return self.wait(state)

    def pair(self):
        self.rule("first.example")
        self.assertEqual(self.begin(self.key())[0], 200)
        self.wait("ok")
        self.assertEqual(self.second.rules(), ["first.example"])

    def test_a_copy_and_an_edit(self):
        self.main.call("/sim/set", k="help", v="true")
        self.pair()
        self.assertIs(self.second.settings()["help"], True)
        self.rule("second.example")
        self.again("ok")
        self.assertEqual(
            sorted(self.second.rules()), ["first.example", "second.example"]
        )
        seen = self.main.status()["main"]["seen"]
        self.assertEqual(seen["host"], "s3adblock-sim")
        # Nothing can be edited there, and stopping gives everything back.
        code, text = self.second.call("/api/rules/add", list="block", d="x.example")
        self.assertEqual(code, 409)
        self.assertIn("follows another one", text)
        self.assertEqual(self.second.call("/api/follow/stop")[0], 200)
        self.assertEqual(
            self.second.call("/api/rules/add", list="block", d="x.example")[0], 200
        )
        self.assertEqual(len(self.second.rules()), 3)

    def test_wrong_key_and_a_withdrawn_one(self):
        key, other = self.key(), self.key(self.board("third"))
        self.assertEqual(self.begin(other)[0], 200)
        self.wait("wrong_key")
        self.assertEqual(self.second.status()["role"], "none")
        typo = ("B" if key[0] == "A" else "A") + key[1:]
        self.assertEqual(self.begin(typo)[0], 400)
        self.rule("first.example")
        self.assertEqual(self.begin(key.lower().replace("-", " "))[0], 200)
        self.wait("ok")
        self.main.call("/api/follow/key/remove")
        self.again("wrong_key")
        self.assertEqual(self.second.rules(), ["first.example"])

    def test_changed_replayed_cut_and_redirected_answers(self):
        self.pair()
        for how, state in (
            ("flip", "foreign"),
            ("cut", "broken"),
            ("redirect", "not_blocker"),
        ):
            self.rule(f"{how}.example")
            self.main.call("/sim/tamper", how=how)
            self.again(state)
            self.assertEqual(self.second.rules(), ["first.example"])
            self.main.call("/sim/tamper", how="")
            self.rule(f"{how}.example", "remove")
        # One good answer is recorded, and every later one replaced by it.
        self.main.call("/sim/tamper", how="record")
        self.again("ok")
        self.rule("later.example")
        self.again("foreign")
        self.assertEqual(self.second.rules(), ["first.example"])
        self.main.call("/sim/tamper", how="")
        self.again("ok")
        self.assertEqual(len(self.second.rules()), 2)

    def test_a_main_board_that_is_empty_or_broken(self):
        self.pair()
        self.main.call("/sim/storage", ok="0")
        self.again("main_storage")
        self.main.call("/sim/storage", ok="1")
        self.rule("first.example", "remove")
        self.again("ok")  # the owner's wish, not an accident
        self.assertEqual(self.second.rules(), [])
        self.rule("first.example")
        self.again("ok")
        # Its rules can't be read any more.
        rules = self.folder / "main/files/custom.txt"
        self.assertTrue(rules.exists())
        rules.unlink()
        rules.mkdir()
        self.main.call("/sim/restart")
        self.again("main_incomplete")
        # Formatted.
        self.main.stop()
        shutil.rmtree(self.folder / "main/files")
        self.main.start()
        self.again("main_reset")
        self.assertEqual(self.second.rules(), ["first.example"])

    def test_a_list_started_again_on_the_main_board(self):
        """What could be read of a damaged list then counts as complete. The follower may have the last
        good copy: nothing is copied until there is a new key."""
        lists = {
            "rewrites": "rewrites.txt",
            "bans": "banned.txt",
            "devices": "devices.txt",
            "profiles": "profiles.txt",
        }
        self.rule("first.example")
        settings = json.loads(self.main.get("/api/settings/export"))
        mac = "02:00:00:00:00:01"
        settings["rewrites"] = [{"name": "nas.home", "answer": "192.168.1.10"}]
        settings["bansByMac"] = [{"mac": mac, "ip": "192.168.1.50"}]
        settings["devices"] = [{"mac": mac, "name": "TV", "type": "tv"}]
        settings["profiles"] = [{"name": "Kids", "devices": [mac]}]
        file = f"--x\r\nContent-Disposition: form-data\r\n\r\n{json.dumps(settings)}\r\n--x--\r\n"
        url = f"http://127.0.0.1:{self.main.port}/api/settings/import"
        code, text = self.main.send(
            urllib.request.Request(url, file.encode(), {"X-Requested-With": "adblock"})
        )
        self.assertEqual(code, 200, text)
        self.assertEqual(self.begin(self.key())[0], 200)
        self.wait("ok")
        everything = json.loads(self.second.get("/api/settings/export"))
        for part in ("rewrites", "devices", "profiles"):
            self.assertEqual(len(everything[part]), 1, part)

        for part, name in lists.items():
            with self.subTest(part=part):
                path = self.folder / "main/files" / name
                whole = path.read_bytes()
                path.chmod(0)
                self.main.call("/sim/restart")
                self.again("main_incomplete")
                code, text = self.main.call(f"/api/{part}/reset")
                self.assertEqual(code, 200, text)
                self.assertIn("until you make a new key", text)
                self.again("main_reset")
                self.main.call("/sim/restart")  # nor after a restart
                self.again("main_reset")
                self.assertIs(self.main.status()["main"]["storageReset"], True)
                now = json.loads(self.second.get("/api/settings/export"))
                self.assertEqual(now, everything)
                # The owner puts it back and pairs again.
                path.unlink()
                path.write_bytes(whole)
                self.main.call("/sim/restart")
                self.second.call("/api/follow/stop")
                self.assertEqual(self.begin(self.key())[0], 200)
                self.wait("ok")
                now = json.loads(self.second.get("/api/settings/export"))
                self.assertEqual(now, everything)

    def test_other_versions(self):
        self.pair()
        # A newer firmware without any new setting is fine, one of another format is not followed.
        self.main.stop()
        self.main.start("--version", "1.2.0")
        self.assertEqual(self.again("ok")["mainVersion"], "1.2.0")
        code, _ = self.main.call("/api/follow/pull", m="41424602" + "00" * 160)
        self.assertEqual(code, 426)
        # The simulated board notices, like the real one, if the header is ever left out.
        url = f"http://127.0.0.1:{self.main.port}/api/follow/pull"
        code, text = self.main.send(urllib.request.Request(url, b"m=00"))
        self.assertEqual((code, text), (403, "missing header"))

    def test_power_cut_while_a_copy_is_taken_over(self):
        self.pair()
        self.rule("second.example")
        self.main.call("/sim/set", k="blk_ttl", v="77")
        self.main.call("/sim/set", k="tz", v="CET-1CEST,M3.5.0,M10.5.0/3")
        # Before anything is saved, then after the settings and before the rules.
        self.second.stop()
        for parts in ("0", "1"):
            self.second.start("--die-after", parts)
            self.assertEqual(self.second.process.wait(20), 9)
            self.second.stop()
        self.second.start()
        self.wait("ok")
        self.assertEqual(len(self.second.rules()), 2)
        self.assertEqual(str(self.second.settings()["blk_ttl"]), "77")

    def test_a_setting_that_needs_a_restart(self):
        self.pair()
        self.main.call("/sim/set", k="blk_ttl", v="77")
        self.second.call("/sim/trial", on="1")
        self.again("wait_trial")
        self.assertEqual(self.second.get("/sim/restarts"), "0")
        self.second.call("/sim/trial", on="0")
        self.again("ok")
        self.assertEqual(self.second.get("/sim/restarts"), "1")
        self.again("ok")
        self.assertEqual(self.second.get("/sim/restarts"), "1")

    def test_main_board_gone(self):
        self.pair()
        self.main.stop()
        self.again("no_answer")
        self.second.stop()
        self.second.start()
        self.wait("no_answer")
        self.assertEqual(self.second.rules(), ["first.example"])
        self.main.start()
        self.again("ok")

    def test_no_chains_and_no_circles(self):
        self.pair()
        code, text = self.second.call("/api/follow/key")
        self.assertEqual((code, "stop following first" in text), (409, True))
        code, text = self.main.call("/api/follow/start", address=OWN_IP, key="0" * 28)
        self.assertEqual((code, "withdraw the key first" in text), (409, True))
        third = self.board("third", "--ip", "192.168.99.3")
        code, _ = third.call(
            "/api/follow/start", address="192.168.99.3", key=self.key()
        )
        self.assertEqual(code, 400)

    def board_script(self, board, role, *options, rules=("first.example",)):
        """tools/follow_board.py with a simulated board in place of the real one."""
        netrc = self.folder / "netrc"
        netrc.write_text("machine 127.0.0.1 login admin password unused\n")
        out = io.StringIO()
        host = f"127.0.0.1:{board.port}"
        args = [host, str(netrc), str(self.folder / "test"), role, "--pause", "0.2"]
        with contextlib.redirect_stdout(out):
            code = follow_board.main([*args, *options])
        self.assertEqual(code, 0, out.getvalue())
        self.assertEqual(board.status(), {"role": "none"})
        self.assertEqual(board.rules(), list(rules))

    def test_the_script_for_a_real_main_board(self):
        self.rule("first.example")
        self.board_script(self.main, "main", "--ip", OWN_IP, "--rules", "200")

    def script_with_failing_imports(self, *failing):
        """The numbers of the imports that fail: 1 brings the many rules, 2 takes them away, 3 and 4 are
        the cleanup."""
        self.rule("first.example")
        netrc = self.folder / "netrc"
        netrc.write_text("machine 127.0.0.1 login admin password unused\n")
        real, calls = follow_board.Board.import_file, []

        def flaky(board, path):
            calls.append(path)
            return (0, "") if len(calls) in failing else real(board, path)

        out = io.StringIO()
        args = [f"127.0.0.1:{self.main.port}", str(netrc), str(self.folder / "test")]
        args += ["main", "--ip", OWN_IP, "--pause", "0.2", "--rules", "5"]
        with (
            contextlib.redirect_stdout(out),
            unittest.mock.patch.object(follow_board.Board, "import_file", flaky),
        ):
            self.assertEqual(follow_board.main(args), 1, out.getvalue())
        self.assertEqual(len(calls), 4)
        self.assertEqual(self.main.status(), {"role": "none"})
        return out.getvalue()

    def test_the_script_tries_the_restoring_import_again(self):
        out = self.script_with_failing_imports(2, 3)
        self.assertIn("ok      the board is as before", out)
        self.assertEqual(self.main.rules(), ["first.example"])

    def test_the_script_withdraws_the_key_if_the_import_fails(self):
        out = self.script_with_failing_imports(2, 3, 4)
        self.assertIn("FAILED  the board's own rules are back", out)
        self.assertEqual(len(self.main.rules()), 6)

    def stopped_script(self, board, role, line, number, *options):
        """The script as a program that gets a signal after this line; nobody reads the rest."""
        netrc = self.folder / "netrc"
        netrc.write_text("machine 127.0.0.1 login admin password unused\n")
        args = [f"127.0.0.1:{board.port}", str(netrc), str(self.folder / "test"), role]
        script = subprocess.Popen(
            [sys.executable, "-u", follow_board.__file__, *args, "--pause", "0.2"]
            + list(options),
            stdout=subprocess.PIPE,
            text=True,
        )
        self.addCleanup(script.kill)
        seen = []
        for text in script.stdout:
            seen.append(text)
            if line in text:
                break
        else:
            self.fail("".join(seen))
        self.assertNotEqual(board.status()["role"], "none")
        script.stdout.close()  # like a terminal that is gone
        script.send_signal(number)
        time.sleep(0.05)
        script.send_signal(number)  # a second one changes nothing
        self.assertEqual(script.wait(60), 128 + number)
        self.assertEqual(board.status(), {"role": "none"})
        self.assertEqual(board.rules(), ["first.example"])

    def test_the_script_is_stopped_with_a_main_board(self):
        self.rule("first.example")
        options = ("--ip", OWN_IP, "--rules", "5")
        self.stopped_script(self.main, "main", "rules copied", signal.SIGTERM, *options)

    def test_the_script_is_stopped_with_a_follower(self):
        board, options = self.follower_options()
        board.call("/api/rules/add", list="block", d="first.example")
        self.stopped_script(
            board, "follower", "the rule arrives", signal.SIGHUP, *options
        )

    def test_the_script_does_not_begin_with_too_many_rules(self):
        self.rule("first.example")
        netrc = self.folder / "netrc"
        netrc.write_text("machine 127.0.0.1 login admin password unused\n")
        out = io.StringIO()
        args = [f"127.0.0.1:{self.main.port}", str(netrc), str(self.folder / "test")]
        with contextlib.redirect_stdout(out):
            code = follow_board.main([*args, "main", "--ip", OWN_IP, "--rules", "1000"])
        self.assertEqual(code, 1)
        self.assertIn("only 999 fit", out.getvalue())
        self.assertEqual(self.main.rules(), ["first.example"])

    def test_the_script_with_boards_without_any_entries(self):
        self.board_script(self.main, "main", "--ip", OWN_IP, rules=())
        shutil.rmtree(self.folder / "test")
        self.real_follower([])

    def test_mixed_up(self):
        """The new, empty board was made the main one: nothing on the other one is lost."""
        self.second.call("/api/rules/add", list="block", d="mine.example")
        self.assertEqual(self.begin(self.key())[0], 200)
        self.wait("main_empty")
        self.assertEqual(self.second.rules(), ["mine.example"])
        self.again("ok", empty="1")
        self.assertEqual(self.second.rules(), [])

    def test_the_script_for_a_real_follower(self):
        self.real_follower(["first.example"])

    def follower_options(self):
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            port = str(s.getsockname()[1])
        board = self.board("real", "--ip", OWN_IP, "--connect", f"127.0.0.1:{port}")
        return board, ("--ip", MAIN_IP, "--port", port, "--bind", "127.0.0.1")

    def real_follower(self, rules):
        board, options = self.follower_options()
        for d in rules:
            board.call("/api/rules/add", list="block", d=d)
        options += ("--rules", "50")
        self.board_script(board, "follower", *options, rules=rules)


if __name__ == "__main__":
    unittest.main()
