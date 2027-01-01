"""DNS latency and memory of the board, to compare two builds (stdlib only, no login).

usage: python3 tools/dns_latency.py <board-ip> [new-file.json]

Asks one name after the other, at most 50 a second for ~20 s: a blocked one, one from the
cache, and forwarded ones. These have a random first label, so that the board can't know them:
most answers are NXDOMAIN. The ~600 lookups count in the board's charts and query log. Run it a
few times per build, in turns: Wi-Fi alone can double the median between two runs. "blocks" says
whether doubleclick.net was blocked at all. An existing file is never overwritten.
"""

import json
import os
import secrets
import socket
import statistics
import struct
import sys
import time

from board_update import health

BLOCKED, CACHED = "doubleclick.net", "example.com"
FORWARDED = """wikipedia.org python.org debian.org kernel.org mozilla.org archlinux.org
nginx.org sqlite.org gnu.org ietf.org w3.org rust-lang.org golang.org lwn.net
openbsd.org""".split()
HEALTH = ("version", "build", "heapFree", "heapBlock", "heapMin", "psramFree")
HEALTH += ("crashCount", "issues")
GIVE_UP = 5  # lost in a row


class Asker:
    def __init__(self, ip, port=53, timeout=4.0):
        self.to = (ip, port)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.settimeout(timeout)
        self.id = 0

    def ask(self, name):
        """(milliseconds, the answer), or None if none came"""
        self.id = self.id % 0xFFFF + 1
        q = struct.pack(">HHHHHH", self.id, 0x0100, 1, 0, 0, 0)
        for label in name.split("."):
            q += bytes([len(label)]) + label.encode()
        start = time.perf_counter()
        self.sock.sendto(q + b"\0\0\1\0\1", self.to)
        try:
            while True:
                r = self.sock.recv(4096)
                if r[:2] == q[:2]:  # else a late answer to an earlier question
                    return (time.perf_counter() - start) * 1000, r
        except socket.timeout:
            return None


def is_blocked(answer):
    """NOERROR with the address 0.0.0.0: how the board blocks (never NXDOMAIN)."""
    return answer[3] & 15 == 0 and answer[6:8] == b"\0\1" and b"\0\4\0\0\0\0" in answer


def summary(results):
    ms = sorted(r[0] for r in results if r)
    out = {"asked": len(results), "lost": len(results) - len(ms)}
    if ms:
        out["p50"] = round(statistics.median(ms), 1)
        out["p95"] = round(ms[int(0.95 * (len(ms) - 1))], 1)
        out["max"] = round(ms[-1], 1)
    return out


def measure(asker, repeat=300, pause_s=0.02):
    lost = 0  # in a row

    def ask_all(names):
        nonlocal lost
        results = []
        for name in names:
            if lost >= GIVE_UP:
                break
            results.append(asker.ask(name))
            lost = 0 if results[-1] else lost + 1
            time.sleep(pause_s)
        return results

    ask_all([CACHED])  # fills the cache
    blocked = ask_all([BLOCKED] * repeat)
    return {
        "blocks": any(r and is_blocked(r[1]) for r in blocked),
        "blocked": summary(blocked),
        "cached": summary(ask_all([CACHED] * repeat)),
        "forwarded": summary(ask_all(f"{secrets.token_hex(6)}.{n}" for n in FORWARDED)),
        "stopped": lost >= GIVE_UP,
    }


def main(argv, asker=None, **how):
    if len(argv) not in (2, 3):
        print(__doc__, file=sys.stderr)
        return 2
    host, path = argv[1], argv[2] if len(argv) == 3 else os.devnull
    if path != os.devnull and os.path.lexists(path):
        print(f"{path} exists: choose another name", file=sys.stderr)
        return 1
    before, problem = health(host)
    if not before:
        print(f"/api/health: {problem}", file=sys.stderr)
        return 1
    with open(path, "w" if path == os.devnull else "x", encoding="utf-8") as f:
        result = measure(asker or Asker(host), **how)
        after, problem = health(host)
        result["before"] = {k: before.get(k) for k in HEALTH}
        result["after"] = {"error": problem}
        if after:
            result["after"] = {k: after.get(k) for k in HEALTH}
        text = json.dumps(result, indent=1)
        print(text)
        f.write(text + "\n")
    if result["stopped"]:
        print(f"stopped: {GIVE_UP} lookups in a row got no answer", file=sys.stderr)
    return 0 if after and not result["stopped"] else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
