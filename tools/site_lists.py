#!/usr/bin/env python3
"""Write the blocklists that the Pages site serves, and lists.json, to a folder.

  tools/site_lists.py <folder> [--rebuild]

Every Pages deploy replaces the whole site, so each one carries the lists along:
  - without --rebuild (release.yml, a manual pages.yml run): the published ones, unchanged;
  - with --rebuild (daily, blocklist.yml -> pages.yml): fresh ones, each checked against
    its published version (build_blocklist.py). A list with the same names keeps its bytes,
    build time included.

blocklist.bin is the firmware's default list (DEFAULT_BLOCKLIST_URL). Without a good one the
run fails, so nothing is deployed and the site stays as it is. Any other list that can't be
built keeps its published version, or is left out if there is none yet (404), with a warning.
If Pages doesn't say whether it has one (an outage), the run fails too: a deploy would delete
it, and the boards that use it would get a 404. The same if it sends something that isn't a list
and there is no new one to replace it. A damaged one
that can't be replaced is left out by the daily run (boards refuse it anyway), but only if Pages
sends the same damaged file twice; without --rebuild it fails the run.

A source with far fewer names than usual (MIN_NAMES) counts as failed, and so does an old or cut copy of
Hagezi's lists. Those have a second address, for when the first fails (build_blocklist.py). So does a list with less
than half or more than double the names of its published version. If such a jump is right:
Actions -> blocklist -> Run workflow, with that list as "accept-size-jump" (here: ACCEPT_SIZE_JUMP=<id>).

Only while Pages has no blocklist.bin (404: before the first such deploy) the old 'blocklist'
release asset stands in. It is immutable, so frozen since Dec 2026: during any other error it
only serves for a rebuild's size check.

Writes to $GITHUB_OUTPUT: changed=true|false (false: nothing to deploy) and stale=<ids>, the
lists that couldn't be built and are missing or STALE_DAYS old: a person has to look. A deploy gives every
file a new ETag, so boards then download their list again even if it is the same.
"""

import json
import os
import pathlib
import struct
import sys
import time
import urllib.error
import urllib.request
import zlib
from typing import NamedTuple

import build_blocklist
from build_blocklist import HAGEZI, BuildError, warn


class SiteList(NamedTuple):
    id: str  # in lists.json. The page keeps the names and texts for people
    file: str  # never changes: boards store its URL
    sources: tuple
    compact: bool  # leave out names that a listed parent covers


# From the mildest to the strictest. Each one has all sources of the one before, so a step up
# only adds names: Hagezi's lists aren't supersets of each other, as they leave out names that
# a blocker finds through their CNAME. This firmware looks at it too, but not before 1.0.0, and the
# owner can turn it off.
_LIGHT = tuple(build_blocklist.DEFAULT_SOURCES)  # StevenBlack + Hagezi Light
_BALANCED = _LIGHT + (HAGEZI + "pro-onlydomains.txt",)
# Not Hagezi Ultimate: it limits Facebook, Messenger and parts of WhatsApp. And the small
# version of the threat feeds: with the medium one the old and new list don't fit into the
# board's memory next to each other, so that lookups read flash during the daily update.
_STRONG = _BALANCED + (
    HAGEZI + "pro.plus-onlydomains.txt",
    HAGEZI + "tif.mini-onlydomains.txt",
)
LISTS = (
    SiteList("light", "blocklist.bin", _LIGHT, compact=False),  # as it always was
    SiteList("balanced", "blocklist-balanced.bin", _BALANCED, compact=True),
    SiteList("strong", "blocklist-strong.bin", _STRONG, compact=True),
)
DEFAULT = LISTS[0]
SCHEMA = 1  # of lists.json. Higher only if a page made for this one would misread it

# Fewer names than this are a broken source, whatever was published before.
MIN_ENTRIES = 50_000

# The same per source: about half of what it had in Dec 2026. A file that moved away often leaves
# a line or two behind, with HTTP 200. If a source really shrinks that far, lower it here.
MIN_NAMES = {
    _LIGHT[0]: 42_000,
    _LIGHT[1]: 50_000,
    HAGEZI + "pro-onlydomains.txt": 120_000,
    HAGEZI + "pro.plus-onlydomains.txt": 140_000,
    HAGEZI + "tif.mini-onlydomains.txt": 65_000,
}

# Seconds. The job has 20 minutes, and the default list must not wait for the others' sources.
TRY_SECONDS = 30  # without any data
# The same for the second address: Codeberg starts to answer within a second or two, or not at all.
SECOND_TRY_SECONDS = 10
MAX_SECONDS = 100  # for one file, all tries and addresses together
FIRST_SECONDS = 30  # of these for the first address, if there is a second one
EXTRA_SECONDS = 240  # for all sources that only the other lists need

