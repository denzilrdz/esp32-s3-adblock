#!/usr/bin/env python3
"""Preprocess hosts/domain blocklists into a hashed blocklist for the ad blocker.

Output is format v2 (see docs/ARCHITECTURE.md section 6.1): a 32-byte header ("ADBL",
version 2, 48-bit FNV-1a hashes, 16-bit bucket prefix, entry count, CRC-32, build
time), a 65537-entry bucket table and the sorted 32-bit suffixes. MUST match
lib/core/blocklist/{hash,format}.h.

Usage: build_blocklist.py [--allow-missing] [--previous old.bin] [out.bin] [src ...]
  src = local file or URL. With none given, downloads a balanced daily-driver set
  (StevenBlack base + Hagezi Light) ~= 180k entries: blocks ads/trackers/malware
  but leaves WhatsApp/Instagram/social/messaging working.

  For the aggressive "test the limits" build (also blocks social/messaging):
    build_blocklist.py blocklist.bin \\
      https://raw.githubusercontent.com/StevenBlack/hosts/master/alternates/fakenews-gambling-porn-social/hosts \\
      https://gitlab.com/hagezi/mirror/-/raw/main/dns-blocklists/wildcard/ultimate-onlydomains.txt

Safety checks (audit 2026-11: the daily build trusted its third-party sources
completely, and the firmware blocks every subdomain of a listed name):
  - entries that would block a PROTECTED name (the update site, GitHub, the upstream
    DNS and NTP servers, big shared hosting) are dropped with a warning;
  - bare TLDs and second-level public suffixes (co.uk, com.au) are dropped;
  - more than MAX_ENTRIES names fails (the firmware refuses such a list);
  - with --previous, a count below half or above double the old list fails, so a
    truncated or bloated source can't replace a good list.
"""

import datetime
import re
import struct
import sys, os, time, urllib.request, zlib

FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3
U64 = (1 << 64) - 1

# Format v2 (this firmware)
V2_HASH_BITS = 48
V2_PREFIX_BITS = 16
V2_MASK = (1 << V2_HASH_BITS) - 1
V2_BUCKETS = 1 << V2_PREFIX_BITS

# Default daily-driver list: ads + trackers + malware, WhatsApp/social keep working.
# ~180k entries (~1 MB in format v2). Hagezi's wildcard lists drop subdomains the
# firmware's parent matching already covers. The stricter published lists: site_lists.py.
# Hagezi's lists from the project's own mirrors: its GitHub account answers 404 since 31 Dec 2026
# (the README of that repository names both, still to be read on jsDelivr as of July 2026). Never go
# back to that address: whoever gets the free name could put a list of their own there. And not
# jsDelivr, whose copy stopped in July 2026.
HAGEZI = "https://gitlab.com/hagezi/mirror/-/raw/main/dns-blocklists/wildcard/"
HAGEZI_2 = (
    "https://codeberg.org/hagezi/mirror2/raw/branch/main/dns-blocklists/wildcard/"
)
# Days. The lists are made every day, so a copy this old comes from a mirror that has stopped. Less
# would fail a source during a few days off. StevenBlack has no such limit: that is no copy, and
# its pauses last up to 11 days.
MAX_AGE_DAYS = 7
DEFAULT_SOURCES = [
    "https://raw.githubusercontent.com/StevenBlack/hosts/master/hosts",  # base: ads + malware
    HAGEZI + "light-onlydomains.txt",  # Hagezi Light (wildcard = domain + subdomains)
]

# ||domain^  or  @@||domain^  optionally followed by $modifiers
ADG = re.compile(r"^(@@)?\|\|([a-z0-9._-]+)\^?(\$.*)?$", re.I)

ALLOW_MISSING = False

# lib/core/blocklist/format.h kMaxListEntries: two lists must fit in LittleFS.
MAX_ENTRIES = 900_000

