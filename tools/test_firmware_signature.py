"""Signed updates end to end, with throw-away keys made here: tools/make_signing_keys.sh in a
pseudo-terminal, the shell steps of release.yml as they are, the check before a release, and
the board's own parser (lib/core/update/signature.cpp) on the result."""

import hashlib
import os
import pathlib
import pty
import re
import select
import shutil
import subprocess
import tempfile
import textwrap
import time
import unittest

import firmware_signature as fs

ROOT = pathlib.Path(__file__).resolve().parent.parent
RELEASE = (ROOT / ".github/workflows/release.yml").read_text(encoding="utf-8")
PASS = "a throw-away passphrase"
PRIVATE = (
    "PRIVATE " + "KEY-----"
)  # not in one piece: test_no_private_key_in_the_repository

BOARD = r"""
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>
#include "update/signature.h"
// Prints what the board would hand to mbedTLS; "accepted" as if the first key had signed.
struct Print final : hal::ISignatureVerifier {
  hal::Verdict verify(const uint8_t*, const uint8_t* digest, const uint8_t* sig, size_t len) override {
    for (int i = 0; i < 32; i++) printf("%02x", digest[i]);
    printf(" ");
    for (size_t i = 0; i < len; i++) printf("%02x", sig[i]);
    printf(" ");
    return hal::Verdict::kValid;
  }
};
int main(int, char** a) {
  std::ifstream in(a[1], std::ios::binary);
  std::vector<uint8_t> f((std::istreambuf_iterator<char>(in)), {});
  update::SignedFile s;
  for (size_t i = 0; i < f.size(); i += 1436) s.feed(&f[i], f.size() - i < 1436 ? f.size() - i : 1436);
  uint8_t key[update::kPublicKeySize] = {};
  Print p;
  const bool ok = s.check({key, nullptr}, p) == update::Signature::kMain;
  printf("%d %s %s\n", ok, s.target(), s.version());
}
"""

# Stand-ins for mbedTLS 3.6: each function gives the answer the test wants. The
# error numbers are those of the real headers.
MBEDTLS = {
    "asn1.h": """
#define MBEDTLS_ERR_ASN1_OUT_OF_DATA -0x0060
#define MBEDTLS_ERR_ASN1_UNEXPECTED_TAG -0x0062
#define MBEDTLS_ERR_ASN1_INVALID_LENGTH -0x0064
#define MBEDTLS_ERR_ASN1_LENGTH_MISMATCH -0x0066
#define MBEDTLS_ERR_ASN1_INVALID_DATA -0x0068
""",
    "ecp.h": """
#include <cstddef>
#include <cstdint>
#define MBEDTLS_ERR_ECP_BAD_INPUT_DATA -0x4F80
#define MBEDTLS_ERR_ECP_VERIFY_FAILED -0x4E00
#define MBEDTLS_ERR_ECP_SIG_LEN_MISMATCH -0x4C00
enum mbedtls_ecp_group_id { MBEDTLS_ECP_DP_SECP256R1 };
struct mbedtls_ecp_group {};
struct mbedtls_ecp_point {};
struct mbedtls_ecdsa_context {};
extern int answers[5];
inline void mbedtls_ecp_group_init(mbedtls_ecp_group*) {}
inline void mbedtls_ecp_group_free(mbedtls_ecp_group*) {}
inline void mbedtls_ecp_point_init(mbedtls_ecp_point*) {}
inline void mbedtls_ecp_point_free(mbedtls_ecp_point*) {}
inline void mbedtls_ecdsa_init(mbedtls_ecdsa_context*) {}
inline void mbedtls_ecdsa_free(mbedtls_ecdsa_context*) {}
inline int mbedtls_ecp_group_load(mbedtls_ecp_group*, mbedtls_ecp_group_id) { return answers[0]; }
inline int mbedtls_ecp_point_read_binary(mbedtls_ecp_group*, mbedtls_ecp_point*, const uint8_t*, size_t n) {
  return n == 65 ? answers[1] : -1;
}
inline int mbedtls_ecp_check_pubkey(mbedtls_ecp_group*, mbedtls_ecp_point*) { return answers[2]; }
inline int mbedtls_ecp_set_public_key(mbedtls_ecp_group_id, mbedtls_ecdsa_context*, mbedtls_ecp_point*) {
  return answers[3];
}
inline int mbedtls_ecdsa_read_signature(mbedtls_ecdsa_context*, const uint8_t*, size_t digest, const uint8_t*,
                                        size_t len) {
  return digest == 32 && len == 70 ? answers[4] : -1;
}
""",
    "ecdsa.h": "#include <mbedtls/ecp.h>\n",
}
VERIFIER = r"""
#include <cstdio>
#include <cstdlib>
#include <mbedtls/ecp.h>
#include "platform/signature_check.h"
int answers[5];
// Arguments: function, its answer. Prints valid, wrong or failed for each pair.
int main(int n, char** a) {
  const uint8_t some[80] = {};
  for (int i = 1; i + 1 < n; i += 2) {
    for (int& x : answers) x = 0;
    answers[atoi(a[i])] = atoi(a[i + 1]);
    const hal::Verdict v = platform::EcdsaVerifier().verify(some, some, some, 70);
    puts(v == hal::Verdict::kValid ? "valid" : v == hal::Verdict::kWrong ? "wrong" : "failed");
  }
}
"""


