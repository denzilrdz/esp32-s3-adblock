"""DNS latency and memory of the board, to compare two builds (stdlib only, no login).

usage: python3 tools/dns_latency.py <board-ip> [out.json]

Asks one name after the other: blocked, from the cache, and forwarded ones. ~20 s, no load to
speak of (that is tools/dns_load.py). Run it a few times per build, in turns: Wi-Fi alone can
double the median between two runs. "blocks" says whether doubleclick.net was blocked at all.
"""

import json
import socket
import statistics
import struct
import sys
import time
import urllib.request

BLOCKED, CACHED = "doubleclick.net", "example.com"
FORWARDED = """wikipedia.org python.org debian.org kernel.org mozilla.org archlinux.org
nginx.org sqlite.org gnu.org ietf.org w3.org rust-lang.org golang.org lwn.net
openbsd.org""".split()
HEALTH = ("version", "build", "heapFree", "heapBlock", "heapMin", "psramFree")
HEALTH += ("crashCount", "issues")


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


def measure(asker, repeat=300):
    asker.ask(CACHED)  # fills the cache
    blocked = [asker.ask(BLOCKED) for _ in range(repeat)]
    return {
        "blocks": any(r and is_blocked(r[1]) for r in blocked),
        "blocked": summary(blocked),
        "cached": summary([asker.ask(CACHED) for _ in range(repeat)]),
        "forwarded": summary([asker.ask(n) for n in FORWARDED]),
    }


def main(argv):
    if len(argv) not in (2, 3):
        print(__doc__, file=sys.stderr)
        return 2
    result = measure(Asker(argv[1]))
    with urllib.request.urlopen(f"http://{argv[1]}/api/health", timeout=8) as r:
        health = json.load(r)
    result["health"] = {k: health[k] for k in HEALTH}
    text = json.dumps(result, indent=1)
    print(text)
    if len(argv) == 3:
        with open(argv[2], "w", encoding="utf-8") as f:
            f.write(text + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
