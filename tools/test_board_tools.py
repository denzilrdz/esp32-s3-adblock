"""Tests for the board test tools that need no board: python3 -m unittest discover -s tools"""

import contextlib
import io
import json
import pathlib
import re
import socket
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, HTTPServer

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import board_update  # noqa: E402
import dns_latency  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent
IMAGE = b"\xe9" + bytes(31) + b"\x32\x54\xcd\xab" + b"...def5678\0..."  # another build
# With a trailer as release.yml writes it; only the board can tell whether it is genuine.
SIGNED = (
    IMAGE
    + b"esp32s3".ljust(16, b"\0")
    + b"1.0.0".ljust(16, b"\0")
    + (b"\x30\x44" + b"\x01" * 68).ljust(80, b"\0")
    + b"S3ADBLOCK-SIG-1\n"
)


def health(boot, pending=False):
    return dict(
        bootCount=boot, otaPending=pending, version="1.0.0", build="abc1234"
    ) | dict(
        uptimeS=5, issues=[], restartCause="software", crashCount=0, otaRolledBack=False
    )


class FakeBoard(HTTPServer):
    """Answers /api/health with one state after the other (the last one for good):
    a dict, None (nothing) or (HTTP status, text)."""

    def __init__(self, states, upload_code=200):
        super().__init__(("127.0.0.1", 0), Handler)
        self.states, self.upload_code, self.uploads = states, upload_code, []
        threading.Thread(target=self.serve_forever, daemon=True).start()


class Handler(BaseHTTPRequestHandler):
    def answer(self, code, body):
        self.send_response(code)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        s = self.server.states
        state = s.pop(0) if len(s) > 1 else s[0]
        code, text = state if isinstance(state, tuple) else (200, state)
        text = json.dumps(text) if isinstance(text, dict) else text or ""
        self.answer(code, text.encode())

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.uploads.append((self.path, self.headers["X-Requested-With"], body))
        self.answer(self.server.upload_code, b"firmware accepted")

    def log_message(self, *args):
        pass