STALE_DAYS = (
    3  # the sources change daily, so an older list has failed for about that long
)

# Messaging, shopping, paying, signing in, video and updates keep working: like PROTECTED, but
# only for these lists (a list of your own may block social media). A single tracker below one
# of them can be listed.
KEEP_WORKING = {
    "web.whatsapp.com",
    "g.whatsapp.net",
    "chat.signal.org",
    "api.telegram.org",
    "www.messenger.com",
    "edge-chat.facebook.com",
    "www.facebook.com",
    "www.instagram.com",
    "gateway.discord.gg",
    "fcm.googleapis.com",
    "mtalk.google.com",
    "courier.push.apple.com",
    "www.amazon.com",
    "m.media-amazon.com",
    "www.ebay.com",
    "www.paypal.com",
    "www.paypalobjects.com",
    "api.stripe.com",
    "js.stripe.com",
    "js.klarna.com",
    "cdn.shopify.com",
    "shop.myshopify.com",
    "api.razorpay.com",
    "checkout.razorpay.com",
    "www.amazon.in",
    "www.amazon.de",
    "www.amazon.co.uk",
    "www.flipkart.com",
    "www.walmart.com",
    "www.target.com",
    "www.etsy.com",
    "www.aliexpress.com",
    "www.ikea.com",
    # Banks and cards
    "www.visa.com",
    "www.mastercard.com",
    "www.americanexpress.com",
    "www.chase.com",
    "www.bankofamerica.com",
    "www.wellsfargo.com",
    "www.hsbc.com",
    "www.barclays.co.uk",
    "www.hdfcbank.com",
    "www.icicibank.com",
    "www.onlinesbi.sbi",
    # Signing in
    "accounts.google.com",
    "login.microsoftonline.com",
    "login.live.com",
    "appleid.apple.com",
    "idmsa.apple.com",
    "challenges.cloudflare.com",
    # Video and music
    "www.youtube.com",
    "i.ytimg.com",
    "a.googlevideo.com",
    "www.netflix.com",
    "a.nflxvideo.net",
    "www.twitch.tv",
    "open.spotify.com",
    "a.scdn.co",
    # "Is this Wi-Fi online?", without which devices leave it
    "captive.apple.com",
    "connectivitycheck.gstatic.com",
    "clients3.google.com",
    "www.msftconnecttest.com",
    "detectportal.firefox.com",
    # Updates of devices and apps
    "gdmf.apple.com",
    "updates.cdn-apple.com",
    "play.googleapis.com",
    "a.gvt1.com",
    "update.microsoft.com",
    "a.windowsupdate.com",
    "a.delivery.mp.microsoft.com",
}

# Entries of the sources that are left out on purpose, so without the warning that the names
# above give: people's own servers at home have names under it (Synology's DDNS; in Pro++).
LEAVE_OUT = {"mysynology.net"}


def pages_url(repo: str) -> str:
    owner, name = repo.split("/")
    return f"https://{owner.lower()}.github.io/{name}/"


def read_all(answer, deadline: float) -> bytes:
    """The whole body. A server that trickles never runs into the socket's own timeout."""
    body = bytearray()
    while chunk := answer.read1(1 << 16):
        body += chunk
        if time.monotonic() > deadline:
            raise TimeoutError("too slow")
    want = answer.headers.get("Content-Length")
    if want is not None and int(want) != len(body):
        raise OSError(f"cut off after {len(body)} of {want} bytes")
    return bytes(body)


def download(url: str, seconds: float, second=False):
    """(HTTP status, body); status 0 if no answer arrived. All in `seconds`: up to three tries, or
    for the `second` address short ones until the time is up. One if there is no such file.
    """
    status = 0
    deadline = time.monotonic() + seconds
    for attempt in range(100 if second else 3):
        pause = 5 if second and attempt else 5 * attempt
        if deadline - time.monotonic() <= pause:
            break
        time.sleep(pause)
        left = deadline - time.monotonic()
        try:
            request = urllib.request.Request(url, headers={"Cache-Control": "no-cache"})
            with urllib.request.urlopen(
                request,
                timeout=min(SECOND_TRY_SECONDS if second else TRY_SECONDS, left),
            ) as answer:
                return answer.status, read_all(answer, deadline)
        except urllib.error.HTTPError as e:
            status = e.code
            if status in (404, 410):
                break
        except Exception as e:  # reset, timeout, cut off: urllib raises many kinds
            status = 0
            print(f"  {url}: {e!r}", file=sys.stderr)
    return status, b""