# Never blocked, nor any parent of them (the firmware's parent matching would block
# them through it): the board's update path and installer, the upstream resolvers and
# NTP, and shared hosting whose parent would take out large parts of the web.
PROTECTED = {
    "github.com",
    "api.github.com",
    "denzilrdz.github.io",
    "check.denzilrdz.github.io",  # "Is it working?" (lib/core/diag/dns_check.h)
    "raw.githubusercontent.com",
    "objects.githubusercontent.com",
    "release-assets.githubusercontent.com",
    "registry.npmjs.org",
    "cloudflare-dns.com",
    "one.one.one.one",
    "dns.quad9.net",
    "pool.ntp.org",
    "time.cloudflare.com",
    "a.cloudfront.net",
    "a.amazonaws.com",
    "a.azureedge.net",
    "a.akamaized.net",
    "a.fastly.net",
    "a.appspot.com",
    "a.herokuapp.com",
    "a.pages.dev",
    "a.workers.dev",
    "a.googleusercontent.com",
    "www.google.com",
    "www.apple.com",
    "www.microsoft.com",
}

# Widely used second-level public suffixes: listing one would block a whole country's
# companies. An explicit set, not a pattern: lists deliberately block abused
# free-subdomain hosts that look alike (co.cc, co.nf).
PUBLIC_SUFFIXES = {
    "co.uk",
    "org.uk",
    "ac.uk",
    "gov.uk",
    "me.uk",
    "ltd.uk",
    "plc.uk",
    "net.uk",
    "nhs.uk",
    "com.au",
    "net.au",
    "org.au",
    "edu.au",
    "gov.au",
    "co.nz",
    "org.nz",
    "govt.nz",
    "co.jp",
    "ne.jp",
    "or.jp",
    "ac.jp",
    "go.jp",
    "co.kr",
    "or.kr",
    "go.kr",
    "co.in",
    "net.in",
    "org.in",
    "gov.in",
    "ac.in",
    "nic.in",
    "co.za",
    "org.za",
    "gov.za",
    "com.br",
    "net.br",
    "org.br",
    "gov.br",
    "com.mx",
    "gob.mx",
    "com.ar",
    "gob.ar",
    "com.cn",
    "net.cn",
    "org.cn",
    "gov.cn",
    "com.hk",
    "com.tw",
    "com.sg",
    "gov.sg",
    "com.my",
    "com.ph",
    "com.tr",
    "gov.tr",
    "co.id",
    "go.id",
    "co.il",
    "gov.il",
    "com.sa",
    "com.eg",
    "com.pk",
    "com.ng",
    "co.ke",
    "com.vn",
    "co.th",
    "com.ua",
}


def is_public_suffix(d: str) -> bool:
    return "." not in d or d in PUBLIC_SUFFIXES


def blocks_protected(d: str, more=()) -> str:
    """The protected name that listing d would block (d is it, or a parent of it), or ""."""
    return min(
        (p for p in (*PROTECTED, *more) if p == d or p.endswith("." + d)), default=""
    )


def warn(msg: str) -> None:
    # A GitHub Actions annotation shows on the workflow run's summary page.
    print(
        ("::warning::" if os.environ.get("GITHUB_ACTIONS") else "warning: ") + msg,
        file=sys.stderr,
    )


def count_of(path: str) -> int:
    with open(path, "rb") as f:
        head = f.read(12)
    if len(head) < 12 or head[:4] != b"ADBL":
        raise ValueError(f"{path} is not a format v2 blocklist")
    return struct.unpack_from("<I", head, 8)[0]


def fnv64(b: bytes) -> int:
    h = FNV_OFFSET
    for c in b:
        h = ((h ^ c) * FNV_PRIME) & U64
    return h


def hash48(name: str) -> int:
    """v2 hash: FNV-1a 64 truncated to 48 bits. Must match lib/core/blocklist/hash.h."""
    return fnv64(name.encode()) & V2_MASK


def norm(d: str) -> str:
    return d.strip().lower().lstrip("*").lstrip(".").rstrip(".")


