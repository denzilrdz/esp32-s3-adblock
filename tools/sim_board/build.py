"""Builds the simulated second blocker (tools/sim_board/main.cpp with all of lib/core).

usage: python3 tools/sim_board/build.py        prints the path of the program

Needs only a C++17 compiler (CXX, else c++). Objects are kept in .pio/sim_board.
"""

import concurrent.futures
import os
import pathlib
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
OUT = ROOT / ".pio/sim_board"
FLAGS = ["-std=gnu++17", "-O1", "-g", "-Wall", "-Wextra", "-Werror"]
FLAGS += ["-Ilib/core", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]


def build(jobs: int = 4) -> pathlib.Path:
    cxx = os.environ.get("CXX", "c++")
    headers = [*ROOT.glob("lib/core/**/*.h"), *ROOT.glob("tools/sim_board/*.h")]
    newest = max(f.stat().st_mtime for f in [*headers, pathlib.Path(__file__)])
    sources = sorted(ROOT.glob("lib/core/**/*.cpp"))
    sources.append(ROOT / "tools/sim_board/main.cpp")
    OUT.mkdir(parents=True, exist_ok=True)

    def compile_one(source):
        name = source.relative_to(ROOT)
        obj = OUT / (str(name).replace("/", "_") + ".o")
        made = obj.stat().st_mtime if obj.exists() else 0
        if made <= max(newest, source.stat().st_mtime):
            cmd = [cxx, *FLAGS, "-c", str(name), "-o", str(obj)]
            subprocess.run(cmd, cwd=ROOT, check=True)
        return obj

    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        objects = list(pool.map(compile_one, sources))
    program = OUT / "sim_board"
    link = [cxx, "-fsanitize=address,undefined", *map(str, objects), "-o", str(program)]
    subprocess.run(link, cwd=ROOT, check=True)
    return program


if __name__ == "__main__":
    try:
        print(build())
    except subprocess.CalledProcessError:
        sys.exit("the simulated board could not be built")
