"""PlatformIO pre-script: links the mDNS component's calls of mdns_priv_if_write() to
src/platform/mdns_nsec.cpp, which adds the NSEC record the component leaves out.

The function is private, and a linker doesn't compare parameters. So the wrap is only
made for the exact library it was checked against; any other one stops the build.
"""

import hashlib
import pathlib
import sys

VERSION = "1.13.1"  # espressif/mdns in the dependencies.lock of the prebuilt libraries
SHA256 = "e753e92564d7dc2c3c4df03a3fc03ddc608efd6fe0b75b515463b460c262bd53"
FLAG = "-Wl,--wrap=mdns_priv_if_write"


def problem(library):
    """What is wrong with libespressif__mdns.a, or None."""
    try:
        found = hashlib.sha256(pathlib.Path(library).read_bytes()).hexdigest()
    except OSError as e:
        return f"can't read the mDNS library: {e}"
    if found == SHA256:
        return None
    return (
        f"{library} is not the espressif/mdns {VERSION} that src/platform/mdns_nsec.cpp was "
        "checked against. If you didn't update the platform, delete the package "
        "framework-arduinoespressif32-libs and build again. Otherwise go through the list at the "
        "top of that file, then set VERSION and "
        f"SHA256 in tools/mdns_wrap.py (found {found})."
    )


def main(env):
    libs = env.PioPlatform().get_package_dir("framework-arduinoespressif32-libs")
    mcu = env.BoardConfig().get("build.mcu")
    wrong = (
        problem(pathlib.Path(libs, mcu, "lib", "libespressif__mdns.a"))
        if libs
        else "the package framework-arduinoespressif32-libs is missing"
    )
    if wrong:
        sys.stderr.write(f"\nmdns_wrap.py: {wrong}\n\n")
        env.Exit(1)
    env.Append(LINKFLAGS=[FLAG])


if "Import" in globals():  # run by PlatformIO, not imported by a test
    Import("env")  # noqa: F821
    main(env)  # noqa: F821
