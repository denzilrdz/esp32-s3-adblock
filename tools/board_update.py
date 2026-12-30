"""Upload a firmware image over Wi-Fi and wait until the board has decided about it.

usage: python3 tools/board_update.py <host> <netrc-file> <firmware.bin>

A new image runs on trial: about a minute without problems and it is marked valid, else the
board goes back to the one before (skill build-flash). "Uploaded" therefore says little; this
waits for the outcome and exits non-zero unless the new image was kept. The login comes from
a netrc file ("machine <host> login admin password ..."; curl reads it, nothing is printed).
DNS stops for the restart, ~10 s. Changes nothing but the firmware.
"""

import json
import subprocess
import sys
import time

LIMIT_S = 7 * 60  # the board itself gives a new image up to 5 min, then restarts


class Watch:
    """What the answers of GET /api/health say about the image just uploaded."""

    def __init__(self, before):
        self.before = before
        self.trial_boot = None  # bootCount while the new image is on trial

    def feed(self, health):
        """None: not decided yet. True: the new image was kept. False: it is not running."""
        boot = health["bootCount"]
        if boot == self.before["bootCount"]:
            return None  # hasn't restarted yet
        if health["otaPending"]:
            self.trial_boot = boot
            return None
        # Another build that isn't on trial was kept too: no answer came during its trial.
        return boot == self.trial_boot or health["build"] != self.before["build"]


def health(host):
    r = subprocess.run(
        ["curl", "-s", "-m", "4", f"http://{host}/api/health"],
        capture_output=True,
        text=True,
    )
    try:
        return json.loads(r.stdout)
    except ValueError:
        return None  # restarting


def upload(host, netrc, image):
    r = subprocess.run(
        ["curl", "-sS", "-m", "300", "--netrc-file", netrc]
        + ["-H", "X-Requested-With: adblock", "-F", f"f=@{image}"]
        + ["-w", "\n%{http_code}", f"http://{host}/api/firmware"],
        capture_output=True,
        text=True,
    )
    text, _, code = r.stdout.rpartition("\n")
    print(text.strip() or r.stderr.strip(), f"(HTTP {code})", flush=True)
    return code == "200"


def describe(h):
    keys = ("version", "build", "uptimeS", "issues", "restartCause", "crashCount")
    return ", ".join(f"{k} {h[k]}" for k in keys)


def main(argv, limit_s=LIMIT_S, pause_s=3):
    if len(argv) != 4:
        print(__doc__, file=sys.stderr)
        return 2
    host, netrc, image = argv[1:]
    before = health(host)
    if not before:
        print("no answer from /api/health", file=sys.stderr)
        return 1
    print("before:", describe(before), flush=True)
    if before["otaPending"]:
        print("the running image is still on trial: wait a minute", file=sys.stderr)
        return 1
    if not upload(host, netrc, image):
        return 1
    watch = Watch(before)
    end = time.monotonic() + limit_s
    while time.monotonic() < end:
        now = health(host)
        kept = watch.feed(now) if now else None
        if kept is not None:
            print("after: ", describe(now))
            print("kept" if kept else "NOT kept: the board went back to the old image")
            return 0 if kept else 1
        time.sleep(pause_s)
    print("undecided: no answer, or still on trial (dashboard not answering?)")
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