class BoardUpdate(unittest.TestCase):
    def run_with(self, states, limit_s=5, image=IMAGE, options=("--unsigned",), **kw):
        board = FakeBoard(states, **kw)
        self.addCleanup(board.server_close)
        self.addCleanup(board.shutdown)
        with tempfile.TemporaryDirectory() as d:
            netrc, path = pathlib.Path(d, "netrc"), pathlib.Path(d, "fw.bin")
            netrc.write_text("machine 127.0.0.1 login admin password not-a-real-one\n")
            path.write_bytes(image)
            out = io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
                rc = board_update.main(
                    [
                        "",
                        f"127.0.0.1:{board.server_port}",
                        str(netrc),
                        str(path),
                        *options,
                    ],
                    limit_s=limit_s,
                    pause_s=0,
                )
        self.assertNotIn("not-a-real-one", out.getvalue())
        return rc, out.getvalue(), board.uploads

    def test_kept(self):
        old, trial, kept = health(7), health(8, True), health(8)
        rc, out, uploads = self.run_with([old, old, None, trial, trial, kept])
        self.assertEqual(rc, 0, out)
        path, header, body = uploads[0]
        self.assertEqual((path, header), ("/api/firmware?allow=unsigned", "adblock"))
        self.assertIn(IMAGE, body)

    def test_a_release_is_checked_by_the_board(self):
        for options, query in (([], ""), (["--older"], "?allow=older")):
            states = [health(7), health(8, True), health(8)]
            rc, out, uploads = self.run_with(states, image=SIGNED, options=options)
            self.assertEqual(rc, 0, out)
            self.assertEqual(uploads[0][0], "/api/firmware" + query)
            self.assertNotIn("isn't checked", out)
        # Nor does the option make it skip the check.
        rc, out, uploads = self.run_with([health(7)], image=SIGNED)
        self.assertEqual((rc, uploads), (1, []))
        self.assertIn("leave out --unsigned", out)

    def test_a_missing_signature_is_no_reason_to_skip_the_check(self):
        cut = [SIGNED[:-n] for n in (1, 16, 17, 128, 129)]
        for image in (IMAGE, *cut, SIGNED + b"x", SIGNED[:-128] + SIGNED[-127:]):
            for options in ([], ["--older"], ["--other-key"]):
                rc, out, uploads = self.run_with(
                    [health(7)], image=image, options=options
                )
                self.assertEqual((rc, uploads), (1, []))
                self.assertIn("not sent: ", out)
                self.assertIn("you built yourself", out)
                self.assertIn("--unsigned", out)
            states = [health(7), health(8, True), health(8)]
            rc, out, uploads = self.run_with(states, image=image)
            self.assertEqual(rc, 0, out)
            self.assertEqual(uploads[0][0], "/api/firmware?allow=unsigned")
            self.assertIn("the signature isn't checked", out)

    def test_a_release_with_a_key_the_board_does_not_know(self):
        states = [health(7), health(8, True), health(8)]
        rc, out, uploads = self.run_with(states, image=SIGNED, options=["--other-key"])
        self.assertEqual(rc, 0, out)
        self.assertEqual(uploads[0][0], "/api/firmware?allow=unsigned")
        self.assertIn("the signature isn't checked (--other-key)", out)
        # The board wouldn't check the target any more.
        other = SIGNED.replace(
            b"esp32s3".ljust(16, b"\0"), b"esp32s3-stick".ljust(16, b"\0")
        )
        rc, out, uploads = self.run_with(
            [health(7)], image=other, options=["--other-key"]
        )
        self.assertEqual((rc, uploads), (1, []))
        self.assertIn("this file is for esp32s3-stick, not for esp32s3", out)

    def test_other_options_are_refused(self):
        for options in (
            ["--unsigned", "--older"],
            ["--other-key", "--unsigned"],
            ["--force"],
            ["--unsigned"] * 2,
        ):
            rc, _, uploads = self.run_with([health(7)], options=options)
            self.assertEqual((rc, uploads), (2, []))

    def test_kept_without_an_answer_during_the_trial(self):
        rc, out, _ = self.run_with([health(7), health(8) | {"build": "def5678"}])
        self.assertEqual(rc, 0, out)

    def test_rolled_back(self):
        # The old image isn't on trial; also when the new one never got as far as answering.
        for states in ([health(8, True), health(9)], [health(9)]):
            rc, out, _ = self.run_with([health(7), *states])
            self.assertEqual(rc, 1)
            self.assertIn("NOT kept", out)

    def test_undecided(self):
        rc, out, _ = self.run_with([health(7), health(8, True)], limit_s=0.3)
        self.assertEqual(rc, 1)
        self.assertIn("undecided", out)

    def test_the_same_build_again(self):
        # Seen on trial: clear. Not seen: old and new image can't be told apart.
        same = IMAGE.replace(b"def5678", b"abc1234")
        rc, out, _ = self.run_with([health(7), health(8, True), health(8)], image=same)
        self.assertEqual(rc, 0, out)
        rc, out, _ = self.run_with([health(7), health(8)], image=same)
        self.assertEqual(rc, 1)
        self.assertIn("can't tell", out)
        self.assertNotIn("NOT kept", out)
        back = health(9) | {"otaRolledBack": True}
        rc, out, _ = self.run_with([health(7), back], image=same)
        self.assertIn("NOT kept", out)

    def test_waits_longer_than_the_board_does(self):
        text = (ROOT / "lib/core/diag/ota_health.h").read_text(encoding="utf-8")
        minutes = [int(m) for m in re.findall(r"kOta\w+Ms = (\d+) \* 60000", text)]
        self.assertEqual(len(minutes), 2, minutes)
        self.assertGreaterEqual(board_update.LIMIT_S, (max(minutes) + 1) * 60)

    def test_only_an_app_image_is_sent(self):
        factory = b"\xe9" + bytes(200)  # starts with the bootloader
        for image in (factory, b"<html>", b""):
            rc, out, uploads = self.run_with([health(7)], image=image)
            self.assertEqual((rc, uploads), (1, []))
            self.assertIn("not an app image", out)

    def test_answers_that_do_not_help_are_shown(self):
        old = {k: v for k, v in health(7).items() if k != "bootCount"}
        cases = (((403, "wrong host"), "HTTP 403: wrong host"), (old, "bootCount"))
        for state, text in cases:
            rc, out, uploads = self.run_with([state])
            self.assertEqual((rc, uploads), (1, []))
            self.assertIn(text, out)
        rc, out, _ = self.run_with([health(7), (500, "no memory")], limit_s=0.3)
        self.assertEqual(rc, 1)
        self.assertIn("HTTP 500: no memory", out)

    def test_refused_upload_and_a_running_trial(self):
        rc, out, _ = self.run_with([health(7)], upload_code=401)
        self.assertEqual(rc, 1)
        self.assertIn("HTTP 401", out)
        rc, _, uploads = self.run_with([health(7, True)])
        self.assertEqual((rc, uploads), (1, []))


