#!/usr/bin/env bash
# Creates .venv with the pinned developer tools (pyproject.toml / uv.lock, every package
# checked against its hash) and installs the git pre-commit and pre-push hooks. Nothing
# is installed globally; delete .venv to remove everything. Needs uv
# (https://docs.astral.sh/uv/getting-started/installation/).
set -euo pipefail
cd "$(dirname "$0")/.."
if ! command -v uv >/dev/null 2>&1; then
  echo "uv not found: install it first (https://docs.astral.sh/uv/getting-started/installation/," >&2
  echo "e.g. 'brew install uv'), then run tools/setup-dev.sh again." >&2
  exit 1
fi
uv sync --locked
.venv/bin/pre-commit install --hook-type pre-commit --hook-type pre-push
echo "Ready: .venv has clang-format, clang-tidy, black, gcovr, pre-commit, platformio; hooks installed."
