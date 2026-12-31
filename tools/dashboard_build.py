"""PlatformIO pre-build: generate compact HTML in this environment's build dir."""

import pathlib
import sys

Import("env")  # noqa: F821

tools_dir = pathlib.Path(env.subst("$PROJECT_DIR")) / "tools"  # noqa: F821
sys.path.insert(0, str(tools_dir))
from minify_dashboard import generate

build_dir = pathlib.Path(env.subst("$BUILD_DIR")) / "dashboard"  # noqa: F821
generate(build_dir / "page_min.h")
env.Append(CPPPATH=[str(build_dir)], CPPDEFINES=["ADBLOCK_MINIFIED_PAGE"])  # noqa: F821
