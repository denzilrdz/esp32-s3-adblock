"""PlatformIO pre-script: writes page_gz.h, the gzipped dashboard page from
src/web/page.h, which GET / serves with Content-Encoding: gzip, with its font and the
script hashes for its CSP.

Like fw_build.h (fw_build_info.py) the header lives in the build directory and is
rewritten only when its content changes.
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
    out_dir / "page_gz.h", web_page.dashboard(), web_page.FONT.read_bytes()
)
env.Append(CPPPATH=[str(out_dir)])  # noqa: F821
