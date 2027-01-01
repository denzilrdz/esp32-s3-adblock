#!/usr/bin/env python3
"""The signature of a release firmware (docs/ARCHITECTURE.md §9): public keys and checks.

  firmware_signature.py keys                     are both public keys set? (else exit 1)
  firmware_signature.py target                   the target of this build (platformio.ini)
  firmware_signature.py check <file> <vX.Y.Z>    is it signed for that version and target,
                        [--built <unsigned.bin>]   and with the image that was built?
                        [--older <X.Y.Z>]          and by a key that every release from this
                                                   version on knows? (needs the git tags)

Standard library and the openssl command only. It never sees a private key: the job `sign`
in .github/workflows/release.yml signs, tools/make_signing_keys.sh makes the keys. The board's
own check is lib/core/update/signature.cpp.
"""

from __future__ import annotations  # the python3 of macOS is 3.9

import argparse
import base64
import hashlib
import pathlib
import re
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
ROLES = ("main", "spare")
NOT_SET = "NOT SET"
MAGIC = b"S3ADBLOCK-SIG-1\n"
DOMAIN = b"esp32-s3-adblock firmware v1".ljust(32, b"\0")
TRAILER = 128
VERSION = re.compile(r"\d{1,4}\.\d{1,4}\.\d{1,4}")
TARGET = re.compile(r"[a-z0-9-]{1,15}")
# A P-256 public key in DER: always these 26 bytes, then the point (0x04, X, Y).
SPKI = bytes.fromhex("3059301306072a8648ce3d020106082a8648ce3d030107034200")
# The curve P-256: y^2 = x^3 - 3x + B (mod P).
P = 2**256 - 2**224 + 2**192 + 2**96 - 1
B = 0x5AC635D8AA3A93E7B3EBBD55769886BC651D06B0CC53B0F63BCE3C3E27D2604B
PEM = re.compile(
    r"-----BEGIN PUBLIC KEY-----\n([A-Za-z0-9+/=\n]+)-----END PUBLIC KEY-----\n?"
)


class Refused(Exception):
    pass


def point(text: str, name: str) -> bytes | None:
    """The 65 bytes of the public key in a PEM file; None if it says NOT SET."""
    text = text.replace("\r\n", "\n")
    if text.split("\n")[0] == NOT_SET:
        return None
    m = PEM.fullmatch(text)
    try:
        der = (
            base64.b64decode(m.group(1).replace("\n", ""), validate=True) if m else b""
        )
    except ValueError:
        der = b""
    if len(der) != 91 or der[:26] != SPKI or der[26] != 4:
        raise Refused(f"{name} holds neither a P-256 public key nor the line {NOT_SET}")
    x, y = int.from_bytes(der[27:59], "big"), int.from_bytes(der[59:], "big")
    if x >= P or y >= P or (y * y - (x * x * x - 3 * x + B)) % P:
        raise Refused(f"{name} is damaged: this is no point of the curve P-256")
    return der[26:]


def keys_of(texts: dict) -> dict:
    """Role -> point, from role -> PEM text. Empty if both are not set."""
    points = {r: point(texts[r], f"signing/{r}.pub.pem") for r in ROLES}
    if not any(points.values()):
        return {}
    if not all(points.values()):
        raise Refused("only one of the two public keys in signing/ is set")
    if points["main"] == points["spare"]:
        raise Refused("the main and the spare key in signing/ are the same")
    return points


def read_texts(folder) -> dict:
    try:
        return {
            r: pathlib.Path(folder, f"{r}.pub.pem").read_text(encoding="utf-8")
            for r in ROLES
        }
    except (OSError, UnicodeDecodeError) as e:
        raise Refused(f"can't read the public keys: {e}") from None


def has_keys(folder) -> bool:
    return bool(keys_of(read_texts(folder)))


def header(folder) -> str:
    keys = keys_of(read_texts(folder))
    out = '#pragma once\n// Public keys from signing/\n#include "update/signature.h"\n'
    for role, p in keys.items():
        values = ", ".join(f"0x{b:02x}" for b in p)
        out += (
            f"static constexpr uint8_t kSigningKey_{role}[update::kPublicKeySize] = "
            f"{{{values}}};\n"
        )
    names = ", ".join(f"kSigningKey_{r}" for r in keys)
    return out + f"static constexpr update::SigningKeys kSigningKeys{{{names}}};\n"


def target(ini: str) -> str:
    found = re.findall(r'^\s+-DFW_TARGET=\\"(.*)\\"$', ini, re.M)
    if len(found) != 1 or not TARGET.fullmatch(found[0]):
        raise Refused("platformio.ini must set FW_TARGET once: 1 to 15 of a-z, 0-9, -")
    return found[0]


def field(data: bytes, form: re.Pattern, what: str) -> str:
    text = data.rstrip(b"\0").decode("latin-1")
    if len(data) != 16 or not form.fullmatch(text):
        raise Refused(f"the trailer holds no valid {what}")
    return text


