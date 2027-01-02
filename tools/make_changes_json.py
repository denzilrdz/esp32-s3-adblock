#!/usr/bin/env python3
"""Write changes.json for the dashboard's "What's new" (published next to update.json by
tools/build_site.sh), from the version sections of CHANGELOG.md.

The page gets plain text, so that it needs no Markdown and never has to trust markup:

    {"versions": [{"version": "1.1.0", "date": "2027-01-02", "text": [PART, ...]}, ...]}

newest first. A PART is a string (a paragraph), a list of strings (bullets) or {"h": string} (a
heading). In strings only **bold** is left. Boards in use read this: new fields are fine, other
meanings are not.

Left out: [Unreleased], versions newer than the release that is published (main can be ahead of it),
and those before 1.1.0, whose dashboards don't read this file.

Usage: make_changes_json.py <CHANGELOG.md> <vX.Y.Z> <out.json>
"""

import datetime
import json
import re
import sys
from pathlib import Path

FIRST = (1, 1, 0)
_HEAD = re.compile(r"^## \[(\d+)\.(\d+)\.(\d+)\] - (\d{4}-\d{2}-\d{2})$")


def plain(text: str) -> str:
    """One line of Markdown as plain text with **bold**."""
    out = []
    # Code stays as it is: `_` and `*` in it mean themselves.
    for i, part in enumerate(re.split(r"`([^`]*)`", text)):
        if i % 2 == 0:
            part = re.sub(r"\[([^\]]+)\]\([^)\s]+\)", r"\1", part)
            part = re.sub(r"(?<!\w)_([^_]+)_(?!\w)", r"\1", part)
            if re.search(r"`|\]\(|(?<!\w)_|_(?!\w)|(?<!\*)\*(?!\*)", part):
                raise ValueError(f"Markdown the dashboard can't show: {text!r}")
        elif "**" in part:
            raise ValueError(f"** inside code can't be shown: {part!r}")
        out.append(part)
    line = "".join(out)
    if line.count("**") % 2:
        raise ValueError(f"** without its end: {line!r}")
    return line


def parts(lines: list) -> list:
    """The body of one version: paragraphs, bullets, headings."""
    blocks, last = [], ""
    for line in lines:
        text = line.strip()
        if re.match(r"\s+- |#{4,}|\d+\. |[|>]|<!--", line) or (
            not last and line[:1] == " "
        ):
            raise ValueError(f"Markdown the dashboard can't show: {line!r}")
        if not text:
            last = ""
        elif text.startswith("### "):
            blocks.append(["h", text[4:]])
            last = ""
        elif text.startswith("- "):
            blocks.append(["-", text[2:]])
            last = "-"
        elif last:
            blocks[-1][1] += " " + text  # a wrapped line
        else:
            blocks.append(["p", text])
            last = "p"
    out = []
    for kind, text in blocks:
        text = plain(text)
        if kind == "h":
            out.append({"h": text})
        elif kind == "p":
            out.append(text)
        elif out and isinstance(out[-1], list):
            out[-1].append(text)
        else:
            out.append([text])
    return out


def build(changelog: str, tag: str) -> dict:
    m = re.fullmatch(r"v?(\d+)\.(\d+)\.(\d+)", tag)
    if not m:
        raise ValueError(f"version must be X.Y.Z, got {tag!r}")
    newest = tuple(map(int, m.groups()))
    versions, lines = [], None
    for line in changelog.splitlines():
        if line.startswith("## ") or re.match(r"\[[^\]]+\]: ", line):
            lines = None
            m = _HEAD.match(line)
            if m and FIRST <= tuple(map(int, m.groups()[:3])) <= newest:
                datetime.date.fromisoformat(
                    m.group(4)
                )  # the page can't show a wrong one
                lines = []
                versions.append((".".join(m.groups()[:3]), m.group(4), lines))
        elif lines is not None:
            lines.append(line)
    if newest >= FIRST and (not versions or versions[0][0] != "%d.%d.%d" % newest):
        raise ValueError(f"CHANGELOG.md doesn't start with a section for {tag}")
    return {
        "versions": [
            {"version": v, "date": d, "text": parts(body)} for v, d, body in versions
        ]
    }


def main(argv):
    if len(argv) != 4:
        print(__doc__.split("Usage: ")[1], file=sys.stderr)
        return 2
    try:
        info = build(Path(argv[1]).read_text(encoding="utf-8"), argv[2])
    except ValueError as e:
        print(f"make_changes_json: {e}", file=sys.stderr)
        return 1
    Path(argv[3]).write_text(
        json.dumps(info, ensure_ascii=False, indent=1) + "\n", encoding="utf-8"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