def encode_v2(domains, build_time=None) -> bytes:
    """Serialises a set of domain names into format v2."""
    hashes = sorted({hash48(d) for d in domains})
    starts = [0] * (V2_BUCKETS + 1)
    for h in hashes:
        starts[(h >> 32) + 1] += 1
    for b in range(1, V2_BUCKETS + 1):
        starts[b] += starts[b - 1]
    payload = struct.pack("<%dI" % (V2_BUCKETS + 1), *starts)
    payload += struct.pack("<%dI" % len(hashes), *[h & 0xFFFFFFFF for h in hashes])
    header = struct.pack(
        "<4sBBBBIIq8x",
        b"ADBL",
        2,
        V2_HASH_BITS,
        V2_PREFIX_BITS,
        0,
        len(hashes),
        zlib.crc32(payload) & 0xFFFFFFFF,
        int(time.time() if build_time is None else build_time),
    )
    return header + payload


class BuildError(Exception):
    """A list that must not be published. The text says why."""


def addresses(src: str) -> list:
    """Where to get a source: the second address only if the first fails or has an old copy."""
    if src.startswith(HAGEZI):
        return [src, HAGEZI_2 + src[len(HAGEZI) :]]
    return [src]


def check_copy(src: str, text: str, names: int, now: float) -> None:
    """Raises BuildError if a mirror's copy is too old, doesn't say how old it is, or has fewer
    `names` than it says (cut off)."""
    if not src.startswith((HAGEZI, HAGEZI_2)):
        return
    m = re.search(
        r"^# Last modified: (\d+ [A-Z][a-z]{2} \d{4} \d\d:\d\d) UTC\s*$",
        text[:4096],
        re.M,
    )
    if not m:
        raise BuildError(f"no date in {src}")
    try:
        made = datetime.datetime.strptime(m[1] + " +0000", "%d %b %Y %H:%M %z")
    except ValueError:
        raise BuildError(f"no such date as {m[1]} in {src}") from None
    age = now - made.timestamp()
    if age > MAX_AGE_DAYS * 86400:
        raise BuildError(f"{src} is an old copy, of {m[1]}")
    if age < -86400:
        raise BuildError(f"{src} has a date in the future, {m[1]}")
    # 0.1%: an odd entry that parse_source() skips must not stop the lists.
    m = re.search(r"^# Number of entries: (\d{1,9})\s*$", text[:4096], re.M)
    if m and names < 0.999 * int(m[1]):
        raise BuildError(f"only {names:,} of {int(m[1]):,} names in {src}: cut off")


def read_source(src: str) -> str:
    if os.path.exists(src):
        return open(src, errors="ignore").read()
    failed = []
    for url in addresses(src):
        print(f"  downloading {url} ...", file=sys.stderr)
        try:
            with urllib.request.urlopen(url, timeout=180) as answer:
                text = answer.read().decode("utf-8", "ignore")
            check_copy(url, text, len(parse_source(text)[0]), time.time())
            return text
        except Exception as e:
            failed.append(f"{url}: {e}")
    raise BuildError("; ".join(failed))


def parse_source(text: str):
    """(blocked names, allowed names, rules a DNS hash list cannot express) of one source."""
    domains, allow = set(), set()
    skipped = 0
    for line in text.splitlines():
        line = (
            line.split("#", 1)[0].strip()
            if not line.lstrip().startswith(("||", "@@"))
            else line.strip()
        )
        if not line or line[0] in "!/[":
            continue
        # AdGuard / ABP basic rules: ||example.com^  and allow rules @@||example.com^
        m = ADG.match(line)
        if m:
            if m.group(
                3
            ):  # has $modifiers (client/dnstype/etc.) -> can't express, skip
                skipped += 1
                continue
            (allow if m.group(1) else domains).add(norm(m.group(2)))
            continue
        if line.startswith(("||", "@@", "|")) or any(c in line for c in "^$*"):
            skipped += 1
            continue  # other adblock syntax (regex, wildcards, cosmetic) -> skip
        parts = line.split()
        if parts[0] in ("0.0.0.0", "127.0.0.1", "::1", "::"):
            entries = parts[1:]
        else:
            entries = parts if len(parts) == 1 else []
        for d in entries:
            d = norm(d)
            if "." in d and " " not in d:
                domains.add(d)
    return domains, allow, skipped