def split(data: bytes):
    """(image, target, version, signature in DER) of a signed file."""
    if len(data) < TRAILER or not data.endswith(MAGIC):
        raise Refused("the file has no signature")
    image, t = data[:-TRAILER], data[-TRAILER:]
    n = t[33] + 2
    der, rest = t[32 : 32 + n], t[32 + n : 112]
    if t[32] != 0x30 or not 8 <= n <= 72 or any(rest):
        raise Refused("the trailer holds no valid signature")
    return (
        image,
        field(t[:16], TARGET, "target"),
        field(t[16:32], VERSION, "version"),
        der,
    )


def message(image: bytes, names: bytes) -> bytes:
    return DOMAIN + names + hashlib.sha256(image).digest()


def signed_by(data: bytes, texts: dict) -> str | None:
    """The role of the key that signed the file, None if neither did."""
    image, _, _, der = split(data)
    with tempfile.TemporaryDirectory() as d:
        d = pathlib.Path(d)
        (d / "msg").write_bytes(message(image, data[-TRAILER:][:32]))
        (d / "sig").write_bytes(der)
        for role in ROLES:
            (d / "key").write_text(texts[role], encoding="utf-8")
            cmd = ["openssl", "dgst", "-sha256", "-verify", d / "key"]
            r = subprocess.run(
                cmd + ["-signature", d / "sig", d / "msg"], capture_output=True
            )
            if r.returncode == 0:
                return role
    return None


def numbers(version: str) -> tuple:
    if not VERSION.fullmatch(version):
        raise Refused(f"not a version X.Y.Z: {version!r}")
    return tuple(int(n) for n in version.split("."))


def git(root, *args) -> str:
    r = subprocess.run(["git", "-C", root, *args], capture_output=True, text=True)
    if r.returncode:
        raise Refused(f"git {' '.join(args)}: {r.stderr.strip()}")
    return r.stdout


def check_older(data: bytes, version: str, oldest: str, root) -> tuple:
    """Boards jump from any version to the latest. So every release that can be updated
    from must accept this signature with the keys it was built with."""
    checked, keyless, this = [], [], numbers(version)
    tags = [t for t in git(root, "tag", "-l", "v*").split() if VERSION.fullmatch(t[1:])]
    if f"v{version}" not in tags:
        raise Refused(f"no tag v{version} here: is this a checkout without tags?")
    for tag in sorted(tags, key=lambda t: numbers(t[1:])):
        if not numbers(oldest) <= numbers(tag[1:]) < this:
            continue
        # From before signed updates, or built without keys: such a board takes any firmware.
        texts = {}
        if git(root, "ls-tree", "--name-only", tag, "signing/").strip():
            texts = {r: git(root, "show", f"{tag}:signing/{r}.pub.pem") for r in ROLES}
        if not texts or not keys_of(texts):
            keyless.append(tag)
            continue
        if not signed_by(data, texts):
            raise Refused(
                f"boards with {tag} would refuse this file: they don't know the key it is "
                "signed with. Sign with a key they know, or raise installer/min-update-from "
                "(.claude/skills/release/SKILL.md, Signing keys)"
            )
        checked.append(tag)
    return checked, keyless


def check(path, version, built=None, older=None, root=ROOT) -> str:
    version = version.removeprefix("v")
    data = pathlib.Path(path).read_bytes()
    texts = read_texts(root / "signing")
    keys = keys_of(texts)
    if not keys:
        raise Refused(f"the public keys in signing/ are {NOT_SET}")
    image, for_target, for_version, _ = split(data)
    want = target((root / "platformio.ini").read_text(encoding="utf-8"))
    if for_target != want:
        raise Refused(f"signed for the target {for_target}, not {want}")
    if for_version != version:
        raise Refused(f"signed as version {for_version}, not {version}")
    role = signed_by(data, texts)
    if not role:
        raise Refused("signed with a key that is not in signing/, or changed since")
    # A board with a firmware without keys would accept anything from then on.
    for r, p in keys.items():
        if p not in image:
            raise Refused(f"the firmware was built without the {r} key")
    if built is not None and pathlib.Path(built).read_bytes() != image:
        raise Refused("the signed image is not the one that was built")
    text = f"signed with the {role} key: {for_target} {version}"
    if older is not None:
        tags, keyless = check_older(data, version, older, root)
        text += f"\nolder releases that accept this key: {', '.join(tags) or 'none'}"
        text += f"\nolder releases without keys, which check nothing: {', '.join(keyless) or 'none'}"
    return text


def main(argv) -> int:
    p = argparse.ArgumentParser(description="Signature of a release firmware.")
    sub = p.add_subparsers(dest="what", required=True)
    sub.add_parser("keys")
    sub.add_parser("target")
    c = sub.add_parser("check")
    c.add_argument("file")
    c.add_argument("version")
    c.add_argument("--built")
    c.add_argument("--older")
    a = p.parse_args(argv[1:])
    try:
        if a.what == "keys":
            if not has_keys(ROOT / "signing"):
                raise Refused(
                    f"the public keys in signing/ are {NOT_SET}: an official release needs "
                    "them (tools/make_signing_keys.sh)"
                )
            print("signing keys: main and spare are set")
        elif a.what == "target":
            print(target((ROOT / "platformio.ini").read_text(encoding="utf-8")))
        else:
            print(check(a.file, a.version, a.built, a.older))
    except (Refused, OSError) as e:
        print(f"firmware_signature: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
