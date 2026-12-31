"""One real board and a simulated second one (tools/sim_board) follow each other (ARCHITECTURE.md §8.7).

usage: python3 tools/follow_board.py <host> <netrc-file> <new-folder> main|follower [options]

--rules N: in the middle of the test the main board also gets N block and N allow rules of the greatest
length, with one import; then its own ones come back the same way. Prints how long the copy takes, and
heapMin (lowest since the start) and heapBlock of the real board before and after.

main:      the simulated board follows the real one. Changes on the real board: one test rule and the
           key, both removed at the end.
follower:  the real board follows a simulated one that has its own settings and one rule more. The
           settings that need a restart are the same, so it doesn't restart. At the end it stops
           following, and its settings file is imported again.

The login of the board is in a netrc file ("machine <host> login admin password ..."). <new-folder> gets
the board's settings file and must not exist yet: keep it until the board is as it was. The real board
must have no key and follow nobody. As "follower" this computer must be reachable from the board on port
80 (firewall). Rules with an end, the static IP and an uploaded blocklist aren't in the settings file and
aren't touched.

Ctrl-C, SIGTERM and a closed terminal (SIGHUP) end the test early, but the board is still put back first.
"""

import argparse
import json
import os
import pathlib
import secrets
import signal
import socket
import subprocess
import sys
import time
import urllib.parse

ROOT = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT / "sim_board"))
import build  # noqa: E402

PAGE = "X-Requested-With: adblock"
# Not settings of the owner, or never imported.
OWN = ("firmware", "hostname", "exported")
MAX_RULES = 1000  # per list, RuleStore::kMaxRules


STOP = (signal.SIGTERM, signal.SIGHUP)


class Failed(Exception):
    pass


class Stopped(Exception):
    """SIGTERM or SIGHUP: an exception, so that the board is put back."""


def ignore_stop():
    for s in STOP:
        signal.signal(s, signal.SIG_IGN)


def on_stop(number, _frame):
    ignore_stop()  # a second one must not end the cleanup
    raise Stopped(number)


def say(text):
    """The terminal may be gone; that must not end the cleanup."""
    try:
        print(text)
    except OSError:
        pass


def check(what, ok, detail=""):
    say(("ok      " if ok else "FAILED  ") + what + (f" ({detail})" if detail else ""))
    if not ok:
        raise Failed(what)


class Board:
    """The dashboard API over curl. A password or key is never on a command line."""

    def __init__(self, host, netrc):
        self.host, self.netrc = host, netrc

    def curl(self, path, *more, data=None):
        command = ["curl", "-sS", "-m", "120", "--netrc-file", str(self.netrc)]
        command += ["-H", PAGE, "-w", "\n%{http_code}", *more]
        if data is not None:
            command += ["--data-binary", "@-"]
        command.append(f"http://{self.host}{path}")
        r = subprocess.run(command, input=data, capture_output=True, text=True)
        text, _, code = r.stdout.rpartition("\n")
        return int(code or 0), text

    def post(self, path, **form):
        return self.curl(path, data=urllib.parse.urlencode(form))

    def json(self, path):
        code, text = self.curl(path)
        if code != 200:
            raise Failed(f"{path}: {code}")
        return json.loads(text)

    def rules(self):
        return self.json("/api/settings/export")["rules"]["block"]

    def import_file(self, path):
        return self.curl("/api/settings/import", "-F", f"f=@{path}")

    pause = 0.5  # between two looks

    def wait(self, state, seconds=60):
        """Until the last attempt of this follower ended like this. It may restart in between."""
        until, last = time.monotonic() + seconds, "no answer"
        while time.monotonic() < until:
            try:
                last = self.json("/api/follow").get("follow", {}).get("state")
                if last == state:
                    return
            except (Failed, ValueError):
                pass
            time.sleep(self.pause)
        raise Failed(f"state {last} instead of {state}")


