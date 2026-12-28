#!/usr/bin/env bash
# Builds QuickJX and runs every test suite, in the order a change is checked, from a fresh
# clone. The first run downloads what the repository does not hold, at pinned versions, and
# later runs use it again:
#   Zig 0.17.1             .deps/zig            (the PyPI wheel, checked by its SHA-256), unless
#                          the zig on the PATH is already 0.17.1
#   ICU 79.1               vendor/icu           (checked by its SHA-256)
#   test262 3bdf15a        suites/test262/test262              (the git submodule)
#   TypeScript 89f3317     suites/typescript/TypeScript        (a sparse checkout, about 330 MB)
# It needs git, curl, tar, python3 (only to unpack the Zig wheel) and sha256sum.
#
# Every step runs even when an earlier one fails, unless it needs what that step built.
# The log, quickjx-test-linux.log (or -macos), starts with the commit and a summary, and the
# output of each step follows. Usage: ./test.sh [step...]   (default: all; see STEPS below)

set -u
cd "$(dirname "$0")"
ROOT=$PWD

ZIG_VERSION=0.17.1
ZIG_WHEEL_URL=https://files.pythonhosted.org/packages/59/e3/2a34676370a11c36b7cd04ffb2439c1089c0530cf4b01408c77cf7f8d9c3/ziglang-0.17.1-py3-none-manylinux_2_12_x86_64.manylinux2010_x86_64.musllinux_1_1_x86_64.whl
ZIG_WHEEL_SHA256=ea6cc5d87b033cf0aedfbc8f9549a908cae6c50ac31f1698188fa48a74524b54
ICU_URL=https://github.com/unicode-org/icu/releases/download/release-79.1/icu4c-79.1-sources.tgz
ICU_SHA256=06fa63ecb521048f8082f12ad988f6b678d90cbd88aafce24cbc94902b191d99
TS_COMMIT=89f33179f4362995cc4a9d523e49493f52127b31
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
last_line() { grep -E 'Result:|pass|parse:|run:|error' "$1" 2>/dev/null | tail -n 2 | tr '\n' ' ' | cut -c1-150; }

# run-test262 exits with 0 even when a test fails: read its summary instead.
check_test262() { grep -q 'Result: ' "$1" && ! grep -E 'Result: .*(new|fixed)' "$1" >/dev/null; }
# the quickjs-ng tests: any line but the excluded files and the summary is a failure
check_engine() { ! grep -vE '^(ignoring |Result: |===== |\+ )' "$1" | grep -E '\S' >/dev/null; }

sha256_of() { sha256sum "$1" | cut -d' ' -f1; }

deps() {
  set -e
  if [ "$ZIG" = "$ROOT/.deps/zig/zig" ] && [ ! -x .deps/zig/zig ]; then
    echo "Zig $ZIG_VERSION: downloading"
    curl -fsSL -o .deps/zig.whl "$ZIG_WHEEL_URL"
    [ "$(sha256_of .deps/zig.whl)" = "$ZIG_WHEEL_SHA256" ] || { echo "Zig wheel: wrong SHA-256"; exit 1; }
    rm -rf .deps/zig .deps/zig-wheel
    python3 -c "import zipfile,sys; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])" .deps/zig.whl .deps/zig-wheel
    mv .deps/zig-wheel/ziglang .deps/zig
    chmod +x .deps/zig/zig
    rm -rf .deps/zig.whl .deps/zig-wheel
  fi
  echo "Zig: $("$ZIG" version) ($ZIG)"
  if [ ! -d vendor/icu/source ]; then
    echo "ICU 79.1: downloading"
    curl -fsSL -o .deps/icu.tgz "$ICU_URL"
    [ "$(sha256_of .deps/icu.tgz)" = "$ICU_SHA256" ] || { echo "ICU: wrong SHA-256"; exit 1; }
    tar xzf .deps/icu.tgz -C vendor
    rm .deps/icu.tgz
  fi
  echo "ICU: vendor/icu/source"
  if [ ! -e suites/test262/test262/package.json ]; then
    echo "test262: fetching the submodule"
    git -c core.autocrlf=false submodule update --init --checkout --depth 1 suites/test262/test262
  fi
  echo "test262: $(git -C suites/test262/test262 rev-parse --short HEAD)"
  if [ "$(git -C suites/typescript/TypeScript rev-parse HEAD 2>/dev/null)" != "$TS_COMMIT" ]; then
    echo "TypeScript: fetching the suite (about 330 MB)"
    rm -rf suites/typescript/TypeScript
    git init -q suites/typescript/TypeScript
    git -C suites/typescript/TypeScript config core.autocrlf false
    git -C suites/typescript/TypeScript remote add origin https://github.com/microsoft/TypeScript
    # shellcheck disable=SC2086
    git -C suites/typescript/TypeScript sparse-checkout set $TS_PATHS
    git -C suites/typescript/TypeScript fetch -q --depth 1 --filter=blob:none origin "$TS_COMMIT"
    git -C suites/typescript/TypeScript checkout -q FETCH_HEAD
  fi
  echo "TypeScript: $(git -C suites/typescript/TypeScript rev-parse --short HEAD)"
}

# Zig: the one on the PATH when it is the right version, otherwise the one in .deps
if command -v zig >/dev/null && [ "$(zig version 2>/dev/null)" = "$ZIG_VERSION" ]; then ZIG=$(command -v zig); else ZIG="$ROOT/.deps/zig/zig"; fi
ICU=-Dicu=vendor/icu/source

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
      *) note "unknown step: $s (steps: $STEPS)"; FAILED=$((FAILED + 1)) ;;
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
