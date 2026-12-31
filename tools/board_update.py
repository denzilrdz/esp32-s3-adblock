"""Upload a firmware image over Wi-Fi and wait until the board has decided about it.

usage: python3 tools/board_update.py <host> <netrc-file> <firmware.bin> [--older]

A new image runs on trial: about a minute without problems and it is marked valid, else the
board goes back to the one before (ARCHITECTURE.md §9, Rollback). "Uploaded" therefore says
little; this waits for the outcome and exits non-zero unless the new image was kept. The login
comes from a netrc file ("machine <host> login admin password ..."; curl reads it, nothing is
printed). Every restart stops DNS for ~10 s and clears the query log.

A file without the project's signature (your own build, 0.10.0 or older) is sent with
allow=unsigned, as you named it yourself. A release is sent without it, so that the board checks
the signature; --older lets it take one that is older than what runs.
"""

import json
import re
import subprocess
import sys
import time

LIMIT_S = (
    12 * 60
)  # the slowest rollback is an image stuck in setup(): kOtaBootGuardMs, 10 min
NEEDED = ("bootCount", "otaPending", "otaRolledBack", "build")


class Watch:
    """What the answers of GET /api/health say about the image just uploaded."""

    def __init__(self, before, same_build):
        self.before = before
        self.same_build = same_build
        self.trial_boot = None  # bootCount while the new image is on trial

    def feed(self, health):
        """None: not decided yet, else "kept", "back" (to the old image) or "unclear"."""
        boot = health["bootCount"]
        if boot == self.before["bootCount"]:
            return None  # hasn't restarted yet
        if health["otaPending"]:
            self.trial_boot = boot
            return None
        if boot == self.trial_boot:
            return "kept"
        if health["otaRolledBack"]:
            return "back"
        # No answer came during the trial. The build tells which image runs, if they differ.
        if self.same_build:
            return "unclear"
        return "kept" if health["build"] != self.before["build"] else "back"


OUTCOME = {
    "kept": "kept",
    "back": "NOT kept: the board went back to the old image",
    "unclear": "can't tell: it runs, but both images have the same build id",
}


def health(host):
    """(the answer of GET /api/health, "") or (None, what came instead)"""
    r = subprocess.run(
        ["curl", "-sS", "-m", "4", "-w", "\n%{http_code}", f"http://{host}/api/health"],
        capture_output=True,
        text=True,
        errors="replace",
    )
    text, _, code = r.stdout.rpartition("\n")
    try:
        answer = json.loads(text)
        if code == "200" and isinstance(answer, dict):
            return answer, ""
    except ValueError:
        pass
    return None, r.stderr.strip() or f"HTTP {code}: {text[:200]}"


def is_app(image):
    """An app image, not factory.bin or a bootloader: those have no app description."""
    return image[:1] == b"\xe9" and image[32:36] == b"\x32\x54\xcd\xab"


def allowed(image, older):
    """What to ask the board to accept (lib/core/update/signature.h)."""
    if not re.search(rb"S3ADBLOCK-SIG-\d\n\Z", image):
        return "?allow=unsigned"
    return "?allow=older" if older else ""


def upload(host, netrc, path, allow=""):
    r = subprocess.run(
        ["curl", "-sS", "-m", "300", "--netrc-file", netrc]
        + ["-H", "X-Requested-With: adblock", "-F", f"f=@{path}"]
        + ["-w", "\n%{http_code}", f"http://{host}/api/firmware{allow}"],
        capture_output=True,
        text=True,
        errors="replace",
    )
    text, _, code = r.stdout.rpartition("\n")
    print(text.strip() or r.stderr.strip(), f"(HTTP {code})", flush=True)
    return code == "200"


def describe(h):
    keys = ("version", "build", "uptimeS", "issues", "restartCause", "crashCount")
    return ", ".join(f"{k} {h.get(k)}" for k in keys)


def fail(text):
    print(text, file=sys.stderr)
    return 1


def main(argv, limit_s=LIMIT_S, pause_s=3):
    older = argv[-1] == "--older"
    if older:
        argv = argv[:-1]
    if len(argv) != 4:
        print(__doc__, file=sys.stderr)
        return 2
    host, netrc, path = argv[1:]
    with open(path, "rb") as f:
        image = f.read()
    if not is_app(image):
        return fail(f"{path} is not an app image (factory.bin is for USB only)")
    before, problem = health(host)
    if not before:
        return fail(f"/api/health: {problem}")
    missing = [k for k in NEEDED if k not in before]
    if missing:
        return fail(f"/api/health of this version has no {', '.join(missing)}")
    print("before:", describe(before), flush=True)
    if before["otaPending"]:
        return fail("the running image is still on trial: wait a minute")
    allow = allowed(image, older)
    print("signed" if allow != "?allow=unsigned" else "no signature: allow=unsigned")
    if not upload(host, netrc, path, allow):
        return 1
    watch = Watch(before, before["build"].encode() + b"\0" in image)
    end = time.monotonic() + limit_s
    while time.monotonic() < end:
        now, why = health(host)
        problem = why or problem
        if now and all(k in now for k in NEEDED):
            outcome = watch.feed(now)
            if outcome:
                print("after: ", describe(now))
                print(OUTCOME[outcome])
                return 0 if outcome == "kept" else 1
        time.sleep(pause_s)
    print("undecided: no answer, or still on trial (dashboard not answering?)")
    print("last problem:", problem or "none")
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