class Sim(Board):
    """A simulated board as a program on this computer."""

    def __init__(self, folder, name, *options, port=0, bind="127.0.0.1"):
        self.folder = folder / name
        self.folder.mkdir(mode=0o700)
        password = secrets.token_urlsafe(18)
        netrc = folder / f"{name}.netrc"
        netrc.touch(mode=0o600)
        netrc.write_text(f"machine 127.0.0.1 login admin password {password}\n")
        self.env = {**os.environ, "SIM_BOARD_PASSWORD": password}
        self.command = [str(build.build()), "--state", str(self.folder)]
        self.command += ["--bind", bind, *options, "--port"]
        self.port, self.process = port, None
        super().__init__("", netrc)

    def start(self):
        self.process = subprocess.Popen(
            [*self.command, str(self.port)],
            env=self.env,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
        )
        line = self.process.stdout.readline().split()
        if not line:
            raise Failed(f"the simulated board can't use port {self.port}")
        self.port = int(line[1])
        self.host = f"127.0.0.1:{self.port}"

    def stop(self):
        if self.process:
            self.process.kill()
            self.process.wait()
            self.process.stdout.close()
            self.process = None


def key_of(board):
    code, text = board.post("/api/follow/key")
    if code != 200:
        raise Failed(f"no key: {code} {text}")
    return json.loads(text)["key"]


def memory(board, when):
    code, text = board.curl("/api/stats")
    if code == 200:
        s = json.loads(text)
        say(
            f"        {when}: heapMin {s.get('heapMin')}, heapBlock {s.get('heapBlock')}"
        )


def many(kind, count):
    """Rules of 253 characters."""
    tail = ".".join(["x" * 63] * 3) + ".example"
    names = (f"{kind}{i:04d}-follow-test-" for i in range(count))
    return [n + "x" * (252 - len(n) - len(tail)) + "." + tail for n in names]


