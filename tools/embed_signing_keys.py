"""PlatformIO pre-script: writes signing_keys.h with the public keys from signing/, which
src/platform/signature_check.cpp includes. Without keys ("NOT SET") the firmware accepts any
image; a key file that is missing or damaged stops the build (tools/firmware_signature.py).

Like fw_build.h the header lives in the build directory and changes only with its content.
"""

import pathlib
import sys

Import("env")  # noqa: F821  (provided by PlatformIO/SCons)

project = pathlib.Path(env.subst("$PROJECT_DIR"))  # noqa: F821
sys.path.insert(0, str(project / "tools"))  # SCons scripts have no __file__

import firmware_signature  # noqa: E402
import web_page  # noqa: E402

try:
    text = firmware_signature.header(project / "signing")
except firmware_signature.Refused as e:
    sys.exit(f"signing keys: {e}")
if not firmware_signature.has_keys(project / "signing"):
    print("signing keys: NOT SET, this build accepts any firmware as an update")
out_dir = pathlib.Path(env.subst("$BUILD_DIR")) / "signing_keys"  # noqa: F821
out_dir.mkdir(parents=True, exist_ok=True)
web_page.write_changed(out_dir / "signing_keys.h", text)
env.Append(CPPPATH=[str(out_dir)])  # noqa: F821
