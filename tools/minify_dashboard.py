#!/usr/bin/env python3
"""Conservatively compact the embedded dashboard at build time (stdlib only).

Keep text, attribute values, CSS strings and JS line terminators/literals intact.
The readable C++ raw string remains the single source of truth; Arduino builds
without the PlatformIO pre-script can still compile it directly.
"""

import argparse
import html.parser
import pathlib
import re

ROOT = pathlib.Path(__file__).resolve().parent.parent
SOURCE = ROOT / "src/web/page.h"
PAGE_BUDGET = 64 * 1024


def source_page(path=SOURCE):
    match = re.search(r'R"HTML\((.*)\)HTML"', path.read_text(encoding="utf-8"), re.S)
    if not match:
        raise ValueError("dashboard raw string not found")
    return match.group(1)


def minify_js(script):
    # The dashboard's only multiline literal is the plain time-zone table.
    # Protect it exactly; retain every other line ending (ASI, // comments).
    # If a future edit introduces another potentially multiline construct,
    # leave JS untouched instead of trying to guess JavaScript lexical context.
    template = re.compile(r"const TZ=`[^`\\]*`")
    pieces = []
    pos = 0
    for m in template.finditer(script):
        pieces.extend((script[pos : m.start()], m.group()))
        pos = m.end()
    pieces.append(script[pos:])
    for chunk in pieces[::2]:
        if "`" in chunk or "/*" in chunk or re.search(r"\\\r?\n", chunk):
            return script
    for i in range(0, len(pieces), 2):
        lines = pieces[i].splitlines(keepends=True)
        # Only horizontal indentation outside multiline constructs; no token
        # concatenation or modification of escapes, regexes and string values.
        pieces[i] = "".join(
            "\n" if line.lstrip(" \t").startswith("//") else line.lstrip(" \t")
            for line in lines
        )
    return "".join(pieces).strip(" \t\r\n")


# CSS tokens: preserve strings/comments and escaped characters as opaque units.
CSS_TOKEN = re.compile(
    r"""(?:"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|/\*.*?\*/|\\[\s\S]|[ \t\r\n\f]+|.)""",
    re.S,
)


def minify_css(style):
    tokens = CSS_TOKEN.findall(style)
    out = []
    for i, token in enumerate(tokens):
        if token.strip(" \t\r\n\f"):
            out.append(token)
            continue
        left = out[-1] if out else ""
        right = tokens[i + 1] if i + 1 < len(tokens) else ""
        # Keep whitespace around +, -, selectors, functions and custom
        # property values; only compact the unambiguous rule boundaries.
        if left and right and left not in ("{", "}", ";") and right not in ("{", "}"):
            out.append(" ")
    return "".join(out)


# Optional HTML closing tags used in these lists/tables. Never omit elsewhere.
OPTIONAL_END = {
    "li": re.compile(r"<(?:li\b|/ul\b|/ol\b)", re.I),
    "th": re.compile(r"<(?:th\b|td\b|/tr\b)", re.I),
    "td": re.compile(r"<(?:td\b|th\b|/tr\b)", re.I),
}
# These tags are block-level in the dashboard's stylesheet. Retain whitespace
# around all inline tags, text, and foreign content.
BLOCK_TAG = r"(?:div|section|main|header|nav|form|fieldset|table|thead|tbody|tr|ul|li|h[1-6]|p|details|dialog)"
BLOCK_BEFORE = re.compile(r"</?" + BLOCK_TAG + r"(?:\s[^<>]*)?>$", re.I)
BLOCK_AFTER = re.compile(r"</?" + BLOCK_TAG + r"(?:\s[^<>]*)?>", re.I)


class CompactPage(html.parser.HTMLParser):
    def __init__(self, page):
        super().__init__(convert_charrefs=False)
        self.page = page
        self.starts = [0] + [m.end() for m in re.finditer("\n", page)]
        self.edits = []
        self.raw = None
        self.protected = 0

    def position(self):
        line, col = self.getpos()
        return self.starts[line - 1] + col

    def handle_starttag(self, tag, attrs):
        if tag in ("script", "style"):
            self.raw = tag
        elif tag in ("pre", "textarea", "svg", "math"):
            self.protected += 1

    def handle_endtag(self, tag):
        if tag == self.raw:
            self.raw = None
        elif tag in ("pre", "textarea", "svg", "math"):
            self.protected = max(0, self.protected - 1)
        elif not self.protected and tag in OPTIONAL_END:
            start = self.position()
            end = start + len(tag) + 3
            if self.page[start:end].lower() == "</" + tag + ">" and OPTIONAL_END[
                tag
            ].match(self.page, end):
                self.edits.append((start, end, ""))

    def handle_data(self, data):
        start = self.position()
        end = start + len(data)
        if self.raw:
            compact = minify_js(data) if self.raw == "script" else minify_css(data)
            self.edits.append((start, end, compact))
        elif (
            not self.protected and data and not data.strip(" \t\r\n\f") and "\n" in data
        ):
            # Limit the lookbehind to the previous tag, not all preceding HTML.
            prev = self.page.rfind("<", 0, start)
            if (
                prev >= 0
                and BLOCK_BEFORE.fullmatch(self.page[prev:start])
                and BLOCK_AFTER.match(self.page, end)
            ):
                self.edits.append((start, end, ""))

    def compact(self):
        self.feed(self.page)
        self.close()
        out = self.page
        for start, end, replacement in reversed(self.edits):
            out = out[:start] + replacement + out[end:]
        return out


def minify_page(page):
    # Whitespace removal can make an optional end tag eligible on the next pass.
    compact = CompactPage(page).compact()
    return CompactPage(compact).compact()


def generate(output, source=SOURCE):
    original = source_page(source)
    compact = minify_page(original)
    size = len(compact.encode("utf-8"))
    if size >= PAGE_BUDGET:
        raise ValueError(
            f"minified dashboard exceeds {PAGE_BUDGET}-byte budget: {size}"
        )
    if ')HTML"' in compact:
        raise ValueError("dashboard contains raw-string delimiter")
    header = (
        "#pragma once\n#include <pgmspace.h>\nnamespace web {\n"
        'const char kPage[] PROGMEM = R"HTML(' + compact + ')HTML";\n}\n'
    )
    output.parent.mkdir(parents=True, exist_ok=True)
    data = header.encode("utf-8")
    if not output.exists() or output.read_bytes() != data:
        output.write_bytes(data)
    print(f"Dashboard: {len(original.encode('utf-8'))} -> {size} bytes (minified)")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=pathlib.Path)
    args = parser.parse_args()
    generate(args.output)
