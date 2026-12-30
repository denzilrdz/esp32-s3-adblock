"""Tests for the board test tools that need no board: python3 -m unittest discover -s tools"""

import contextlib
import io
import json
import pathlib
import socket
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, HTTPServer

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import board_update  # noqa: E402
import dns_latency  # noqa: E402


def health(boot, pending=False):
    return dict(
        bootCount=boot, otaPending=pending, version="1.0.0", build="abc1234"
    ) | dict(uptimeS=5, issues=[], restartCause="software", crashCount=0)


class FakeBoard(HTTPServer):
    """Answers /api/health with one state after the other (the last one for good)."""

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
        self.answer(200, json.dumps(state).encode() if state else b"")

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.uploads.append((self.path, self.headers["X-Requested-With"], body))
        self.answer(self.server.upload_code, b"firmware accepted")

    def log_message(self, *args):
        pass


class BoardUpdate(unittest.TestCase):
    def run_with(self, states, limit_s=5, **kw):
        board = FakeBoard(states, **kw)
        self.addCleanup(board.server_close)
        self.addCleanup(board.shutdown)
        with tempfile.TemporaryDirectory() as d:
            netrc, image = pathlib.Path(d, "netrc"), pathlib.Path(d, "fw.bin")
            netrc.write_text("machine 127.0.0.1 login admin password not-a-real-one\n")
            image.write_bytes(b"\xe9image")
            out = io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
                rc = board_update.main(
                    ["", f"127.0.0.1:{board.server_port}", str(netrc), str(image)],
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
        self.assertEqual((path, header), ("/api/firmware", "adblock"))
        self.assertIn(b"\xe9image", body)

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

    def test_refused_upload_and_a_running_trial(self):
        self.assertEqual(self.run_with([health(7)], upload_code=401)[0], 1)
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

    def test_measure(self):
        def answer(q):
            if b"python" in q:
                return []
            address = bytes(4) if b"doubleclick" in q else b"\1\2\3\4"
            return [b"\xff\xff late", self.reply(q, address)]

        r = dns_latency.measure(self.serve(answer), repeat=5)
        self.assertTrue(r["blocks"])
        self.assertEqual((r["blocked"]["asked"], r["blocked"]["lost"]), (5, 0))
        self.assertEqual((r["forwarded"]["asked"], r["forwarded"]["lost"]), (15, 1))
        self.assertLessEqual(r["cached"]["p50"], r["cached"]["max"])

    def test_not_blocked_and_no_answer(self):
        asker = self.serve(lambda q: [self.reply(q, b"\1\2\3\4")])
        self.assertFalse(dns_latency.measure(asker, repeat=2)["blocks"])
        self.assertEqual(dns_latency.summary([None, None]), {"asked": 2, "lost": 2})


if __name__ == "__main__":
    unittest.main()
