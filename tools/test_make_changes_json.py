import json
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest

from make_changes_json import build, plain

ROOT = pathlib.Path(__file__).resolve().parent.parent
SCRIPT = pathlib.Path(__file__).with_name("make_changes_json.py")

LOG = """# Changelog

Words before the versions.

## [Unreleased]

- Secret plans.

## [1.3.0] - 2027-03-01

- Not out yet.

## [1.2.0] - 2027-02-01

First line
and its second. See [the guide](https://example.org/a_b_c).

- **Bold:** one
  goes on, `a_b_c*` and _Settings → Update_.
- two

### Fixed

- three

## [1.1.0] - 2027-01-02

Old.

## [1.0.0] - 2027-01-01

Too old.

[1.2.0]: https://example.org/
"""


class MakeChangesJsonTest(unittest.TestCase):
    def test_parts_of_a_version(self):
        self.assertEqual(
            build(LOG, "v1.2.0")["versions"],
            [
                {
                    "version": "1.2.0",
                    "date": "2027-02-01",
                    "text": [
                        "First line and its second. See the guide.",
                        [
                            "**Bold:** one goes on, a_b_c* and Settings → Update.",
                            "two",
                        ],
                        {"h": "Fixed"},
                        ["three"],
                    ],
                },
                {"version": "1.1.0", "date": "2027-01-02", "text": ["Old."]},
            ],
        )

    def test_nothing_that_is_not_released(self):
        for tag in ("v1.1.0", "v1.2.0", "v1.3.0"):
            self.assertNotIn("Secret", json.dumps(build(LOG, tag)))
        self.assertNotIn("Not out yet", json.dumps(build(LOG, "v1.2.0")))
        # main may be ahead of the release that Pages still serves.
        self.assertEqual(build(LOG, "v1.0.0"), {"versions": []})

    def test_what_would_look_wrong_stops_the_release(self):
        for bad in (
            "**open",
            "`a**b`",
            "_`x`_",
            "*it*",
            "`open",
            "[a](b c)",
        ):
            with self.assertRaises(ValueError):
                plain(bad)
        for body in ("- a\n  - b", "1. a", "#### a", "- a\n\n  b", "> a", "| a |"):
            with self.assertRaises(ValueError, msg=body):
                build(f"## [1.1.0] - 2027-01-02\n\n{body}\n", "v1.1.0")
        with self.assertRaises(ValueError):
            build("## [1.1.0] - 2027-13-45\n\na\n", "v1.1.0")
        for tag in ("v1.2.5", "v9.0.0", "1.2", "x"):
            with self.assertRaises(ValueError):
                build(LOG, tag)

    def test_the_real_changelog(self):
        ini = (ROOT / "platformio.ini").read_text(encoding="utf-8")
        version = re.search(r'FW_VERSION=\\"([\d.]+)\\"', ini).group(1)
        with tempfile.TemporaryDirectory() as d:
            out = pathlib.Path(d, "changes.json")
            r = subprocess.run(
                [sys.executable, SCRIPT, ROOT / "CHANGELOG.md", "v" + version, out],
                capture_output=True,
                text=True,
            )
            self.assertEqual(r.returncode, 0, r.stderr)
            got = json.loads(out.read_text(encoding="utf-8"))["versions"]
        self.assertEqual(got[0]["version"], version)
        self.assertTrue(all(v["text"] for v in got))
        # Markdown that plain() doesn't know would be shown as it is.
        self.assertNotRegex(json.dumps(got), r"\]\(|`|<!--|\"#|!\[")


if __name__ == "__main__":
    unittest.main()