class Test:
    def __init__(self, args):
        Board.pause = min(Board.pause, args.pause)
        self.args, self.board = args, Board(args.host, args.netrc)
        self.rule = f"follow-test-{secrets.token_hex(4)}.example"
        self.sims, self.replaced = [], False

    def sim(self, name, *options, **more):
        s = Sim(self.args.folder, name, *options, **more)
        self.sims.append(s)  # before the start: it is stopped whatever happens
        s.start()
        return s

    def twice(self, call, *args, **form):
        """For the cleanup: one lost answer must not leave the board changed."""
        code, text = call(*args, **form)
        if code != 200:
            time.sleep(self.args.pause)
            code, text = call(*args, **form)
        return code, text

    def again(self, follower, state):
        time.sleep(self.args.pause)  # the main board makes a copy at most every 5 s
        code, text = follower.post("/api/follow/now")
        check("ask now", code == 200, text)
        time.sleep(min(1, self.args.pause))
        follower.wait(state)

    def rules_file(self, rules):
        path = self.args.folder / "rules.json"
        file = {"format": "esp32-s3-adblock-settings", "version": 1, "rules": rules}
        path.write_text(json.dumps(file))
        return path

    def import_rules(self, board, rules):
        path = self.rules_file(rules)
        start = time.monotonic()
        code, text = board.import_file(path)
        took = f"{time.monotonic() - start:.1f} s"
        check("rules imported", code == 200, took if code == 200 else text)

    def timed_copy(self, follower, what):
        """Until something new was copied: from the question to the last saved part."""
        time.sleep(self.args.pause)
        while (
            True
        ):  # whole seconds: the last change must be older than the next one can look
            before = follower.json("/api/follow")["follow"]["changedAgo"]
            if before is None or before >= 3:
                break
            time.sleep(0.5)
        start, state = time.monotonic(), "no answer"
        follower.post("/api/follow/now")
        while time.monotonic() - start < 120:
            try:
                f = follower.json("/api/follow")["follow"]
            except (Failed, ValueError):
                continue
            state, ago = f["state"], f["changedAgo"]
            if ago is not None and (before is None or ago < before):
                check(what, state == "ok", f"{time.monotonic() - start:.1f} s")
                return
            before = ago
            time.sleep(min(0.2, self.args.pause))
        raise Failed(f"{what}: state {state}")

    def many_rules(self, main, follower):
        count = self.args.rules
        if not count:
            return
        now = main.json("/api/settings/export")["rules"]
        own = json.loads(self.before.read_text())["rules"]
        more = {kind: own[kind] + many(kind, count) for kind in ("block", "allow")}
        memory(self.board, f"before 2 x {count} rules")
        self.replaced = True
        for rules, what in ((more, f"2 x {count} rules copied"), (now, "gone again")):
            self.import_rules(main, rules)
            self.timed_copy(follower, what)
            memory(self.board, "after that")
            got = follower.json("/api/settings/export")["rules"]
            same = all(sorted(got[k]) == sorted(rules[k]) for k in rules)
            check("the follower has exactly these rules", same)

    def backup(self):
        code, _ = self.board.curl(
            "/api/settings/export",
            *("-o", str(self.before), "-D", str(self.args.folder / "headers.txt")),
        )
        headers = (self.args.folder / "headers.txt").read_text().lower()
        check("the board's settings are saved", code == 200, str(self.before))
        check("the settings file is complete", "x-not-exported" not in headers)

    @property
    def before(self):
        return self.args.folder / "settings-before.json"

    def same(self, a, b):
        a, b = ({k: v for k, v in x.items() if k not in OWN} for x in (a, b))
        return [k for k in sorted(a.keys() | b.keys()) if a.get(k) != b.get(k)]

    def run(self):
        self.args.folder.mkdir(mode=0o700)
        role = self.board.json("/api/follow")
        check(
            "the board has no key and follows nobody",
            role["role"] == "none" and "follow" not in role,
        )
        self.backup()
        own = json.loads(self.before.read_text())["rules"]
        room = MAX_RULES - max(len(own["block"]), len(own["allow"]))
        if self.args.rules > room:
            raise Failed(f"--rules: only {room} fit next to the board's own rules")
        memory(self.board, "before")
        try:
            getattr(self, self.args.role)()
            memory(self.board, "after")
        finally:
            ignore_stop()
            try:
                getattr(self, "end_" + self.args.role)()
            finally:
                for s in self.sims:
                    s.stop()

    # ---- the real board is followed

    def main(self):
        address = socket.gethostbyname(self.args.host.split(":")[0])
        if address.startswith("127."):
            address = "192.168.99.1"  # a simulated board in place of the real one
        host, _, port = self.args.host.partition(":")
        to = ("--connect", f"{host}:{port or 80}", "--ip", self.args.ip)
        key = key_of(self.board)
        second = self.sim("second", *to)
        start = time.monotonic()
        code, text = second.post("/api/follow/start", address=address, key=key)
        check("the simulated board starts to follow", code == 200, text)
        second.wait("ok")
        check("first copy", True, f"{time.monotonic() - start:.1f} s")
        same = second.rules() == self.board.rules()
        check("it has the board's rules", same)
        code, text = self.board.post("/api/rules/add", list="block", d=self.rule)
        check("a test rule on the board", code == 200)
        self.again(second, "ok")
        check("the rule arrives", self.rule in second.rules())
        self.board.post("/api/rules/remove", list="block", d=self.rule)
        self.again(second, "ok")
        check("it goes away again", self.rule not in second.rules())
        self.again(second, "ok")  # only the next question says that the copy was saved
        seen = self.board.json("/api/follow")["main"]["seen"]
        check("the board shows its follower", seen and seen["upToDate"])

        self.many_rules(self.board, second)
        stranger = self.sim("stranger", *to)
        other = key_of(self.sim("other"))
        stranger.post("/api/follow/start", address=address, key=other)
        stranger.wait("wrong_key")
        check("another key gets nothing", stranger.rules() == [])
        self.board.post("/api/follow/key/remove")
        self.again(second, "wrong_key")
        check("a withdrawn key gets nothing", second.rules() == self.board.rules())

    def end_main(self):
        # Each step also if the one before failed; the key first, it matters most.
        try:
            code, text = self.twice(self.board.post, "/api/follow/key/remove")
            check("the key is withdrawn", code == 200, text)
        finally:
            try:
                if self.replaced:
                    own = json.loads(self.before.read_text())["rules"]
                    path = self.rules_file(own)
                    code, text = self.twice(self.board.import_file, path)
                    check("the board's own rules are back", code == 200, text)
            finally:
                self.board.post("/api/rules/remove", list="block", d=self.rule)
        differ = self.same(
            json.loads(self.before.read_text()),
            self.board.json("/api/settings/export"),
        )
        check("the board is as before", not differ, ", ".join(differ))

    # ---- the real board follows

    def follower(self):
        sim = self.sim(
            "main", "--ip", self.args.ip, port=self.args.port, bind=self.args.bind
        )
        code, text = sim.import_file(self.before)
        check("the simulated board has the same settings", code == 200, text)
        sim.post("/api/rules/add", list="block", d=self.rule)
        key = key_of(sim)
        code, text = self.board.post("/api/follow/start", address=self.args.ip, key=key)
        check("the board starts to follow", code == 200, text)
        self.board.wait("ok", 120)
        check("the rule arrives", self.rule in self.board.rules())
        mine, theirs = self.board.json("/api/settings/export"), json.loads(
            self.before.read_text()
        )
        lists = [
            k
            for k in self.same(mine, theirs)
            if k not in ("rules", "settings", "blocklist")
        ]
        check("bans, names, rewrites and profiles are the same", not lists)

        code, text = self.board.post("/api/rules/add", list="block", d="x.example")
        check("a rule can't be added on the board", code == 409, text)
        code, text = self.board.post("/api/follow/key")
        check("nor a key be made", code == 409, text)
        self.many_rules(sim, self.board)
        sim.post("/api/rules/remove", list="block", d=self.rule)
        for how, state in (
            ("flip", "foreign"),
            ("cut", "broken"),
            ("redirect", "not_blocker"),
        ):
            sim.post("/sim/tamper", how=how)
            self.again(self.board, state)
            check(f"{how}: nothing is copied", self.rule in self.board.rules())
        sim.post("/sim/tamper", how="")
        sim.stop()
        self.again(self.board, "no_answer")
        check("the main board gone: everything stays", self.rule in self.board.rules())
        sim.start()
        self.again(self.board, "ok")
        check("back again: the rule goes away", self.rule not in self.board.rules())

    def end_follower(self):
        code, text = self.twice(self.board.post, "/api/follow/stop")
        check("the board follows nobody", code == 200, text)
        code, text = self.twice(self.board.import_file, self.before)
        check("the settings file is imported again", code == 200, text)
        until = time.monotonic() + 60
        while True:  # it may restart
            time.sleep(min(3, self.args.pause))
            try:
                differ = self.same(
                    json.loads(self.before.read_text()),
                    self.board.json("/api/settings/export"),
                )
                break
            except (Failed, ValueError):
                if time.monotonic() > until:
                    raise
        check("the board is as before", not differ, ", ".join(differ))


