#!/usr/bin/env python3
"""Writes a small starting corpus for each fuzz target (tools/fuzz.sh).

Seeds are generated rather than committed so the repository holds no binary files.
Usage: python3 fuzz/make_seeds.py <out-dir>   (one sub-directory per target)
"""

import json
import os
import struct
import sys

sys.path.insert(
    0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools")
)
import build_blocklist  # noqa: E402


def qname(name: str) -> bytes:
    out = b""
    for label in name.split("."):
        out += bytes([len(label)]) + label.encode()
    return out + b"\0"


def query(name: str, qtype: int, edns: bool = False, flags: int = 0x0100) -> bytes:
    msg = struct.pack(">HHHHHH", 0xBEEF, flags, 1, 0, 0, 1 if edns else 0)
    msg += qname(name) + struct.pack(">HH", qtype, 1)
    if edns:  # OPT: root name, type 41, 1232 bytes, DO=1, no options
        msg += b"\0" + struct.pack(">HHIH", 41, 1232, 0x8000, 0)
    return msg


def response(name: str, qtype: int, rdata: bytes, opt: bool = False) -> bytes:
    msg = struct.pack(">HHHHHH", 0x1234, 0x8180, 1, 1, 0, 1 if opt else 0)
    msg += qname(name) + struct.pack(">HH", qtype, 1)
    msg += b"\xc0\x0c" + struct.pack(">HHIH", qtype, 1, 300, len(rdata)) + rdata
    if opt:
        msg += b"\0" + struct.pack(">HHIH", 41, 1232, 0, 0)
    return msg


def answers(name: str, qtype: int, records: list[tuple[str, int, bytes]]) -> bytes:
    msg = struct.pack(">HHHHHH", 0x1234, 0x8180, 1, len(records), 0, 0)
    msg += qname(name) + struct.pack(">HH", qtype, 1)
    for owner, rtype, rdata in records:
        msg += qname(owner) + struct.pack(">HHIH", rtype, 1, 300, len(rdata)) + rdata
    return msg


def nxdomain(name: str) -> bytes:
    msg = struct.pack(">HHHHHH", 0x1234, 0x8183, 1, 0, 1, 0)
    msg += qname(name) + struct.pack(">HH", 1, 1)
    soa = qname("ns.example.com") + qname("admin.example.com")
    soa += struct.pack(">IIIII", 1, 3600, 600, 86400, 60)
    msg += b"\xc0\x0c" + struct.pack(">HHIH", 6, 1, 900, len(soa)) + soa
    return msg


def mdns(name: str) -> bytes:
    """An mDNS reply as the component sends it: SRV, then the address it points to."""
    msg = struct.pack(">HHHHHH", 0, 0x8400, 0, 1, 0, 1)
    msg += qname("Blocker._http._tcp.local")
    srv = struct.pack(">HHH", 0, 0, 80) + qname(name)
    msg += struct.pack(">HHIH", 33, 0x8001, 120, len(srv)) + srv
    owner = 0xC000 | (len(msg) - len(qname(name)))
    return msg + struct.pack(">HHHIH4B", owner, 1, 0x8001, 120, 4, 192, 168, 1, 53)


def dhcp(name: bytes, program: bytes) -> bytes:
    """A DHCP request with a host name and the program that sent it."""
    head = bytes([1, 1, 6, 0]) + bytes(24) + b"\x02\0\0\0\0\1"
    options = b"\x35\1\3" + b"".join(
        bytes([code, len(text)]) + text for code, text in ((12, name), (60, program))
    )
    return head.ljust(236, b"\0") + b"\x63\x82\x53\x63" + options + b"\xff"


def service(zone: str, instance: str, txt: list[bytes], times: int = 1) -> bytes:
    """An mDNS answer to a question of our own, from 192.168.1.9."""
    msg = struct.pack(">HHHHHH", 7, 0x8400, 1, 1 + times, 0, 1)
    msg += qname(zone) + struct.pack(">HH", 12, 1)
    target = bytes([len(instance)]) + instance.encode() + b"\xc0\x0c"
    texts = b"".join(bytes([len(t)]) + t for t in txt)
    pointer = b"\xc0\x0c" + struct.pack(">HHIH", 12, 1, 10, len(target)) + target
    msg += pointer * times
    msg += target + struct.pack(">HHIH", 16, 0x8001, 10, len(texts)) + texts
    return (
        msg + qname("box.local") + struct.pack(">HHIH4B", 1, 1, 10, 4, 192, 168, 1, 9)
    )


