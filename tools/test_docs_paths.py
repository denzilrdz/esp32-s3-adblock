"""What CLAUDE.md and the skills name must exist: files, skills, tests, PlatformIO
environments and sections of ARCHITECTURE.md. Whether a statement is true needs a reader.
"""

import pathlib
import re
import subprocess
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
SKILLS = ROOT / ".claude/skills"
DOCS = [ROOT / "CLAUDE.md", *sorted(SKILLS.glob("*/SKILL.md"))]
NOT_TRACKED = {"src/secrets.h"}  # the reader's own file

# A path from the top of the repository. One with a <placeholder> behind it is skipped.
PATH = re.compile(
    r"(?<![\w./-])((?:lib|src|test|tools|fuzz|docs|installer|\.github|\.claude)/"
    r"[\w./*{},-]*[\w*}/])(?![\w<])"
)


def read(path):
    return path.read_text(encoding="utf-8")


def variants(path):
    """a.{h,cpp} -> a.h, a.cpp"""
    m = re.search(r"\{([^}]*)\}", path)
    if not m:
        return [path]
    return [path[: m.start()] + v + path[m.end() :] for v in m[1].split(",")]


class DocsPaths(unittest.TestCase):
    def each(self, pattern):
        for doc in DOCS:
            for found in re.findall(pattern, read(doc)):
                yield doc.relative_to(ROOT), found

    def test_files_exist(self):
        paths = [(doc, v) for doc, p in self.each(PATH) for v in variants(p)]
        self.assertGreater(len(paths), 50)
        for doc, path in paths:
            if path not in NOT_TRACKED:
                self.assertTrue(any(ROOT.glob(path.rstrip("/"))), f"{doc}: {path}")

    def test_skills_exist_and_are_listed(self):
        skills = {d.parent.name for d in DOCS[1:]}
        listed = read(DOCS[0]).split("## Skills")[1]
        self.assertEqual(set(re.findall(r"`([a-z-]+)`", listed)), skills)
        for doc, name in self.each(r"\bskills?\s+`([a-z-]+)`"):
            self.assertIn(name, skills, doc)
        for doc in DOCS[1:]:
            name, what = re.match(
                r"---\nname: (.*)\ndescription: (.*)\n", read(doc)
            ).groups()
            self.assertEqual(name, doc.parent.name)
            self.assertIn("Use ", what, f"{name}: say when to use it")

    def test_tests_exist(self):
        sources = subprocess.run(
            ["git", "ls-files", "test", "tools"],
            cwd=ROOT,
            capture_output=True,
            text=True,
            check=True,
        ).stdout
        for path in sources.split():
            if re.search(r"test_\w+(\.cpp|\.py)$", path):
                sources += read(ROOT / path)
        for doc, name in self.each(r"`(test_[a-z0-9_]+)`"):
            self.assertRegex(sources, rf"\b{name}\b", doc)

    def test_native_tests_are_listed(self):
        listed = re.findall(
            r"^  (test_\w+)/", read(SKILLS / "native-tests/SKILL.md"), re.M
        )
        folders = [d.name for d in (ROOT / "test").glob("test_*")]
        self.assertEqual(sorted(listed), sorted(folders))

    def test_environments_exist(self):
        ini = read(ROOT / "platformio.ini")
        for doc, env in self.each(r"\bpio [^\n`]*?-e (\w+)"):
            self.assertIn(f"[env:{env}]", ini, doc)

    def test_sections_exist(self):
        headings = re.findall(
            r"^#+ (\d+(?:\.\d+)?)\b", read(ROOT / "docs/ARCHITECTURE.md"), re.M
        )
        for doc, section in self.each(r"ARCHITECTURE\.md\s+§(\d+(?:\.\d+)?)"):
            self.assertIn(section, headings, doc)

    def test_links_to_the_author_stay(self):
        pages = ("README.md", "installer/index.html", "tools/build_demo.py")
        for path in ("CLAUDE.md", *pages):
            self.assertIn("https://denzilrodrigues.dev/", read(ROOT / path), path)


if __name__ == "__main__":
    unittest.main()