def own_ip(host):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.connect((host.split(":")[0], 9))  # sends nothing
        return s.getsockname()[0]


def main(argv=None):
    p = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    p.add_argument("host")
    p.add_argument("netrc", type=pathlib.Path)
    p.add_argument("folder", type=pathlib.Path)
    p.add_argument("role", choices=("main", "follower"))
    p.add_argument("--ip", help="address of this computer in the board's network")
    p.add_argument("--rules", type=int, default=0, metavar="N")
    p.add_argument("--port", type=int, default=80, help=argparse.SUPPRESS)
    p.add_argument("--bind", default="0.0.0.0", help=argparse.SUPPRESS)
    p.add_argument("--pause", type=float, default=6, help=argparse.SUPPRESS)
    args = p.parse_args(argv)
    args.ip = args.ip or own_ip(args.host)
    # What is ignored already (nohup) stays so.
    before = {s: signal.getsignal(s) for s in STOP}
    for number, handler in before.items():
        if handler != signal.SIG_IGN:
            signal.signal(number, on_stop)
    try:
        Test(args).run()
    except Stopped as e:
        # They stay ignored: another signal just before the end must not change the exit code.
        before = {}
        say("stopped; the board is as before")
        return 128 + e.args[0]
    except (Failed, FileExistsError) as e:
        say(f"FAILED  {e}")
        say("The settings file from before is in the folder; look at /api/follow.")
        return 1
    finally:
        for number, handler in before.items():
            signal.signal(number, handler)
    say("passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