class DnsLatency(unittest.TestCase):
    def serve(self, answer):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.bind(("127.0.0.1", 0))
        self.addCleanup(s.close)

        def loop():
            with contextlib.suppress(OSError):
                while True:
                    q, who = s.recvfrom(512)
                    for r in answer(q):
                        s.sendto(r, who)

        threading.Thread(target=loop, daemon=True).start()
        asker = dns_latency.Asker(*s.getsockname(), timeout=0.2)
        self.addCleanup(asker.sock.close)
        return asker

    @staticmethod
    def reply(q, address):
        head = q[:2] + b"\x81\x80\0\1\0\1\0\0\0\0"
        return head + q[12:] + b"\xc0\x0c\0\1\0\1\0\0\0\x0a\0\4" + address

    def usual(self, asked, lost=b"python"):
        def answer(q):
            asked.append(q[12:])
            if lost in q:
                return []
            address = bytes(4) if b"doubleclick" in q else b"\1\2\3\4"
            return [b"\xff\xff late", self.reply(q, address)]

        return answer

    def test_measure(self):
        asked = []
        r = dns_latency.measure(self.serve(self.usual(asked)), repeat=5, pause_s=0)
        self.assertTrue(r["blocks"])
        self.assertFalse(r["stopped"])
        self.assertEqual((r["blocked"]["asked"], r["blocked"]["lost"]), (5, 0))
        self.assertEqual((r["forwarded"]["asked"], r["forwarded"]["lost"]), (15, 1))
        self.assertLessEqual(r["cached"]["p50"], r["cached"]["max"])

    def test_forwarded_names_are_new_every_time(self):
        asked = []
        asker = self.serve(self.usual(asked, lost=b"nothing"))
        for _ in range(2):
            dns_latency.measure(asker, repeat=1, pause_s=0)
        names = [q for q in asked if b"doubleclick" not in q and b"\7example" not in q]
        self.assertEqual(len(names), 30)
        self.assertEqual(len(set(names)), 30)

    def test_not_blocked_and_no_answer(self):
        asker = self.serve(lambda q: [self.reply(q, b"\1\2\3\4")])
        r = dns_latency.measure(asker, repeat=2, pause_s=0)
        self.assertFalse(r["blocks"])
        self.assertEqual(dns_latency.summary([None, None]), {"asked": 2, "lost": 2})

    def test_stops_when_nothing_answers(self):
        asked = []
        asker = self.serve(self.usual(asked, lost=b""))
        r = dns_latency.measure(asker, repeat=300, pause_s=0)
        self.assertTrue(r["stopped"])
        self.assertLessEqual(len(asked), 6)

    def run_main(self, states, out_file, lost=b"nothing"):
        board = FakeBoard(states)
        self.addCleanup(board.server_close)
        self.addCleanup(board.shutdown)
        asked = []
        asker = self.serve(self.usual(asked, lost))
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            rc = dns_latency.main(
                ["", f"127.0.0.1:{board.server_port}", str(out_file)],
                asker=asker,
                repeat=2,
                pause_s=0,
            )
        return rc, out.getvalue(), asked

    def test_never_overwrites_a_file(self):
        with tempfile.TemporaryDirectory() as d:
            backup = pathlib.Path(d, "settings-before.json")
            backup.write_text("the owner's settings")
            rc, out, asked = self.run_main([health(7)], backup)
            self.assertEqual((rc, asked), (1, []))  # said before measuring
            self.assertIn("exists", out)
            self.assertEqual(backup.read_text(), "the owner's settings")

    def test_results_and_a_board_that_is_gone(self):
        with tempfile.TemporaryDirectory() as d:
            new = pathlib.Path(d, "dns-new.json")
            rc, out, asked = self.run_main([(503, "busy")], new)
            self.assertEqual((rc, asked), (1, []))
            self.assertIn("HTTP 503", out)
            self.assertFalse(new.exists())
            rc, _, _ = self.run_main([health(7), (503, "busy")], new)
            saved = json.loads(new.read_text())
            self.assertEqual(rc, 1)
            self.assertEqual(saved["cached"]["lost"], 0)
            self.assertIn("HTTP 503", saved["after"]["error"])
            self.assertEqual(saved["before"]["build"], "abc1234")


if __name__ == "__main__":
    unittest.main()
