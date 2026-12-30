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
built keeps its published version, or is left out if there is none yet, with a warning. If
Pages doesn't say whether it has one (an outage), the run fails too: a deploy would delete it.

Only while Pages has no blocklist.bin (404: before the first such deploy) the old 'blocklist'
release asset stands in. It is immutable, so frozen since Dec 2026: during any other error it
only serves for a rebuild's size check.

Writes changed=true|false to $GITHUB_OUTPUT (false: nothing to deploy). A deploy gives every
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
from build_blocklist import BuildError, warn

HAGEZI = "https://raw.githubusercontent.com/hagezi/dns-blocklists/main/wildcard/"


class SiteList(NamedTuple):
    id: str  # in lists.json. The page keeps the names and texts for people
    file: str  # never changes: boards store its URL
    sources: tuple
    compact: bool  # leave out names that a listed parent covers


# From the mildest to the strictest. Each one has all sources of the one before, so a step up
# only adds names: Hagezi's lists aren't supersets of each other, as they leave out names that
# a blocker finds through their CNAME, which this firmware doesn't look at.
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

# Messaging, shopping and paying keep working: like PROTECTED, but only for these lists (a
# list of your own may block social media). A single tracker below one of them can be listed.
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
}


def pages_url(repo: str) -> str:
    owner, name = repo.split("/")
    return f"https://{owner.lower()}.github.io/{name}/"


def download(url: str):
    """(HTTP status, body); status 0 if no answer arrived. Three tries unless the server says
    that there is no such file."""
    status = 0
    for attempt in range(3):
        if attempt:
            time.sleep(5 * attempt)
        try:
            request = urllib.request.Request(url, headers={"Cache-Control": "no-cache"})
            with urllib.request.urlopen(request, timeout=120) as answer:
                return answer.status, answer.read()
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

    def __init__(self, web):
        self.web = web
        self.done = {}

    def get(self, url: str):
        if url not in self.done:
            print(f"  downloading {url} ...", file=sys.stderr)
            status, body = self.web(url)
            self.done[url] = (
                build_blocklist.parse_source(body.decode("utf-8", "ignore"))
                if status == 200
                else None
            )
            if status != 200:
                print(f"  HTTP {status}", file=sys.stderr)
        if self.done[url] is None:
            raise BuildError(f"cannot download {url}")
        return self.done[url]


def build(want: SiteList, sources: Sources, previous: bytes, now: int) -> bytes:
    """A new list, or `previous` itself if it has the same names. BuildError if it must not
    be published."""
    domains, allow = set(), set()
    for url in want.sources:
        names, allowed, _ = sources.get(url)
        domains |= names
        allow |= allowed
    domains = build_blocklist.drop_unsafe(domains - allow, KEEP_WORKING)
    if want.compact:
        domains = without_covered(domains)
    new = build_blocklist.encode_v2(domains, now)
    count = count_of(new)
    if count < MIN_ENTRIES:
        raise BuildError(f"only {count:,} entries")
    build_blocklist.check_count(count, count_of(previous) if previous else 0)
    # Bytes 16-23 are the build time. Count and CRC before it follow from the rest.
    return previous if previous[24:] == new[24:] else new


def count_of(data: bytes) -> int:
    return struct.unpack_from("<I", data, 8)[0]


def index(files: dict) -> bytes:
    """lists.json for the lists that there are, from their headers."""
    lists = [
        {
            "id": x.id,
            "file": x.file,
            "count": count_of(files[x.file]),
            "size": len(files[x.file]),
            "built": struct.unpack_from("<q", files[x.file], 16)[0],
        }
        for x in LISTS
        if x.file in files
    ]
    return (json.dumps({"schema": SCHEMA, "lists": lists}, indent=1) + "\n").encode()


def make_site(repo: str, rebuild: bool, web, now: int):
    """({file name: bytes}, anything to deploy?). BuildError: deploy nothing."""
    base = pages_url(repo)

    def published(name):
        # The query string goes past Pages' 10-minute CDN cache, so that a deploy right
        # after another one carries the newest lists over.
        return web(f"{base}{name}?t={now}")

    sources = Sources(web)
    files, changed = {}, False
    for want in LISTS:
        status, old = published(want.file)
        if status == 200 and not valid(old):
            warn(f"{want.id}: the published {want.file} is damaged")
            old = b""
        print(f"{want.id}: published {len(old):,} bytes (HTTP {status})")
        fallback = b""
        if want is DEFAULT:
            if not old:
                if status != 404 and not rebuild:
                    raise BuildError(
                        f"cannot read {want.file} from Pages (HTTP {status})"
                    )
                fallback = web(
                    f"https://github.com/{repo}/releases/download/blocklist/blocklist.bin"
                )[1]
                fallback = fallback if valid(fallback) else b""
        elif status not in (200, 404):
            raise BuildError(
                f"cannot tell whether Pages has {want.file} (HTTP {status}): a deploy could delete it"
            )

        new = old or fallback
        if rebuild:
            try:
                new = build(want, sources, new, now)
            except BuildError as e:
                if want is DEFAULT:
                    raise
                warn(f"{want.id}: not updated, {e}")
        if not new:
            if want is DEFAULT:
                raise BuildError(f"no published {want.file} to carry over")
            warn(f"{want.id}: left out, there is no published {want.file}")
            continue
        files[want.file] = new
        changed |= new != old

    files["lists.json"] = index(files)
    status, old = published("lists.json")
    if status in (200, 404):
        changed |= old != files["lists.json"]
    return files, changed


def main(argv, web=download, now=None) -> int:
    rebuild = argv[1:] == ["--rebuild"]
    if len(argv) != 1 and not rebuild:
        print("usage: site_lists.py <folder> [--rebuild]", file=sys.stderr)
        return 2
    repo = os.environ.get("GITHUB_REPOSITORY") or "denzilrdz/esp32-s3-adblock"
    try:
        files, changed = make_site(repo, rebuild, web, int(now or time.time()))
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
        f.write(f"changed={str(changed).lower()}\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
