"""Upload a firmware image over Wi-Fi and wait until the board has decided about it.

usage: python3 tools/board_update.py <host> <netrc-file> <firmware.bin> [--unsigned | --other-key | --older]

A new image runs on trial: about a minute without problems and it is marked valid, else the
board goes back to the one before (ARCHITECTURE.md §9, Rollback). "Uploaded" therefore says
little; this waits for the outcome and exits non-zero unless the new image was kept. The login
comes from a netrc file ("machine <host> login admin password ..."; curl reads it, nothing is
printed). Every restart stops DNS for ~10 s and clears the query log.

A release has a signature, which the board checks. A file without one is not sent, unless you say
  --unsigned   for a version you built yourself, or 0.10.0 and older: nobody checks who made it
  --other-key  for a release signed with a key that the running version doesn't know, as when going
               back after a change of the keys: nobody checks the signature, so take the file from
               the release page and check it with gh attestation verify
  --older      lets the board take a release that is older than what runs
Versions up to 0.10.0 check no signature and ignore all of these.
"""

import json
import subprocess
import sys
import time

import firmware_signature

LIMIT_S = (
    12 * 60
)  # the slowest rollback is an image stuck in setup(): kOtaBootGuardMs, 10 min
ALONE = ([], ["--unsigned"], ["--other-key"], ["--older"])  # one option at most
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


def how_to_send(image, options):
    """(query for the upload, "") or (None, why it isn't sent)

    A missing signature is never the reason to skip its check: whoever changes a release only
    has to cut it off. So only the person who starts this can say --unsigned. And --other-key
    doesn't cover a file without a signature.
    """
    try:
        target = firmware_signature.split(image)[1]
        problem = ""
    except firmware_signature.Refused as e:
        problem = str(e)
    if "--unsigned" in options:
        if not problem:
            return None, "this file has a signature: leave out --unsigned"
        return "?allow=unsigned", ""
    if problem:
        # Also with --other-key: that is for a file that has a signature.
        return None, (
            f"not sent: {problem}. A release from 1.0.0 on always has one: without it the file "
            "was cut or changed, so download it again. Only for a version you built yourself, "
            "or 0.10.0 and older: --unsigned"
        )
    if "--other-key" in options:
        # allow=unsigned skips the board's own check of the target.
        ini = (firmware_signature.ROOT / "platformio.ini").read_text(encoding="utf-8")
        mine = firmware_signature.target(ini)
        if target != mine:
            return None, f"not sent: this file is for {target}, not for {mine}"
        return "?allow=unsigned", ""
    return "?allow=older" if "--older" in options else "", ""


def upload(host, netrc, path, allow):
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
    options = [a for a in argv[1:] if a.startswith("--")]
    argv = [a for a in argv if a not in options]
    if len(argv) != 4 or options not in ALONE:
        print(__doc__, file=sys.stderr)
        return 2
    host, netrc, path = argv[1:]
    with open(path, "rb") as f:
        image = f.read()
    if not is_app(image):
        return fail(f"{path} is not an app image (factory.bin is for USB only)")
    allow, problem = how_to_send(image, options)
    if problem:
        return fail(problem)
    if allow == "?allow=unsigned":
        print(f"WARNING: the signature isn't checked ({options[0]})", flush=True)
    before, problem = health(host)
    if not before:
        return fail(f"/api/health: {problem}")
    missing = [k for k in NEEDED if k not in before]
    if missing:
        return fail(f"/api/health of this version has no {', '.join(missing)}")
    print("before:", describe(before), flush=True)
    if before["otaPending"]:
        return fail("the running image is still on trial: wait a minute")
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
