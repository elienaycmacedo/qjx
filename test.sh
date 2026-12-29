#!/usr/bin/env bash
# Builds QuickJX and runs every test suite, in the order a change is checked, from a fresh
# clone. The first run downloads what the repository does not hold, at pinned versions, to a
# cache outside the clone (see CACHE below), and copies it in; later runs and other clones use
# the cache again:
#   Zig 0.17.1             .deps/zig            (the PyPI wheel, checked by its SHA-256), unless
#                          the zig on the PATH is already 0.17.1
#   ICU 79.1               vendor/icu           (checked by its SHA-256)
#   test262 3bdf15a        suites/test262/test262              (the submodule's commit)
#   TypeScript 89f3317     suites/typescript/TypeScript        (a sparse checkout, about 330 MB)
# It needs git, curl, tar, python3 (only to unpack the Zig wheel) and sha256sum.
#
# Every step runs even when an earlier one fails, unless it needs what that step built.
# The log, quickjx-test-linux.log (or -macos), starts with the commit and a summary, and the
# output of each step follows. Usage: ./test.sh [step...]   (default: all; see STEPS below)
#
# The step bench is not in the default run: ./test.sh bench builds this tree and another commit
# (QUICKJX_BENCH_BASE, origin/main by default) in .deps/bench-base, runs suites/bench/run.js on both
# in the same rounds, and keeps the results in quickjx-bench-linux.json (or -macos).

set -u
cd "$(dirname "$0")"
ROOT=$PWD

ZIG_VERSION=0.17.1
ZIG_WHEEL_URL=https://files.pythonhosted.org/packages/59/e3/2a34676370a11c36b7cd04ffb2439c1089c0530cf4b01408c77cf7f8d9c3/ziglang-0.17.1-py3-none-manylinux_2_12_x86_64.manylinux2010_x86_64.musllinux_1_1_x86_64.whl
ZIG_WHEEL_SHA256=ea6cc5d87b033cf0aedfbc8f9549a908cae6c50ac31f1698188fa48a74524b54
ICU_URL=https://github.com/unicode-org/icu/releases/download/release-79.1/icu4c-79.1-sources.tgz
ICU_SHA256=06fa63ecb521048f8082f12ad988f6b678d90cbd88aafce24cbc94902b191d99
TS_COMMIT=89f33179f4362995cc4a9d523e49493f52127b31
T262_COMMIT=3bdf15a6e251c469fea90cc613486b84272785a7
TS_PATHS="tsc/testdata/tests/cases/compiler tsc/testdata/tests/cases/conformance tsc/testdata/baselines/reference/compiler tsc/testdata/baselines/reference/conformance"

STEPS="deps build cli typescript engine static test262"

case "$(uname -s)" in
  Darwin) OS=macos ;;
  *) OS=linux ;;
esac
LOG="$ROOT/quickjx-test-$OS.log"
DETAILS="$ROOT/.deps/details.log"
mkdir -p .deps
: > "$DETAILS"

SUMMARY=()
FAILED=0
note() { echo "$*" | tee -a "$DETAILS"; }

# step NAME CHECK COMMAND...: runs COMMAND, keeps its output, and records PASS or FAIL.
# CHECK is "exit" (the exit code decides) or a function that reads the step's output file.
step() {
  local name=$1 check=$2; shift 2
  local out="$ROOT/.deps/step-$name.out" start=$SECONDS status
  note ""
  note "===== $name: $*"
  ( "$@" ) 2>&1 | tee "$out" | tee -a "$DETAILS"
  status=${PIPESTATUS[0]}
  if [ "$check" != exit ] && [ $status -eq 0 ]; then "$check" "$out"; status=$?; fi
  local result=PASS
  [ $status -eq 0 ] || { result=FAIL; FAILED=$((FAILED + 1)); }
  SUMMARY+=("$(printf '%-12s %-4s %5ss  %s' "$name" "$result" $((SECONDS - start)) "$(last_line "$out")")")
  note "===== $name: $result (exit $status, $((SECONDS - start))s)"
  return $status
}
# The short form of a step's result: for the TypeScript suite, its counts and new failures
last_line() {
  if grep -q '^known failures:' "$1" 2>/dev/null; then
    sed -nE 's/^(parse|run): ([0-9]+) of ([0-9]+) [^(]*(\([0-9.]+%\)).*/\1 \2\/\3 \4/p; s/^known failures: [0-9]+, (new: [0-9]+).*/\1/p' "$1" | tr '\n' ' ' | cut -c1-150
  else
    grep -E 'Result:|pass|parse:|run:|error|against base:' "$1" 2>/dev/null | tail -n 2 | tr '\n' ' ' | cut -c1-150
  fi
}

