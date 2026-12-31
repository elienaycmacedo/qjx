#!/bin/sh
# Runs `zig build` with Zig 0.17.1: the zig on the PATH when it is that version, otherwise one
# downloaded once to output/tmp/ (the PyPI wheel of Zig, checked by its SHA-256). The arguments
# go to zig build as they are:
#
#   ./build.sh                  qjts, qjtx and wirch, into output/bin/
#   ./build.sh test             every test suite, with a log in output/log/
#   ./build.sh test -- engine   some of them (see build.zig for the steps)
#
# The download needs curl, sha256sum and one of unzip, python3 or bsdtar.
set -eu
cd "$(dirname "$0")"

ZIG_VERSION=0.17.1
case "$(uname -s)-$(uname -m)" in
  Linux-x86_64)
    URL=https://files.pythonhosted.org/packages/59/e3/2a34676370a11c36b7cd04ffb2439c1089c0530cf4b01408c77cf7f8d9c3/ziglang-0.17.1-py3-none-manylinux_2_12_x86_64.manylinux2010_x86_64.musllinux_1_1_x86_64.whl
    SHA256=ea6cc5d87b033cf0aedfbc8f9549a908cae6c50ac31f1698188fa48a74524b54 ;;
  *) URL= ;;
esac

if command -v zig >/dev/null 2>&1 && [ "$(zig version 2>/dev/null)" = "$ZIG_VERSION" ]; then
  ZIG=zig
else
  DIR=output/tmp/zig-$ZIG_VERSION
  ZIG=$DIR/ziglang/zig
  if [ ! -x "$ZIG" ]; then
    if [ -z "$URL" ]; then
      echo "build.sh: put Zig $ZIG_VERSION on the PATH (there is no download for $(uname -s) $(uname -m) here)" >&2
      exit 1
    fi
    echo "build.sh: downloading Zig $ZIG_VERSION to $DIR"
    mkdir -p "$DIR"
    WHEEL=$DIR/zig.whl
    curl -fsSL --retry 3 -o "$WHEEL.part" "$URL"
    if [ "$(sha256sum "$WHEEL.part" | cut -d' ' -f1)" != "$SHA256" ]; then
      echo "build.sh: the Zig download has the wrong SHA-256" >&2
      rm -f "$WHEEL.part"
      exit 1
    fi
    mv "$WHEEL.part" "$WHEEL"
    if command -v unzip >/dev/null 2>&1; then unzip -q -o "$WHEEL" -d "$DIR"
    elif command -v python3 >/dev/null 2>&1; then python3 -m zipfile -e "$WHEEL" "$DIR"
    else bsdtar -xf "$WHEEL" -C "$DIR"; fi
    chmod +x "$ZIG"
    rm -f "$WHEEL"
  fi
fi

export WIRCH_ZIG="$ZIG" # for suites/run.js
exec "$ZIG" build "$@"
