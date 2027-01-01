"""A loop over a braced list needs <initializer_list>. Apple's headers bring it along with almost
anything, GCC's (CI) don't, so a missing include compiles on a Mac and fails there.
"""

import pathlib
import re
import subprocess
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
LOOP = re.compile(r"\bfor \([^;)]*[^:]:\s*\{")
# The standard says that these bring it along.
BRING = "initializer_list|string|vector|deque|list|set|map|unordered_set|unordered_map|utility|algorithm"


class Includes(unittest.TestCase):
    def test_a_loop_over_a_braced_list_has_its_header(self):
        files = subprocess.check_output(
            ["git", "ls-files", "src", "lib", "test", "fuzz"], cwd=ROOT, text=True
        ).split("\n")
        loops, missing = 0, []
        for name in files:
            if not name.endswith((".h", ".cpp")):
                continue
            text = (ROOT / name).read_text(encoding="utf-8")
            if LOOP.search(text):
                loops += 1
                if not re.search(rf"^#include <(?:{BRING})>", text, re.M):
                    missing.append(name)
        self.assertGreater(loops, 20)
        self.assertEqual(missing, [])


if __name__ == "__main__":
    unittest.main()
