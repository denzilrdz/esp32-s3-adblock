"""The dashboard page: read from src/web/page.h (the only hand-edited copy) and
gzipped for the firmware, with its font and the hashes its CSP needs. Used by the build
pre-script (embed_page.py), the demo (build_demo.py) and the page tests. Stdlib only.
"""

import base64
import gzip
import hashlib
import html.parser
import io
import pathlib
import re

WEB = pathlib.Path(__file__).resolve().parent.parent / "src/web"
PAGE_H = WEB / "page.h"
FONT = WEB / "page/outfit.woff2"


def dashboard(path: pathlib.Path = PAGE_H) -> str:
    m = re.search(r'R"HTML\((.*)\)HTML"', path.read_text(encoding="utf-8"), re.S)
    if not m:
        raise SystemExit("kPage raw string not found in %s" % path)
    return m.group(1)


def compress(data: bytes) -> bytes:
    """gzip level 9 with no file name and mtime 0: same input, same bytes."""
    out = io.BytesIO()
    with gzip.GzipFile(
        filename="", mode="wb", compresslevel=9, fileobj=out, mtime=0
    ) as f:
        f.write(data)
    return out.getvalue()


class _InlineScripts(html.parser.HTMLParser):
    """Collects the text of every <script> without a src attribute."""

    def __init__(self) -> None:
        super().__init__(convert_charrefs=False)
        self.scripts: list[str] = []
        self._inside = False

    def handle_starttag(self, tag, attrs):
        if tag == "script" and not any(name == "src" for name, _ in attrs):
            self._inside = True
            self.scripts.append("")

    def handle_endtag(self, tag):
        if tag == "script":
            self._inside = False

    def handle_data(self, data):
        if self._inside:
            self.scripts[-1] += data


def inline_scripts(page: str) -> list[str]:
    """Inline scripts of a page, parsed as a browser would (not with a regex)."""
    p = _InlineScripts()
    p.feed(page)
    p.close()
    return p.scripts


def script_sources(page: str) -> str:
    """The CSP sources that allow exactly the inline scripts of this page."""
    return " ".join(
        "'sha256-%s'"
        % base64.b64encode(hashlib.sha256(s.encode("utf-8")).digest()).decode()
        for s in inline_scripts(page)
    )


def font_name(font: bytes) -> str:
    """Changes with the content, so browsers may keep the file for a year."""
    return "f-%s.woff2" % hashlib.sha256(font).hexdigest()[:10]


def _array(name: str, data: bytes) -> str:
    rows = "".join(
        "    " + " ".join("0x%02x," % b for b in data[i : i + 16]) + "\n"
        for i in range(0, len(data), 16)
    )
    return "const uint8_t %s[] PROGMEM = {\n%s};\n" % (name, rows)


def header(page: str, font: bytes) -> str:
    return (
        "#pragma once\n"
        "// Generated from src/web/ by tools/embed_page.py: do not edit.\n"
        "#include <pgmspace.h>\n"
        "#include <stdint.h>\n\n"
        "namespace web {\n\n"
        'constexpr const char* kPageScriptSources = "%s";\n'
        'constexpr const char* kFontPath = "/%s";\n'
        "%s%s\n"
        "}  // namespace web\n"
    ) % (
        script_sources(page),
        font_name(font),
        _array("kPageGz", compress(page.encode("utf-8"))),
        _array("kFont", font),
    )


def write_header(path: pathlib.Path, page: str, font: bytes) -> None:
    """Rewrites the header only when it changes, so an unchanged page isn't rebuilt."""
    text = header(page, font)
    try:
        current = path.read_text(encoding="utf-8")
    except OSError:
        current = ""
    if current != text:
        path.write_text(text, encoding="utf-8")