def slow_answer() -> bytes:
    """The mDNS answer that takes the most work known, slowAnswer() in test/test_discovery."""
    msg = struct.pack(">HHHHHH", 7, 0x8400, 1, 25, 0, 0)
    msg += qname("_googlecast._tcp.local") + struct.pack(">HH", 12, 1)
    zone = b"\xc0\x0c"
    instances = [b"\x33" + c + b"x" * 50 + zone for c in (b"a", b"b", b"c", b"d")]
    text = b"S\x80s" * 34
    txt = b"".join(bytes([len(t)]) + t for t in (b"fn=" + text, b"md=" + text[:66]))
    records = [(zone, 12, i) for i in instances]
    records += [(i, 16, txt) for i in reversed(instances)] + [(zone, 16, b"")] * 17
    for owner, rtype, data in records:
        msg += owner + struct.pack(">HHIH", rtype, 1, 10, len(data)) + data
    return msg


def signed(image: bytes, last: bytes = b"1") -> bytes:
    """A firmware file with the trailer of a release (lib/core/update/signature.h)."""
    der = b"\x30\x44\x02\x20" + bytes(range(32)) + b"\x02\x20" + bytes(range(32))
    names = b"esp32s3".ljust(16, b"\0") + b"1.0.0".ljust(16, b"\0")
    return image + names + der.ljust(80, b"\0") + b"S3ADBLOCK-SIG-" + last + b"\n"