def step(name: str) -> str:
    """The shell lines of a step in release.yml."""
    at = RELEASE.index(f"- name: {name}\n")
    lines = RELEASE[RELEASE.index("        run:", at) :].split("\n")
    first = lines[0].split("run:", 1)[1].strip()
    if first != "|":
        return first
    body = []
    for line in lines[1:]:
        if line and not line.startswith(" " * 10):
            break
        body.append(line)
    return textwrap.dedent("\n".join(body))


def job(name: str) -> str:
    text = RELEASE[RELEASE.index(f"\n  {name}:\n") + 1 :]
    end = re.search(r"\n  \w+:\n", text)
    return text[: end.start()] if end else text


def openssl(*args, data=None) -> bytes:
    return subprocess.run(
        ["openssl", *args], input=data, capture_output=True, check=True
    ).stdout


def new_key(curve="P-256") -> bytes:
    options = [f"ec_paramgen_curve:{curve}", "ec_param_enc:named_curve"]
    return openssl(
        *["genpkey", "-algorithm", "EC"], *[x for o in options for x in ("-pkeyopt", o)]
    )


def public(private: bytes) -> str:
    return openssl("pkey", "-pubout", data=private).decode()


def in_terminal(cmd, answers, env=None):
    """Runs cmd with a terminal; types the next answer at each question. (code, output)"""
    pid, fd = pty.fork()
    if pid == 0:
        os.execvpe(cmd[0], [str(c) for c in cmd], {**os.environ, **(env or {})})
    out, seen, answers = b"", 0, list(answers)
    end = time.monotonic() + 60
    while time.monotonic() < end:
        if not select.select([fd], [], [], 1)[0]:
            continue
        try:
            got = os.read(fd, 4096)
        except OSError:
            break  # Linux: the program has ended
        if not got:
            break
        out += got
        if re.search(
            rb"(?i)(password|pass phrase|passphrase|type \"yes\")[^\r\n]*: *$",
            out[seen:],
        ):
            seen = len(out)
            time.sleep(0.05)
            os.write(fd, answers.pop(0).encode() + b"\n" if answers else b"\x03")
    os.close(fd)
    return os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]), out.decode(
        errors="replace"
    )


class Repo:
    """A small copy of the repository with its own keys, tags and releases."""

    def __init__(self, folder: pathlib.Path):
        self.root, self.keys = folder / "repo", folder / "keys"
        for name in (
            "tools/firmware_signature.py",
            "tools/make_signing_keys.sh",
            "platformio.ini",
            "installer/min-update-from",
        ):
            (self.root / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / name, self.root / name)
        self.git("init", "-q", "-b", "main")
        self.git("remote", "add", "origin", "git@github-x:someone/their-blocker.git")
        self.commit("v0.10.0")  # from before signed updates
        (self.root / "signing").mkdir()
        for role in fs.ROLES:
            self.pub(role).write_text(f"{fs.NOT_SET}\nmore text\n")

    def git(self, *args):
        config = ["user.name=T", "user.email=t@example.org", "commit.gpgsign=false"]
        config += ["tag.gpgsign=false", "core.hooksPath=/dev/null"]
        subprocess.run(
            ["git", *[x for c in config for x in ("-c", c)], *args],
            cwd=self.root,
            check=True,
            capture_output=True,
        )

    def commit(self, tag):
        self.git("add", "-A", ".")
        self.git("commit", "-q", "--allow-empty", "-m", tag)
        self.git("tag", tag)

    def pub(self, role):
        return self.root / "signing" / f"{role}.pub.pem"

    def set_keys(self, main: bytes, spare: bytes):
        self.pub("main").write_text(public(main))
        self.pub("spare").write_text(public(spare))

    def run(self, name, version, folder, secret=b"", target="esp32s3"):
        env = {k: v for k, v in os.environ.items() if k not in ("BASH_ENV", "TARGET")}
        env.update(GITHUB_REF_NAME=f"v{version}", TMPDIR=str(folder), TARGET=target)
        env["FIRMWARE_SIGNING_KEY"] = secret.decode()
        env["GITHUB_OUTPUT"] = str(folder / "output")
        for tool in ("tools", "installer"):
            if not (folder / tool).exists():
                (folder / tool).symlink_to(self.root / tool)
        return subprocess.run(
            ["bash", "-e", "-c", step(name)],
            cwd=folder,
            env=env,
            capture_output=True,
            text=True,
            start_new_session=True,  # no terminal, as on the runner
        )

    def image(self) -> bytes:
        keys = b"".join(fs.keys_of(fs.read_texts(self.root / "signing")).values())
        return b"\xe9" + bytes(range(256)) * 20 + keys + b"\xff" * 14

    def release(self, version, secret, image=None, target="esp32s3"):
        """Signs and checks as release.yml does. (failed step or "", output, folder)"""
        folder = pathlib.Path(tempfile.mkdtemp(dir=self.root.parent))
        for d in ("dist", "unsigned"):
            (folder / d).mkdir()
        name = f"firmware-esp32s3-v{version}.bin"
        (folder / "unsigned" / name).write_bytes(image or self.image())
        self.commit(f"v{version}")
        out = ""
        for part in (
            "The public keys in signing/ must be set",
            "Sign the firmware",
            "Check the signature before anything is published",
        ):
            r = self.run(part, version, folder, secret, target)
            out += r.stdout + r.stderr
            if r.returncode:
                assert not list((folder / "dist").iterdir())
                return part.split()[0], out, folder
        return "", out, folder / "dist" / name