def valid(data: bytes) -> bool:
    """A whole format v2 list that boards take, with a plausible number of names."""
    if len(data) < 32 or data[:7] != b"ADBL\x02\x30\x10":
        return False
    count, crc = struct.unpack_from("<II", data, 8)
    return (
        MIN_ENTRIES <= count <= build_blocklist.MAX_ENTRIES
        and len(data) == size_of(count)
        and crc == zlib.crc32(data[32:])
    )


def size_of(count: int) -> int:
    return 32 + 4 * (build_blocklist.V2_BUCKETS + 1) + 4 * count


def without_covered(domains: set) -> set:
    """Without names below another one of the set: the firmware blocks those with it."""

    def covered(name):
        while "." in (name := name.partition(".")[2]):
            if name in domains:
                return True
        return False

    return {d for d in domains if not covered(d)}


class Sources:
    """Parsed sources. Each one is downloaded once per run, also if that fails."""

    def __init__(self, web, clock, now):
        self.web = web
        self.now = now
        self.clock = clock
        self.done = {}  # URL -> parse_source()'s result, or why there is none
        self.deadline = None  # of all further downloads together

    def limit(self, seconds: float):
        self.deadline = self.clock() + seconds

    def get(self, url: str):
        if url not in self.done:
            self.done[url] = self.load(url)
        if isinstance(self.done[url], str):
            raise BuildError(self.done[url])
        return self.done[url]

    def load(self, url: str):
        seconds = MAX_SECONDS
        if self.deadline is not None:
            seconds = min(seconds, self.deadline - self.clock())
        end = self.clock() + seconds
        addresses = build_blocklist.addresses(url)
        failed = []
        for address in addresses:
            left = end - self.clock()
            if address != addresses[-1]:
                left = min(left, FIRST_SECONDS)
            try:
                parsed = self.load_from(address, left, MIN_NAMES[url], bool(failed))
            except Exception as e:  # whatever is in that file: only this source fails
                failed.append(
                    str(e) if isinstance(e, BuildError) else f"{address}: {e!r}"
                )
                continue
            if failed:
                warn(f"used {address}, because: {failed[0]}")
            return parsed
        return "; ".join(failed)

    def load_from(self, url: str, seconds: float, min_names: int, second: bool):
        if seconds <= 0:
            raise BuildError(f"no time left to download {url}")
        print(f"  downloading {url} ...", file=sys.stderr)
        status, body = self.web(url, seconds, second)
        if status != 200:
            raise BuildError(f"cannot download {url} (HTTP {status})")
        text = body.decode("utf-8", "ignore")
        parsed = build_blocklist.parse_source(text)
        if len(parsed[0]) < min_names:
            raise BuildError(
                f"only {len(parsed[0]):,} names in {url}: a broken or moved source"
            )
        build_blocklist.check_copy(url, text, len(parsed[0]), self.now)
        return parsed


def build(want: SiteList, sources: Sources, previous: bytes, now: int, any_size: bool):
    """A new list, or `previous` itself if it has the same names. BuildError if it must not
    be published. `any_size`: also if it is far smaller or larger than `previous`."""
    domains, allow = set(), set()
    for url in want.sources:
        names, allowed, _ = sources.get(url)
        domains |= names
        allow |= allowed
    domains = build_blocklist.drop_unsafe(domains - allow - LEAVE_OUT, KEEP_WORKING)
    if want.compact:
        domains = without_covered(domains)
    new = build_blocklist.encode_v2(domains, now)
    count = count_of(new)
    if count < MIN_ENTRIES:
        raise BuildError(f"only {count:,} entries")
    build_blocklist.check_count(
        count, count_of(previous) if previous and not any_size else 0
    )
    # Bytes 16-23 are the build time. Count and CRC before it follow from the rest.
    return previous if previous[24:] == new[24:] else new


def count_of(data: bytes) -> int:
    return struct.unpack_from("<I", data, 8)[0]


def built_at(data: bytes) -> int:
    return struct.unpack_from("<q", data, 16)[0]


def index(files: dict) -> bytes:
    """lists.json for the lists that there are, from their headers."""
    lists = [
        {
            "id": x.id,
            "file": x.file,
            "count": count_of(files[x.file]),
            "size": len(files[x.file]),
            "built": built_at(files[x.file]),
        }
        for x in LISTS
        if x.file in files
    ]
    return (json.dumps({"schema": SCHEMA, "lists": lists}, indent=1) + "\n").encode()