def drop_unsafe(domains, protected=()) -> set:
    """`domains` without those that would block a TLD, a public suffix, a PROTECTED name or
    one of `protected`. A warning for each."""
    suffixes = sorted(d for d in domains if is_public_suffix(d))
    unsafe = {
        d: hit for d in sorted(domains) if (hit := blocks_protected(d, protected))
    }
    for d in suffixes:
        warn(f"dropped {d}: a TLD or public suffix would block every site under it")
    for d, hit in unsafe.items():
        warn(f"dropped {d}: it would block {hit}, which must keep working")
    return domains - set(suffixes) - set(unsafe)


def check_count(n: int, old: int = 0, old_name: str = "the previous list") -> None:
    """Raises BuildError if the firmware refuses `n` names, or if `n` is too far from the
    `old` count (0 = no previous list)."""
    if n > MAX_ENTRIES:
        raise BuildError(
            f"{n:,} entries: more than the firmware accepts ({MAX_ENTRIES:,})"
        )
    if old and not (old / 2 <= n <= old * 2):
        raise BuildError(
            f"{n:,} entries vs {old:,} in {old_name}: a change that large looks like a "
            "broken or tampered source; not replacing the list"
        )


def main():
    global ALLOW_MISSING
    argv = sys.argv[1:]
    previous = None
    if "--previous" in argv:
        i = argv.index("--previous")
        previous = argv[i + 1]
        del argv[i : i + 2]
    args = [a for a in argv if a != "--allow-missing"]
    ALLOW_MISSING = "--allow-missing" in argv
    out = args[0] if args else "blocklist.bin"
    sources = args[1:] if len(args) > 1 else DEFAULT_SOURCES

    domains, allow = set(), set()
    skipped = 0
    for src in sources:
        try:
            data = read_source(src)
        except Exception as e:
            # Fail loudly: silently dropping a source shrinks the list without anyone noticing
            # (happened when Hagezi retired domains/light.txt). Pass --allow-missing to continue.
            print(f"  !! FAILED to read {src}: {e}", file=sys.stderr)
            if not ALLOW_MISSING:
                sys.exit(1)
            continue
        names, allowed, unusable = parse_source(data)
        domains |= names
        allow |= allowed
        skipped += unusable
    if allow:
        before = len(domains)
        domains -= allow
        print(
            f"allowlisted      : {before - len(domains):,} removed ({len(allow):,} @@ rules)",
            file=sys.stderr,
        )
    if skipped:
        print(
            f"skipped rules    : {skipped:,} (adblock syntax that a DNS hash list cannot express)",
            file=sys.stderr,
        )
    domains = drop_unsafe(domains)

    hashes = [hash48(d) for d in domains]
    n = len(set(hashes))
    try:
        check_count(n, count_of(previous) if previous else 0, previous)
    except BuildError as e:
        print(f"  !! {e}", file=sys.stderr)
        sys.exit(1)
    blob = encode_v2(domains)
    collisions = len(hashes) - len(set(hashes))
    with open(out, "wb") as f:
        f.write(blob)

    print(f"source domains   : {len(domains):,}")
    print(f"hash entries     : {n:,}  ({V2_HASH_BITS}-bit)")
    print(f"collisions       : {collisions}  (domains sharing a hash -> over-block)")
    print(
        f"file             : {len(blob):,} bytes  ({len(blob) / 1024 / 1024:.2f} MB)  -> {out}"
    )


if __name__ == "__main__":
    main()