# run-test262 exits with 0 even when a test fails: read its summary instead.
check_test262() { grep -q 'Result: ' "$1" && ! grep -E 'Result: .*(new|fixed)' "$1" >/dev/null; }
# the quickjs-ng tests: any line but the excluded files, the progress counts and the summary is a failure
check_engine() { ! grep -vE '^(ignoring |Result: |===== |\+ |[0-9]+/[0-9]+/[0-9]+[[:space:]]*$)' "$1" | grep -E '\S' >/dev/null; }

sha256_of() { sha256sum "$1" | cut -d' ' -f1; }

# Downloads are kept in a cache outside the repository, so that a fresh clone does not fetch
# them again: QUICKJX_CACHE, or quickjx-deps in the Downloads folder (~/.cache without one).
# The script copies them into the clone from there.
if [ -n "${QUICKJX_CACHE:-}" ]; then CACHE=$QUICKJX_CACHE
elif [ -d "$HOME/Downloads" ]; then CACHE="$HOME/Downloads/quickjx-deps"
else CACHE="$HOME/.cache/quickjx-deps"; fi

# cached_file NAME URL SHA256: the file in the cache, downloaded and checked when it is missing
cached_file() {
  local f="$CACHE/$1"
  if [ ! -f "$f" ] || [ "$(sha256_of "$f")" != "$3" ]; then
    echo "$1: downloading to $CACHE" >&2
    curl -fsSL -o "$f.part" "$2" || return 1
    [ "$(sha256_of "$f.part")" = "$3" ] || { echo "$1: wrong SHA-256" >&2; return 1; }
    mv "$f.part" "$f"
  fi
  echo "$f"
}
# cached_git NAME URL COMMIT [PATH...]: a checkout of COMMIT in the cache (only PATH, if given)
cached_git() {
  local name=$1 url=$2 commit=$3; shift 3
  local d="$CACHE/$name"
  if [ "$(cat "$d/.quickjx-commit" 2>/dev/null)" != "$commit" ]; then
    echo "$name: fetching $commit to $CACHE"
    rm -rf "$d"
    git init -q "$d"
    git -C "$d" config core.autocrlf false
    git -C "$d" remote add origin "$url"
    if [ $# -gt 0 ]; then git -C "$d" sparse-checkout set "$@"; fi
    git -C "$d" fetch -q --depth 1 --filter=blob:none origin "$commit"
    git -C "$d" checkout -q FETCH_HEAD
    echo "$commit" > "$d/.quickjx-commit"
  fi
}
# copy_tree FROM TO: TO becomes a copy of FROM, without its .git
copy_tree() {
  rm -rf "$2"; mkdir -p "$2"
  tar -C "$1" --exclude=.git -cf - . | tar -C "$2" -xf -
}

deps() {
  set -e
  mkdir -p "$CACHE"
  echo "cache: $CACHE"
  if [ "$ZIG" = "$ROOT/.deps/zig/zig" ] && [ ! -x .deps/zig/zig ]; then
    whl=$(cached_file "ziglang-$ZIG_VERSION-linux-x86_64.whl" "$ZIG_WHEEL_URL" "$ZIG_WHEEL_SHA256")
    rm -rf .deps/zig .deps/zig-wheel
    python3 -c "import zipfile,sys; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])" "$whl" .deps/zig-wheel
    mv .deps/zig-wheel/ziglang .deps/zig
    chmod +x .deps/zig/zig
    rm -rf .deps/zig-wheel
  fi
  echo "Zig: $("$ZIG" version) ($ZIG)"
  if [ ! -d vendor/icu/source ]; then
    tgz=$(cached_file icu4c-79.1-sources.tgz "$ICU_URL" "$ICU_SHA256")
    tar xzf "$tgz" -C vendor
  fi
  echo "ICU: vendor/icu/source"
  if [ "$(cat suites/test262/test262/.quickjx-commit 2>/dev/null)" != "$T262_COMMIT" ]; then
    cached_git "test262-$T262_COMMIT" https://github.com/tc39/test262 "$T262_COMMIT"
    echo "test262: copying into suites/test262/test262"
    copy_tree "$CACHE/test262-$T262_COMMIT" suites/test262/test262
  fi
  echo "test262: $T262_COMMIT"
  if [ "$(cat suites/typescript/TypeScript/.quickjx-commit 2>/dev/null)" != "$TS_COMMIT" ]; then
    # shellcheck disable=SC2086
    cached_git "TypeScript-$TS_COMMIT" https://github.com/microsoft/TypeScript "$TS_COMMIT" $TS_PATHS
    echo "TypeScript: copying into suites/typescript/TypeScript (about 330 MB)"
    copy_tree "$CACHE/TypeScript-$TS_COMMIT" suites/typescript/TypeScript
  fi
  echo "TypeScript: $TS_COMMIT"
}

# Zig: the one on the PATH when it is the right version, otherwise the one in .deps
if command -v zig >/dev/null && [ "$(zig version 2>/dev/null)" = "$ZIG_VERSION" ]; then ZIG=$(command -v zig); else ZIG="$ROOT/.deps/zig/zig"; fi
ICU=-Dicu=vendor/icu/source

# bench: this tree and the base commit, each with qjs and bench-embed (a base older than the
# suite has no bench-embed, and is measured without it)
BENCH_BASE=${QUICKJX_BENCH_BASE:-origin/main}
bench_build() {
  set -e
  "$ZIG" build
  "$ZIG" build bench
  local commit; commit=$(git rev-parse --verify "$BENCH_BASE^{commit}")
  echo "base: $BENCH_BASE ($commit)"
  if [ -d .deps/bench-base ]; then git -C .deps/bench-base checkout -q --detach "$commit"
  else git worktree add -q --detach .deps/bench-base "$commit"; fi
  (cd .deps/bench-base && "$ZIG" build && { "$ZIG" build bench 2>/dev/null || echo "base: no bench-embed (older than the suite)"; })
}
bench_run() {
  local embed=()
  [ -x .deps/bench-base/binary/bench-embed ] && embed=(--base-embed .deps/bench-base/binary/bench-embed)
  binary/qjs suites/bench/run.js --base .deps/bench-base/binary/qjs "${embed[@]}" --save "quickjx-bench-$OS.json"
}

run_steps() {
  for s in "$@"; do
    case $s in
      deps) step deps exit deps || return 1 ;;
      build) step build exit "$ZIG" build $ICU || BUILD_FAILED=1 ;;
      cli) [ -z "${BUILD_FAILED:-}" ] && step cli exit binary/qjx suites/cli/run.js ;;
      typescript) [ -z "${BUILD_FAILED:-}" ] && step typescript exit binary/qjx suites/typescript/run.js ;;
      engine)
        # QuickJS-ng's own tests expect the engine without ICU, as in the CI
        step engine-build exit "$ZIG" build suites &&
          { step api-test exit binary/api-test; step engine check_engine binary/run-test262 -c suites/quickjs/tests.conf; } ;;
      static) step static exit "$ZIG" build static ;;
      test262)
        step test262-build exit "$ZIG" build suites $ICU &&
          step test262 check_test262 bash -c 'cd suites/test262 && ../../binary/run-test262 -c test262.conf -a 2>&1 | tr "\r" "\n"' ;;
      bench) step bench-build exit bench_build && step bench exit bench_run ;;
      *) note "unknown step: $s (steps: $STEPS bench)"; FAILED=$((FAILED + 1)) ;;
    esac
  done
}

# shellcheck disable=SC2086
if [ $# -eq 0 ]; then set -- $STEPS; fi
[ "$1" = deps ] || [ -x "$ZIG" ] || set -- deps "$@"
START=$SECONDS
run_steps "$@"

{
  echo "QuickJX test run"
  echo "commit:  $(git rev-parse HEAD 2>/dev/null) ($(git rev-parse --abbrev-ref HEAD 2>/dev/null))"
  [ -n "$(git status --porcelain --untracked-files=no 2>/dev/null)" ] && echo "         with local changes"
  echo "system:  $(uname -srm)"
  echo "date:    $(date -u '+%Y-%m-%d %H:%M UTC'), $((SECONDS - START))s in all"
  echo "result:  $([ $FAILED -eq 0 ] && echo 'all steps passed' || echo "$FAILED step(s) failed")"
  echo
  printf '%s\n' "${SUMMARY[@]}"
  echo
  echo "----- output of each step -----"
  cat "$DETAILS"
} > "$LOG"
echo
echo "Log: $LOG"
[ $FAILED -eq 0 ]
