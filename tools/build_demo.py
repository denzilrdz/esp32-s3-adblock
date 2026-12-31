#!/usr/bin/env python3
"""Build the dashboard demo for GitHub Pages (stdlib only).

    python3 tools/build_demo.py <out-dir> <version>

Takes the real dashboard from src/web/page/, so the demo is always the page the
firmware serves, and writes into <out-dir>:

  index.html  the dashboard, plus a demo banner and a strict CSP
  head.js     the small script of its head, moved out of it (Pages CSP: script-src 'self')
  app.js      its script, as the firmware serves it
  f-….woff2   its font
  api.js      installer/demo/api.js: a simulated device that answers /api/* in the
              browser, loaded first; __VERSION__ becomes <version>

Called by tools/build_site.sh (release.yml, pages.yml).
"""

import pathlib
import re
import sys

from web_page import FONT, app_script, dashboard, font_name, inline_scripts

ROOT = pathlib.Path(__file__).resolve().parent.parent

CSP = (
    "default-src 'none'; script-src 'self'; style-src 'unsafe-inline'; "
    "img-src 'self' data:; font-src 'self'; connect-src 'self'; base-uri 'none'; form-action 'none'"
)

BANNER_CSS = (
    ".demo{background:var(--in);color:var(--ink);font-size:14.5px;padding:10px 16px;"
    "text-align:center;line-height:1.4}.demo a{color:inherit;text-decoration:underline;"
    "text-underline-offset:3px}"
)

BANNER = (
    "<div class=demo role=note><b>Demo</b> · simulated data, "
    "no device behind it. Any user name and password logs in. "
    "See: <a href='?see=family#devices'>family</a> · <a href=#activity>why a site was blocked</a> · "
    "<a href='?see=colours#settings'>colours</a>. "
    '<a href="../">Install S3 AdBlock →</a> · '
    '<a href="https://denzilrodrigues.dev/projects/esp32-s3-adblock?ref=gh-esp32-s3-adblock">'
    "About the project</a></div>"
)


def build(out: pathlib.Path, version: str) -> None:
    if not re.fullmatch(r"\d+\.\d+\.\d+", version):
        raise SystemExit(f"bad version: {version}")
    html = dashboard()
    scripts = inline_scripts(html)
    if len(scripts) != 2:
        raise SystemExit(
            f"expected two inline scripts in the dashboard, found {len(scripts)}"
        )
    head, load = scripts
    font = FONT.read_bytes()

    def swap(old: str, new: str) -> None:
        nonlocal html
        if html.count(old) != 1:
            raise SystemExit(
                f"dashboard markup changed: {old!r} not found exactly once"
            )
        html = html.replace(old, new)

    swap("<script>" + head + "</script>", "<script src=head.js></script>")
    # The loader asks the device for the script; here both files are next to the page.
    swap(
        "<script>" + load + "</script>",
        "<script src=api.js></script><script src=app.js></script>",
    )
    swap("/" + font_name(font), font_name(font))
    swap(
        '<meta charset="utf-8">',
        '<meta charset="utf-8"><meta http-equiv="Content-Security-Policy" content="'
        + CSP
        + '">',
    )
    swap("<title>S3 AdBlock</title>", "<title>S3 AdBlock, demo</title>")
    swap("</style>", BANNER_CSS + "</style>")
    swap("<body>", "<body>" + BANNER)

    api = (ROOT / "installer/demo/api.js").read_text(encoding="utf-8")
    if api.count("__VERSION__") != 1:
        raise SystemExit("installer/demo/api.js: __VERSION__ placeholder missing")
    out.mkdir(parents=True, exist_ok=True)
    (out / "index.html").write_text(html, encoding="utf-8")
    (out / "head.js").write_text(head + "\n", encoding="utf-8")
    (out / "app.js").write_text(app_script() + "\n", encoding="utf-8")
    (out / font_name(font)).write_bytes(font)
    (out / "api.js").write_text(api.replace("__VERSION__", version), encoding="utf-8")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    build(pathlib.Path(sys.argv[1]), sys.argv[2])