class SignatureTest(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.dir = pathlib.Path(d.name)
        self.repo = Repo(self.dir)

    # ---- the release ----
    def test_a_signed_release_and_what_the_board_reads(self):
        main, spare = new_key(), new_key()
        self.repo.set_keys(main, spare)
        image = self.repo.image()
        failed, out, file = self.repo.release("1.0.0", main)
        self.assertEqual(failed, "", out)
        self.assertIn("signed with the main key: esp32s3 1.0.0", out)
        self.assertIn("check nothing: v0.10.0", out)
        data = file.read_bytes()
        self.assertEqual(data[:-128], image)
        self.assertEqual(
            data[-128:-96], b"esp32s3".ljust(16, b"\0") + b"1.0.0".ljust(16, b"\0")
        )
        self.assertEqual(data[-16:], fs.MAGIC)
        # The C++ code of the firmware finds the same digest and signature, and openssl agrees.
        src, prog = self.dir / "board.cpp", self.dir / "board"
        src.write_text(BOARD)
        core = ROOT / "lib/core"
        subprocess.run(
            ["c++", "-std=gnu++17", f"-I{core}", src, core / "update/signature.cpp"]
            + [core / "util/sha256.cpp", "-o", prog],
            check=True,
        )
        said = subprocess.check_output([prog, file], text=True).split()
        self.assertEqual(said[2:], ["1", "esp32s3", "1.0.0"])
        (self.dir / "digest").write_bytes(bytes.fromhex(said[0]))
        (self.dir / "sig").write_bytes(bytes.fromhex(said[1]))
        openssl(
            *["pkeyutl", "-verify", "-pubin", "-inkey", self.repo.pub("main")],
            *["-in", self.dir / "digest", "-sigfile", self.dir / "sig"],
        )

    def test_the_key_appears_nowhere(self):
        main = new_key()
        self.repo.set_keys(main, new_key())
        failed, out, file = self.repo.release("1.0.0", main)
        self.assertEqual(failed, "", out)
        middle = main.split(b"\n")[1]
        self.assertNotIn(middle.decode(), out)
        for f in file.parent.parent.rglob("*"):
            if f.is_file() and not f.is_symlink():
                self.assertNotIn(middle, f.read_bytes(), f)

    def test_without_a_usable_key_the_release_stops(self):
        main = new_key()
        self.repo.set_keys(main, new_key())
        locked = openssl(
            "pkcs8", "-topk8", "-v2", "aes-256-cbc", "-passout", "pass:abcd", data=main
        )
        rsa = openssl(
            "genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048"
        )
        for i, (key, text) in enumerate(
            (
                (b"", "has no secret FIRMWARE_SIGNING_KEY"),
                (b"not a key", "not a private key without a passphrase"),
                (locked, "not a private key without a passphrase"),
                (public(main).encode(), "not a private key without a passphrase"),
                (new_key("P-384"), "not a P-256 key"),
                (rsa, "not a P-256 key"),
            )
        ):
            failed, out, _ = self.repo.release(f"1.0.{i}", key)
            self.assertEqual(failed, "Sign", out)
            self.assertIn("::error::", out)
            self.assertIn(text, out)
            self.assertIn("Nothing was published.", out)

    def test_a_build_without_keys_is_never_released(self):
        failed, out, _ = self.repo.release("1.0.0", new_key(), image=b"\xe9" * 999)
        self.assertEqual(failed, "The", out)
        self.assertIn("NOT SET", out)
        # Also if the keys are in the repository but not in the firmware.
        main = new_key()
        self.repo.set_keys(main, new_key())
        failed, out, _ = self.repo.release("1.0.1", main, image=b"\xe9" * 999)
        self.assertEqual(failed, "Check", out)
        self.assertIn("built without the main key", out)

    def test_a_wrong_target_or_key_is_never_released(self):
        main, spare = new_key(), new_key()
        self.repo.set_keys(main, spare)
        failed, out, _ = self.repo.release("1.0.0", main, target="esp32s3-stick")
        self.assertEqual(failed, "Check", out)
        self.assertIn("target esp32s3-stick, not esp32s3", out)
        for i, target in enumerate(("", "ESP32", "a" * 16, "a b", "a\nb")):
            failed, out, _ = self.repo.release(f"1.1.{i}", main, target=target)
            self.assertEqual(failed, "Sign", (target, out))
        failed, out, _ = self.repo.release("1.2.0", new_key())
        self.assertEqual(failed, "Check", out)
        self.assertIn("a key that is not in signing/", out)
        failed, out, _ = self.repo.release("1.3.0", spare)
        self.assertEqual(failed, "", out)
        self.assertIn("signed with the spare key", out)

    def test_boards_in_use_must_know_the_key(self):
        k = [new_key() for _ in range(5)]
        self.repo.set_keys(k[0], k[1])
        self.assertEqual(self.repo.release("1.0.0", k[0])[0], "")
        # Two new keys at once: every board would refuse this and all that follow.
        self.repo.set_keys(k[3], k[4])
        failed, out, _ = self.repo.release("1.0.1", k[3])
        self.assertEqual(failed, "Check", out)
        self.assertIn("boards with v1.0.0 would refuse this file", out)
        self.repo.git("tag", "-d", "v1.0.1")
        # main lost: the spare takes over.
        self.repo.set_keys(k[1], k[2])
        failed, out, _ = self.repo.release("1.1.0", k[1])
        self.assertEqual(failed, "", out)
        self.assertIn("accept this key: v1.0.0", out)
        # That one lost too: 1.0.0 never heard of the third key.
        self.repo.set_keys(k[2], k[3])
        failed, out, _ = self.repo.release("1.2.0", k[2])
        self.assertEqual(failed, "Check", out)
        self.assertIn("boards with v1.0.0 would refuse", out)
        (self.repo.root / "installer/min-update-from").write_text("1.1.0\n")
        failed, out, _ = self.repo.release("1.2.1", k[2])
        self.assertEqual(failed, "", out)
        self.assertIn("accept this key: v1.1.0", out)
        self.assertNotIn("v1.0.0", out)

    def test_the_check_notices_changes(self):
        main = new_key()
        self.repo.set_keys(main, new_key())
        _, _, file = self.repo.release("1.0.0", main)
        good = file.read_bytes()

        def says(data, version="1.0.0", **more):
            file.write_bytes(data)
            with self.assertRaises(fs.Refused) as e:
                fs.check(file, version, root=self.repo.root, **more)
            return str(e.exception)

        self.assertIn("no signature", says(good[:-128]))
        self.assertIn("no signature", says(good[:-1]))
        self.assertIn("no signature", says(good[-100:]))
        self.assertIn("changed since", says(b"\xe9\x01" + good[2:]))
        self.assertIn("version 1.0.0, not 1.0.1", says(good, "1.0.1"))
        other = good[:-112] + b"9.0.0".ljust(16, b"\0") + good[-96:]
        self.assertIn("changed since", says(other, "9.0.0"))
        self.assertIn("valid version", says(good[:-97] + b"x" + good[-96:]))
        self.assertIn("valid signature", says(good[:-17] + b"x" + good[-16:]))
        built = self.dir / "built"
        built.write_bytes(b"\xe9")
        self.assertIn("not the one that was built", says(good, built=built))
        self.repo.git("tag", "-d", "v1.0.0")
        self.assertIn("without tags", says(good, older="0.0.0"))

    # ---- the keys in signing/ ----
    def test_only_two_different_keys_or_none(self):
        a, b = public(new_key()), public(new_key())
        head = fs.header(self.repo.root / "signing")
        self.assertIn("kSigningKeys{}", head)
        point = openssl("pkey", "-pubin", "-outform", "DER", data=a.encode())[26:]
        self.assertEqual(fs.point(a, "x"), point)
        self.assertEqual(
            fs.point(a.replace("\n", "\r\n"), "x"), point
        )  # git on Windows
        self.assertEqual(list(fs.keys_of({"main": a, "spare": b})), ["main", "spare"])
        unset = fs.NOT_SET + "\n"
        p384 = public(new_key("P-384"))
        for main, spare in (
            (a, a),
            (a, unset),
            (unset, b),
            (a, ""),
            ("", ""),
            (a, p384),
            (a, b[:-40]),
            (a, b.replace("\n", "", 1)),
            (a, "x" + b),
            (" NOT SET\n", unset),
        ):
            with self.subTest(main=main[:20], spare=spare[:20]):
                self.assertRaises(
                    fs.Refused, fs.keys_of, {"main": main, "spare": spare}
                )
        self.repo.pub("main").unlink()
        self.assertRaises(fs.Refused, fs.header, self.repo.root / "signing")

    def test_one_changed_character_in_a_key_is_noticed(self):
        good = public(new_key())
        base64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
        want = fs.point(good, "x")
        refused = 0
        start = good.index("\n") + 1
        for i in range(start, good.index("\n-----END")):
            if good[i] not in base64:
                continue
            other = base64[(base64.index(good[i]) + 1) % 64]
            try:
                # The last character has bits that mean nothing: still the same key.
                self.assertEqual(fs.point(good[:i] + other + good[i + 1 :], "x"), want)
            except fs.Refused:
                refused += 1
        self.assertGreaterEqual(refused, 121)  # of 122 characters
        # Coordinates have one form only.
        head = b"\x04" + bytes(32)
        y = pow(fs.B, (fs.P + 1) // 4, fs.P)  # the point with x = 0
        for x, ok in ((0, True), (fs.P, False)):
            der = fs.SPKI + head[:1] + x.to_bytes(32, "big") + y.to_bytes(32, "big")
            pem = openssl("base64", data=der).decode()
            pem = f"-----BEGIN PUBLIC KEY-----\n{pem}-----END PUBLIC KEY-----\n"
            if ok:
                self.assertEqual(fs.point(pem, "x"), der[26:])
            else:
                self.assertRaises(fs.Refused, fs.point, pem, "x")

    def test_the_target_has_one_place(self):
        ini = (ROOT / "platformio.ini").read_text(encoding="utf-8")
        self.assertEqual(fs.target(ini), "esp32s3")
        self.assertRaises(fs.Refused, fs.target, ini.replace("-DFW_TARGET", "-DX"))
        self.assertRaises(fs.Refused, fs.target, ini.replace('\\"esp32s3', '\\"ESP'))
        code = subprocess.run(
            ["git", "grep", "-l", "^#define FW_TARGET"], cwd=ROOT, capture_output=True
        )
        self.assertEqual(code.stdout.decode(), "")

    def test_the_build_embeds_the_keys(self):
        ini = (ROOT / "platformio.ini").read_text(encoding="utf-8")
        self.assertIn("pre:tools/embed_signing_keys.py", ini)
        self.repo.set_keys(new_key(), new_key())
        head = fs.header(self.repo.root / "signing")
        self.assertIn("kSigningKeys{kSigningKey_main, kSigningKey_spare};", head)

    # ---- the owner's script ----
    def keys_script(self, *args, answers=()):
        script = self.repo.root / "tools/make_signing_keys.sh"
        return in_terminal(["bash", script, *args], answers)

    def test_the_first_keys_and_two_rotations(self):
        code, out = self.keys_script(self.repo.keys, answers=[PASS] * 6)
        self.assertEqual(code, 0, out)
        files = sorted(self.repo.keys.iterdir())
        self.assertEqual(len(files), 2)
        self.assertEqual(self.repo.keys.stat().st_mode & 0o777, 0o700)
        for f in files:
            self.assertEqual(f.stat().st_mode & 0o777, 0o600)
            self.assertIn("ENCRYPTED " + PRIVATE, f.read_text())
        self.assertNotIn(PASS, out)
        self.assertNotIn(PRIVATE, out)
        self.assertEqual(self.repo.pub("main").stat().st_mode & 0o777, 0o644)
        self.assertIn(
            "gh secret set FIRMWARE_SIGNING_KEY --env release-signing"
            " --repo someone/their-blocker ||",
            out,
        )

        def secret(text):
            file = re.search(r"openssl pkey -in (.*?)\) &&", text).group(1)
            # Not "pkey -passin": OpenSSL 4.1.1 asks the terminal all the same.
            return openssl("pkcs8", "-in", file, "-passin", f"pass:{PASS}")

        first = secret(out)
        self.assertEqual(public(first), self.repo.pub("main").read_text())
        failed, log, _ = self.repo.release("1.0.0", first)
        self.assertEqual(failed, "", log)

        spare = self.repo.pub("spare").read_text()
        # Never by accident: the boards in use know these keys.
        code, out = self.keys_script(self.repo.keys)
        self.assertEqual(code, 1, out)
        self.assertIn("signing/ has keys already", out)
        code, out = self.keys_script("--rotate", self.repo.keys, answers=[PASS] * 4)
        self.assertEqual(code, 0, out)
        self.assertEqual(self.repo.pub("main").read_text(), spare)
        failed, log, _ = self.repo.release("1.1.0", secret(out))
        self.assertEqual(failed, "", log)
        self.assertIn("accept this key: v1.0.0", log)

        main, spare = (self.repo.pub(r).read_text() for r in fs.ROLES)
        code, out = self.keys_script("--new-spare", self.repo.keys, answers=[PASS] * 3)
        self.assertEqual(code, 0, out)
        self.assertEqual(self.repo.pub("main").read_text(), main)
        self.assertNotEqual(self.repo.pub("spare").read_text(), spare)
        self.assertNotIn("gh secret set", out)

    def test_nothing_changes_if_the_script_stops(self):
        before = [self.repo.pub(r).read_text() for r in fs.ROLES]
        for answers in (
            [PASS, "typed differently"],
            [PASS, PASS, "wrong at the check"],
            [PASS] * 3 + [PASS, "typed differently"],
        ):
            code, out = self.keys_script(self.repo.keys, answers=answers)
            self.assertNotEqual(code, 0, out)
            self.assertEqual([self.repo.pub(r).read_text() for r in fs.ROLES], before)
        code, out = self.keys_script(self.repo.root / "keys")
        self.assertEqual(code, 1)
        self.assertIn("inside a git repository", out)
        code, out = self.keys_script("--rotate", self.repo.keys)
        self.assertIn("has no keys yet", out)
        # The spare's private key is needed to make it the main one.
        self.repo.set_keys(new_key(), new_key())
        before = [self.repo.pub(r).read_text() for r in fs.ROLES]
        code, out = self.keys_script("--rotate", self.repo.keys)
        self.assertEqual(code, 1)
        self.assertIn("The private key of the spare is needed", out)
        self.assertEqual([self.repo.pub(r).read_text() for r in fs.ROLES], before)
        code, out = self.keys_script("--none")
        self.assertEqual(code, 0, out)
        self.assertFalse(fs.has_keys(self.repo.root / "signing"))

    def test_an_empty_passphrase_is_refused(self):
        before = [self.repo.pub(r).read_text() for r in fs.ROLES]
        for answers in (["", ""], [PASS] * 3 + ["", ""]):
            code, out = self.keys_script(self.repo.keys, answers=answers)
            self.assertEqual(code, 1, out)
            self.assertIn("at least 5 random words", out)
            self.assertIn("signing/ is unchanged", out)
            self.assertEqual([self.repo.pub(r).read_text() for r in fs.ROLES], before)
            # The first key of the second round is complete, and named as of no use.
            left = list(self.repo.keys.iterdir())
            self.assertEqual(len(left), len(answers) // 4)
            for f in left:
                self.assertIn(str(f), out)

    def test_the_printed_command_sets_a_secret_only_with_the_right_passphrase(self):
        folder = self.repo.keys.parent / "the owner's keys"
        code, out = self.keys_script(folder, answers=[PASS] * 6)
        self.assertEqual(code, 0, out)
        cmd = re.search(r"^ *(k=.*unset k)\s*$", out, flags=re.M).group(1)
        fake = self.repo.keys.parent / "bin"
        fake.mkdir()
        stored = fake / "stored"
        (fake / "gh").write_text(f'#!/bin/sh\ncat > "{stored}"\n')
        (fake / "gh").chmod(0o755)
        env = {"PATH": f"{fake}:{os.environ['PATH']}"}
        for shell in (["bash", "--norc"], ["zsh", "-f"]):
            if not shutil.which(shell[0]):
                continue
            _, out = in_terminal([*shell, "-c", cmd], ["mistyped"], env)
            self.assertIn("The secret was NOT set.", out)
            self.assertFalse(stored.exists(), out)
            _, out = in_terminal([*shell, "-c", cmd], [PASS], env)
            self.assertNotIn("NOT set", out)
            self.assertEqual(
                public(stored.read_bytes()), self.repo.pub("main").read_text()
            )
            stored.unlink()

    def test_rotating_twice_without_a_release_needs_a_yes(self):
        code, out = self.keys_script(self.repo.keys, answers=[PASS] * 6)
        self.assertEqual(code, 0, out)
        self.repo.commit("v1.0.0")
        code, out = self.keys_script("--rotate", self.repo.keys, answers=[PASS] * 4)
        self.assertEqual(code, 0, out)
        self.assertNotIn('Type "yes"', out)
        before = [self.repo.pub(r).read_text() for r in fs.ROLES]
        for answer in ("", "y"):
            code, out = self.keys_script("--rotate", self.repo.keys, answers=[answer])
            self.assertEqual(code, 1, out)
            self.assertIn("not in the last release, v1.0.0", out)
            self.assertEqual([self.repo.pub(r).read_text() for r in fs.ROLES], before)
        code, out = self.keys_script(
            "--rotate", self.repo.keys, answers=["yes"] + [PASS] * 4
        )
        self.assertEqual(code, 0, out)
        self.assertEqual(self.repo.pub("main").read_text(), before[1])
        # Without tags nobody can tell.
        self.repo.git("tag", "-d", "v0.10.0", "v1.0.0")
        code, out = self.keys_script("--rotate", self.repo.keys, answers=["no"])
        self.assertEqual(code, 1, out)
        self.assertIn("git fetch --tags", out)

    def test_ctrl_c_at_any_question_says_what_is_left(self):
        before = [self.repo.pub(r).read_text() for r in fs.ROLES]
        for typed in range(6):  # then Ctrl-C
            code, out = self.keys_script(self.repo.keys, answers=[PASS] * typed)
            self.assertNotEqual(code, 0, out)
            self.assertIn("signing/ is unchanged", out, typed)
            self.assertEqual(out.count("signing/ is unchanged"), 1)
            self.assertEqual([self.repo.pub(r).read_text() for r in fs.ROLES], before)
            for f in self.repo.keys.iterdir():
                self.assertIn(f"can be deleted: {f.resolve()}", out, typed)
                f.unlink()

    def test_stopped_between_the_two_public_keys(self):
        (self.repo.root / "signing/.spare.tmp").mkdir()  # the second write fails
        code, out = self.keys_script(self.repo.keys, answers=[PASS] * 6)
        self.assertNotEqual(code, 0, out)
        self.assertIn("Undo it with: git checkout signing", out)
        for f in self.repo.keys.iterdir():
            self.assertIn(str(f), out)

    def test_a_folder_in_a_repository_is_not_even_created(self):
        for folder in (self.repo.root / "a/b", self.repo.root / ".git/keys"):
            code, out = self.keys_script(folder)
            self.assertEqual(code, 1, out)
            self.assertIn("inside a git repository", out)
            self.assertFalse(
                folder.exists() or folder.parent.name == "a" and folder.parent.exists()
            )

    def test_the_script_uploads_nothing(self):
        text = (ROOT / "tools/make_signing_keys.sh").read_text(encoding="utf-8")
        code = re.sub(r"cat <<EOF.*?\nEOF\n", "", text, flags=re.S)
        code = re.sub(r"^\s*#.*$", "", code, flags=re.M)
        self.assertNotRegex(code, r"\bgh |\bcurl\b|git push|git add|git commit")


class WorkflowTest(unittest.TestCase):
    """What the shell steps can't show: which job may do what, and in which order."""

    def test_the_job_with_the_key_runs_nothing_else(self):
        sign = job("sign")
        self.assertIn("\n    permissions: {}", sign)
        self.assertIn("\n    environment:\n      name: release-signing\n", sign)
        uses = re.findall(r"uses: (\S+?)@[0-9a-f]{40} #", sign)
        self.assertEqual(uses, ["actions/download-artifact", "actions/upload-artifact"])
        self.assertEqual(sign.count("uses:"), 2)
        self.assertEqual(sign.count("run:"), 1)
        for word in ("python", "tools/", "curl", "set -x", "chmod"):
            self.assertNotIn(word, step("Sign the firmware"))
        self.assertNotIn("${{", step("Sign the firmware"))

    def test_the_secret_is_named_in_that_step_only(self):
        files = sorted((ROOT / ".github").rglob("*.yml"))
        found = [
            f.name for f in files if "${{ secrets." in f.read_text(encoding="utf-8")
        ]
        self.assertEqual(found, ["release.yml"])
        self.assertEqual(RELEASE.count("${{ secrets."), 1)
        self.assertIn("secrets.FIRMWARE_SIGNING_KEY", job("sign"))
        self.assertRegex(RELEASE, r'on:\n  push:\n    tags: \["v\*"\]\n\n')

    def test_nothing_is_published_before_the_check(self):
        release = job("release")
        self.assertIn("needs: [firmware, sign]", release)
        check = release.index("Check the signature before anything is published")
        for later in (
            "sha256sum",
            "attest-build-provenance",
            "gh release",
            "name: released",
        ):
            self.assertLess(check, release.index(later), later)
        self.assertNotIn("|| true", release)
        self.assertIn("needs: release\n", job("installer"))
        self.assertIn("name: released", job("installer"))
        self.assertNotIn("name: dist", job("installer"))
        # The unsigned file is in no artifact that anything is published from.
        self.assertIn('"unsigned/firmware-esp32s3-${v}.bin"', job("firmware"))
        self.assertNotIn("dist/firmware-esp32s3-${v}.bin", job("firmware"))

    def test_every_deploy_checks_the_signature(self):
        site = (ROOT / "tools/build_site.sh").read_text(encoding="utf-8")
        check = site.index('tools/firmware_signature.py" check')
        self.assertLess(check, site.index("curl "))
        self.assertLess(check, site.index('"$site/firmware-esp32s3.bin"'))
        self.assertEqual(re.findall(r"^\s*(v\S*)\)", site, re.M), ["v0.*"])
        pages = (ROOT / ".github/workflows/pages.yml").read_text(encoding="utf-8")
        self.assertLess(
            pages.index("-- signing tools/firmware_signature.py platformio.ini"),
            pages.index('tools/build_site.sh "$TAG"'),
        )

    def test_no_private_key_in_the_repository(self):
        r = subprocess.run(
            ["git", "grep", "-lE", "BEGIN [A-Z ]*" + PRIVATE],
            cwd=ROOT,
            capture_output=True,
        )
        self.assertEqual(r.stdout.decode(), "")
        names = subprocess.check_output(["git", "ls-files"], cwd=ROOT, text=True)
        self.assertNotIn(".key.pem", names)


class BoardTest(unittest.TestCase):
    """src/web/dashboard.cpp and src/platform/signature_check.cpp."""

    def test_the_verifier_accepts_only_without_any_error(self):
        with tempfile.TemporaryDirectory() as d:
            d = pathlib.Path(d)
            (d / "mbedtls").mkdir()
            for name, text in MBEDTLS.items():
                (d / "mbedtls" / name).write_text("#pragma once\n" + text)
            (d / "signing_keys.h").write_text(
                "static constexpr update::SigningKeys kSigningKeys{};\n"
            )
            (d / "main.cpp").write_text(VERIFIER)
            subprocess.run(
                ["c++", "-std=gnu++17", f"-I{d}", f"-I{ROOT}/src", f"-I{ROOT}/lib/core"]
                + [d / "main.cpp", ROOT / "src/platform/signature_check.cpp"]
                + ["-o", d / "verifier"],
                check=True,
            )
            memory, bad = -0x10, -0x4F80
            cases = [(4, 0, "valid"), (4, -0x4E00, "wrong"), (4, -0x4C00, "wrong")]
            cases += [(4, bad - e, "wrong") for e in (0x60, 0x62, 0x64, 0x66, 0x68)]
            # Nothing the signature can be blamed for: memory, a bug, whatever comes later.
            for err in (memory, bad, bad - 0x6A, bad + memory, -0x4D80, -0x6E, -1, 1):
                cases += [(function, err, "failed") for function in range(5)]
            cases += [(function, -0x4E00, "failed") for function in range(4)]
            args = [str(x) for case in cases for x in case[:2]]
            out = subprocess.check_output([d / "verifier", *args], text=True).split()
            self.assertEqual(len(out), len(cases))
            for case, said in zip(cases, out):
                self.assertEqual(said, case[2], case)

    def test_the_check_comes_before_the_image_is_activated(self):
        src = (ROOT / "src/web/dashboard.cpp").read_text(encoding="utf-8")

        def body(name):
            text = src[src.index(f"void Dashboard::{name}() {{") :]
            return text[: text.index("\n}\n")]

        done = body("handleFirmwareUploadDone")
        self.assertRegex(
            done,
            r"checkSignature\(\);\s+if \(firmware_\.ready\(\) && !Update\.end\(true\)\)",
        )
        check = body("checkSignature")
        self.assertRegex(
            check,
            r"if \(problem\) \{\s+Update\.abort\(\);\s+firmware_\.refuse\("
            r"found == update::Signature::kFailed \? 507 : 400, problem\);",
        )
        # These lines as they are: with others nothing would be checked, and no other test sees it.
        self.assertIn("platform::EcdsaVerifier verifier;", check)
        self.assertIn(
            "const update::Signature found = firmware_.file.check(keys, verifier);",
            check,
        )
        self.assertRegex(
            check,
            r"const char\* problem =\s+update::signatureProblem\(found, firmware_\.file, "
            r"FW_TARGET, ctx_\.version, firmware_\.allow\);\s+if \(problem\)",
        )
        # Only a build without keys skips it.
        self.assertEqual(check.count("return;"), 1)
        self.assertRegex(check, r"if \(!keys\.any\(\)\) \{[^}]*return;\s+\}")
        up = body("handleFirmwareUpload")
        # Hashed is what was written, all of it.
        self.assertLess(up.index("Update.write("), up.index("firmware_.file.feed("))
        self.assertEqual(up.count("firmware_.file.feed(u.buf, u.currentSize);"), 1)
        self.assertEqual(src.count("parseAllow("), 1)
        self.assertEqual(src.count("firmware_.allow"), 2)  # set once, used once
        self.assertIn(
            'firmware_.allow = update::parseAllow(ctx_.server->arg("allow").c_str());',
            up,
        )


if __name__ == "__main__":
    unittest.main()
