"""PlatformIO pre-script: writes page_gz.h, the gzipped dashboard page and its
script from src/web/page/, which are served with Content-Encoding: gzip, with the font and
the script hashes for the CSP. help_gz.h: the same for the help page from src/web/help/.

Like fw_build.h (fw_build_info.py) the headers live in the build directory and are
rewritten only when their content changes.
"""

import pathlib
import sys

Import("env")  # noqa: F821  (provided by PlatformIO/SCons)

project = pathlib.Path(env.subst("$PROJECT_DIR"))  # noqa: F821
sys.path.insert(0, str(project / "tools"))  # SCons scripts have no __file__

import web_page  # noqa: E402

out_dir = pathlib.Path(env.subst("$BUILD_DIR")) / "web_page"  # noqa: F821
out_dir.mkdir(parents=True, exist_ok=True)
web_page.write_header(
    out_dir / "page_gz.h",
    web_page.dashboard(),
    web_page.app_script(),
    web_page.FONT.read_bytes(),
)
web_page.write_changed(
    out_dir / "help_gz.h",
    web_page.help_header(web_page.help_page(), web_page.help_page("off.html")),
)
env.Append(CPPPATH=[str(out_dir)])  # noqa: F821