def seeds():
    a = response("example.com", 1, bytes([93, 184, 216, 34]))
    aaaa = response("example.com", 28, bytes(15) + b"\1", opt=True)
    doh_head = (
        b"HTTP/1.1 200 OK\r\nContent-Type: application/dns-message\r\n"
        b"Content-Length: %d\r\nConnection: keep-alive\r\n\r\n" % len(a)
    )
    kids = {
        "name": "Kids",
        "safeSearch": True,
        "youtube": "strict",
        "services": ["tiktok", "youtube"],
        "bedtimes": [{"days": [0, 1, 2, 3, 4], "from": "21:00", "to": "07:00"}],
        "allow": ["school.example.com"],
        "block": ["example.com"],
        "devices": ["aa:bb:cc:dd:ee:ff", "192.168.1.20"],
    }
    settings = {
        "format": "esp32-s3-adblock-settings",
        "version": 1,
        "firmware": "0.8.0",
        "hostname": "s3adblock",
        "exported": "2026-12-07 10:00",
        "settings": {},
        "blocklist": {"url": "https://example.com/list.bin", "time": "02:00"},
        "rules": {
            "block": ["ads.example.com"],
            "allow": ["good.example.com"],
            "blockPatterns": ["ads*.example.com"],
            "allowPatterns": ["*good*"],
        },
        "bans": ["192.168.1.50"],
        "bansByMac": [
            {
                "mac": "02:00:00:00:00:01",
                "ip": "192.168.1.50",
                "madeFor": "192.168.1.20",
            }
        ],
        "devices": [{"mac": "02:00:00:00:00:01", "name": "Küche", "type": "tv"}],
        "profiles": [kids],
    }
    profiles = (
        b"profiles 1\np 1 1 2 -1 Kids\ns 1 tiktok\nb 1 62 1260 420\n"
        b"+ 1 school.example.com\n- 1 example.com\np 2 0 0 1767229200 Guests\n"
        b"d 1 02:00:00:00:00:0a 192.168.1.20 192.168.1.20 -\n"
        b"d 2 - 192.168.1.21 192.168.1.21 -\n"
        b"d 2 02:00:00:00:00:0b - 192.168.1.22 shared\n"
    )
    return {
        "dns_query": {
            "a": query("example.com", 1),
            "aaaa_edns": query("Ads.Example.COM", 28, edns=True),
            "https_cd": query("tracker.example.net", 65, edns=True, flags=0x0110),
        },
        "dns_response": {
            "a": b"\x00\x00" + a,
            "aaaa_opt": b"\x19\x41" + aaaa,
            "nxdomain": b"\x08\x80" + nxdomain("example.com"),
        },
        "answer_check": {
            "chain": b"\x33\x06"
            + answers(
                "metrics.shop.example",
                1,
                [
                    ("metrics.shop.example", 5, qname("shop.cdn.example")),
                    ("shop.cdn.example", 5, qname("x.tracker.example")),
                    ("x.tracker.example", 1, bytes([192, 168, 1, 1])),
                ],
            ),
            "aaaa": b"\x26\x00"
            + response("metrics.shop.example", 28, b"\xfd" + bytes(14) + b"\1"),
            "hints": b"\x2b\x00"
            + response(
                "metrics.shop.example",
                65,
                b"\0\1\0"
                + struct.pack(">HH4B", 4, 4, 10, 0, 0, 1)
                + struct.pack(">HH", 6, 16)
                + bytes(15)
                + b"\1",
            ),
        },
        "stream": {
            "dot": b"\x00\x00\x00\x00\x00" + struct.pack(">H", len(a)) + a,
            "doh": b"\x00\x00\x00\x00\x00\x00\x00\x01" + doh_head + a,
        },
        "blocklist": {
            "small": build_blocklist.encode_v2(
                ["ads.example.com", "tracker.example.net"], 1767225600
            ),
        },
        "settings": {"full": json.dumps(settings, indent=2).encode()},
        "rules": {
            "rewrites": b"\0nas.home 192.168.1.10 1767229200\n*.lab.home fd00::1 0\n"
            b"www.home nas.home 1767229200\n",
            "patterns": b"\x02ads*.example.com\nx.ads1.example.com\n*doubleclick*\n**.a*b**c\n*.xyz\n",
            "names": b"\x0102:00:00:00:00:01 192.168.1.50 192.168.1.20 - phone Dana's phone\n"
            b"02:00:00:00:00:02 10.0.0.7 10.0.0.7 shared - TV\n- 10.0.0.8 - - tv \n",
            "bans": b"\x05192.168.1.50\n10.0.0.7\n#02:00:00:00:00:01 192.168.1.50 192.168.1.20 -\n"
            b"#02:00:00:00:00:02 - 10.0.0.7 shared\n",
            "domains": b"\x02*.Ads.Example.com.\n  tracker.example.net \n",
            "add": b"\x03nas.home 192.168.1.10",
        },
        "profiles": {
            "file": b"\x01" + profiles,
            "store": b"\x03" + profiles,
            "json": b"\0" + json.dumps(kids).encode(),
            "settings": b"\x02" + json.dumps({**kids, "newer": [1]}).encode(),
        },
        "firmware": {
            "signed": b"\x06" + signed(b"\xe9" + bytes(300)),
            "only_trailer": b"\x7f" + signed(b""),
            "later_format": b"\x20" + signed(b"\xe9" * 40, b"2"),
            "unsigned": b"\x01" + b"\xe9" + bytes(200),
        },
        "mdns_nsec": {
            "own": b"\x20" + mdns("s3adblock.local"),
            "no_room": b"\x10" + mdns("s3adblock.local"),
            "other": b"\x20" + mdns("other.local"),
        },
        "discovery": {  # the first byte: the service (kServices), 0x80 DHCP, 0xff the file
            "phone": b"\x80" + dhcp(b"Acme-Nova-5", b"android-dhcp-16"),
            "speaker": b"\x80" + dhcp(b"", b"dhcpcd-6.8.2:Linux-4.4.22+:armv7l:Acme"),
            "music": b"\1"
            + service("_spotify-connect._tcp.local", "SpotifyConnect", [b""]),
            "tv": b"\7" + service("_airplay._tcp.local", "Den", [b"model=AppleTV11,1"]),
            "cast": b"\x08"
            + service("_googlecast._tcp.local", "x", [b"fn=Den", b"md=Nest Mini"]),
            # As much work as possible: no UTF-8, the same instance four times.
            "slow_dhcp": b"\x80" + dhcp(b"\x80" * 255, b"dhcpcd-" + b":arm" * 62),
            "slow_mdns": b"\x08"
            + service(
                "_googlecast._tcp.local", "x", [b"fn=" + b"\x80" * 249] * 2, times=4
            ),
            "slow_instances": b"\x08" + slow_answer(),
            "file": b"\xff02:00:00:00:00:01 9 5 tv Den\n02:00:00:00:00:02 0 1 smart \n",
        },
        "follow": {
            "address": b"\0\0http://s3adblock.local/",
            "ip": b"\0\x00192.168.1.5",
            "key": b"\x01\x000000-0000-0000-0000-0000-0000-0000",
            "request": b"\x02\0" + (b"ABF\x01" + bytes(12 + 120 + 16)).hex().encode(),
            "reply": b"\x03\0ABF\x01"
            + bytes(12)
            + b"\x02"
            + bytes(79)
            + b"{}"
            + bytes(16),
            "http": b"\x04\x20HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nabcd",
        },
        "portal": {
            "join": b"\x90\x0a486f6d65\n\n\nHome",
            "wifi": b"\x91\x0a486f6d65\n\n12345678\nHome",
            "typed": b"\x01\x06\nCaf\xc3\xa9\n12345678\n<b>\"'&\xff",
            "password": b"\x02\x0612345678\nblocker-password\nblocker-password\nHome",
            "failed": b"\xa7\x04\n\n\n\xe2\x80\xaeemoH",
        },
    }


def main() -> None:
    if len(sys.argv) != 2 or sys.argv[1].startswith("-"):
        sys.exit("usage: make_seeds.py <out-dir>")
    for target, files in seeds().items():
        d = os.path.join(sys.argv[1], target)
        os.makedirs(d, exist_ok=True)
        for name, data in files.items():
            with open(os.path.join(d, name), "wb") as f:
                f.write(data)


if __name__ == "__main__":
    main()
