"""One real board and a simulated second one (tools/sim_board) follow each other (ARCHITECTURE.md §8.7).

usage: python3 tools/follow_board.py <host> <netrc-file> <new-folder> main|follower [options]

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
"""

import argparse
import json
import os
import pathlib
import secrets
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


class Failed(Exception):
    pass


def check(what, ok, detail=""):
    print(
        ("ok      " if ok else "FAILED  ") + what + (f" ({detail})" if detail else "")
    )
    if not ok:
        raise Failed(what)


class Board:
    """The dashboard API over curl. A password or key is never on a command line."""

    def __init__(self, host, netrc):
        self.host, self.netrc = host, netrc

    def curl(self, path, *more, data=None):
        command = ["curl", "-sS", "-m", "30", "--netrc-file", str(self.netrc)]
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
            time.sleep(0.5)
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
        self.start()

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
        print(
            f"        {when}: heapMin {s.get('heapMin')}, heapBlock {s.get('heapBlock')}"
        )


class Test:
    def __init__(self, args):
        self.args, self.board = args, Board(args.host, args.netrc)
        self.rule = f"follow-test-{secrets.token_hex(4)}.example"
        self.sims = []

    def sim(self, name, *options, **more):
        s = Sim(self.args.folder, name, *options, **more)
        self.sims.append(s)
        return s

    def again(self, follower, state):
        time.sleep(self.args.pause)  # the main board makes a copy at most every 5 s
        code, text = follower.post("/api/follow/now")
        check("ask now", code == 200, text)
        time.sleep(min(1, self.args.pause))
        follower.wait(state)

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
        memory(self.board, "before")
        try:
            getattr(self, self.args.role)()
            memory(self.board, "after")
        finally:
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

        stranger = self.sim("stranger", *to)
        other = key_of(self.sim("other"))
        stranger.post("/api/follow/start", address=address, key=other)
        stranger.wait("wrong_key")
        check("another key gets nothing", stranger.rules() == [])
        self.board.post("/api/follow/key/remove")
        self.again(second, "wrong_key")
        check("a withdrawn key gets nothing", second.rules() == self.board.rules())

    def end_main(self):
        self.board.post("/api/rules/remove", list="block", d=self.rule)
        code, text = self.board.post("/api/follow/key/remove")
        check("the key is withdrawn", code == 200, text)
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
        code, text = self.board.post("/api/follow/stop")
        check("the board follows nobody", code == 200, text)
        code, text = self.board.import_file(self.before)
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
    p.add_argument("--port", type=int, default=80, help=argparse.SUPPRESS)
    p.add_argument("--bind", default="0.0.0.0", help=argparse.SUPPRESS)
    p.add_argument("--pause", type=float, default=6, help=argparse.SUPPRESS)
    args = p.parse_args(argv)
    args.ip = args.ip or own_ip(args.host)
    try:
        Test(args).run()
    except (Failed, FileExistsError) as e:
        print(f"FAILED  {e}")
        print("The settings file from before is in the folder; look at /api/follow.")
        return 1
    print("passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
