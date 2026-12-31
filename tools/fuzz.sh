#!/usr/bin/env bash
# Builds and runs the libFuzzer targets in fuzz/ (fuzz_<target>.cpp) against lib/core,
# with AddressSanitizer and UBSan. A crash stops the run and leaves the input in
# .pio/fuzz/crashes/; the corpus grows in .pio/fuzz/corpus/<target>/.
#   tools/fuzz.sh                    # every target, 60 s each
#   tools/fuzz.sh dns_query 300      # one target for 5 minutes
#   tools/fuzz.sh all 300            # every target, 5 minutes each (as CI)
#   tools/fuzz.sh dns_query 0 <file> # replay one input (e.g. a crash from CI)
# Needs clang with libFuzzer: Linux clang, or Homebrew llvm on macOS (`brew install
# llvm`; Apple's clang has no libFuzzer). FUZZ_CXX overrides the compiler.
set -euo pipefail
cd "$(dirname "$0")/.."

CXX="${FUZZ_CXX:-}"
if [[ -z "$CXX" ]]; then
  CXX=clang++
  for c in /opt/homebrew/opt/llvm/bin/clang++ /usr/local/opt/llvm/bin/clang++; do
    if [[ -x "$c" ]]; then CXX="$c"; fi
  done
fi

target="${1:-all}"
seconds="${2:-60}"
replay="${3:-}"
targets=()
if [[ "$target" == "all" ]]; then
  for f in fuzz/fuzz_*.cpp; do
    t="${f#fuzz/fuzz_}"
    targets+=("${t%.cpp}")
  done
else
  [[ -f "fuzz/fuzz_${target}.cpp" ]] || {
    echo "no fuzz/fuzz_${target}.cpp" >&2
    exit 2
  }
  targets=("$target")
fi

out=.pio/fuzz
mkdir -p "$out/bin" "$out/crashes"
rm -rf "$out/seeds"
python3 fuzz/make_seeds.py "$out/seeds"

core=()
while IFS= read -r f; do core+=("$f"); done < <(git ls-files 'lib/core/**/*.cpp')
flags=(-std=gnu++17 -g -O1 -fno-omit-frame-pointer -fsanitize=fuzzer,address,undefined
  -fno-sanitize-recover=all -DADBLOCK_COUNT_STEPS -Ilib/core -Itest)

status=0
for t in "${targets[@]}"; do
  echo "== fuzz_${t}"
  "$CXX" "${flags[@]}" "fuzz/fuzz_${t}.cpp" "${core[@]}" -o "$out/bin/fuzz_${t}"
  if [[ -n "$replay" ]]; then
    "$out/bin/fuzz_${t}" "$replay" || status=1
    continue
  fi
  mkdir -p "$out/corpus/$t"
  "$out/bin/fuzz_${t}" -max_total_time="$seconds" -timeout=10 -rss_limit_mb=2048 \
    -print_final_stats=1 -artifact_prefix="$out/crashes/${t}-" \
    "$out/corpus/$t" "$out/seeds/$t" || status=1
done
exit $status
