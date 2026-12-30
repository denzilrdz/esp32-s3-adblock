"""The dashboard page: read from src/web/page.h (the only hand-edited copy) and
gzipped for the firmware. Used by the build pre-script (embed_page.py), the demo
(build_demo.py) and the page tests. Stdlib only.
"""

import gzip
import io
import pathlib
import re

PAGE_H = pathlib.Path(__file__).resolve().parent.parent / "src/web/page.h"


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


def header(html: str) -> str:
    data = compress(html.encode("utf-8"))
    rows = "".join(
        "    " + " ".join("0x%02x," % b for b in data[i : i + 16]) + "\n"
        for i in range(0, len(data), 16)
    )
    return (
        "#pragma once\n"
        "// Generated from src/web/page.h by tools/embed_page.py: do not edit.\n"
        "#include <pgmspace.h>\n"
        "#include <stdint.h>\n\n"
        "namespace web {\n\n"
        "const uint8_t kPageGz[] PROGMEM = {\n" + rows + "};\n\n"
        "}  // namespace web\n"
    )


def write_header(path: pathlib.Path, html: str) -> None:
    """Rewrites the header only when it changes, so an unchanged page isn't rebuilt."""
    text = header(html)
    try:
        current = path.read_text(encoding="utf-8")
    except OSError:
        current = ""
    if current != text:
        path.write_text(text, encoding="utf-8")