def make_site(repo: str, rebuild: bool, web, now: int, clock, accept_jump: str):
    """({file name: bytes}, anything to deploy?, ids of stale lists). BuildError: deploy
    nothing. `accept_jump`: id of the list that may be far smaller or larger than before.
    """
    base = pages_url(repo)

    def fetch(name, again=""):
        # The query string goes past Pages' 10-minute CDN cache, so that a deploy right
        # after another one carries the newest lists over.
        seconds = TRY_SECONDS if again else MAX_SECONDS
        return web(f"{base}{name}?t={now}{again}", seconds)

    def published(want):
        """(HTTP status, the list, or b"" if there is no good one, the body as it came)"""
        status, body = fetch(want.file)
        print(f"{want.id}: published {len(body):,} bytes (HTTP {status})")
        if status != 200 or valid(body):
            return status, body, body
        warn(f"{want.id}: Pages sent no valid {want.file}")
        return status, b"", body

    def ask_again(want, first):
        """The list after all, or b"" if the file on Pages really is damaged."""
        status, body = fetch(want.file, again="-again")
        if status == 200 and valid(body):
            return body
        if status == 200 and body == first:
            return b""
        raise BuildError(
            f"two different answers for {want.file} (HTTP {status}): a deploy could delete a "
            "good list"
        )

    sources = Sources(web, clock, now)
    files, stale = {}, []

    # The default list, before anything that only the others need.
    status, old, _ = published(DEFAULT)
    good = old
    if not old:
        if status != 404 and not rebuild:
            raise BuildError(f"cannot read {DEFAULT.file} from Pages (HTTP {status})")
        url = f"https://github.com/{repo}/releases/download/blocklist/blocklist.bin"
        frozen = web(url, MAX_SECONDS)[1]
        good = frozen if valid(frozen) else b""
    if rebuild:
        good = build(DEFAULT, sources, good, now, accept_jump == DEFAULT.id)
    if not good:
        raise BuildError(f"no published {DEFAULT.file} to carry over")
    files[DEFAULT.file] = good
    changed = good != old

    extras = [(want, *published(want)) for want in LISTS if want is not DEFAULT]
    sources.limit(EXTRA_SECONDS)
    for want, status, old, body in extras:
        unclear = BuildError(
            f"cannot tell whether Pages has {want.file} (HTTP {status}): a deploy could "
            "delete it"
        )
        if status not in (200, 404):
            raise unclear
        good = old
        if rebuild:
            try:
                good = build(want, sources, old, now, accept_jump == want.id)
            except Exception as e:  # never at the expense of the default list
                why = str(e) if isinstance(e, BuildError) else repr(e)
                warn(f"{want.id}: not updated, {why}")
                # An error page can come with status 200 too. Only a file that starts like a
                # list can be a damaged list.
                if status == 200 and not body.startswith(b"ADBL"):
                    raise unclear from e
                if status == 200 and not old:
                    good = old = ask_again(want, body)
                if not old or now - built_at(old) >= STALE_DAYS * 86400:
                    stale.append(want.id)
        if good:
            files[want.file] = good
            changed |= good != old
        elif status == 200 and not rebuild:
            raise BuildError(
                f"{want.file} on Pages is damaged: run the daily build first"
            )
        else:
            warn(f"{want.id}: left out, there is no good published {want.file}")

    files["lists.json"] = index(files)
    status, old = fetch("lists.json")
    if status in (200, 404):
        changed |= old != files["lists.json"]
    return files, changed, stale


def main(argv, web=download, now=None, clock=time.monotonic) -> int:
    rebuild = argv[1:] == ["--rebuild"]
    if len(argv) != 1 and not rebuild:
        print("usage: site_lists.py <folder> [--rebuild]", file=sys.stderr)
        return 2
    repo = os.environ.get("GITHUB_REPOSITORY") or "denzilrdz/esp32-s3-adblock"
    try:
        files, changed, stale = make_site(
            repo,
            rebuild,
            web,
            int(now or time.time()),
            clock,
            accept_jump=os.environ.get("ACCEPT_SIZE_JUMP", ""),
        )
    except BuildError as e:
        print(
            f"  !! {e}\n  !! nothing to deploy: the site stays as it is",
            file=sys.stderr,
        )
        return 1
    folder = pathlib.Path(argv[0])
    folder.mkdir(parents=True, exist_ok=True)  # not there yet in a manual pages.yml run
    for name, data in files.items():
        (folder / name).write_bytes(data)
    if not rebuild:
        changed = True
    print(files["lists.json"].decode() + f"changed={str(changed).lower()}")
    with open(os.environ.get("GITHUB_OUTPUT") or os.devnull, "a") as f:
        f.write(f"changed={str(changed).lower()}\nstale={' '.join(stale)}\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
