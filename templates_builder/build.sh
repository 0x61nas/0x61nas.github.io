#!/usr/bin/env bash

set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
SRC="$ROOT/templates_builder"
BUILD="$SRC/build"
mkdir -p "$BUILD"

# 1. Build the template compiler and all generators.
sh "$SRC/build_generators.sh" "$BUILD" all

# 2. Render the index pages from the repo root.
cd "$ROOT"
"$BUILD/manuals" "$ROOT/manuals"
"$BUILD/archive" "$ROOT/resume/archive"
"$BUILD/patches" "$ROOT/patches"
"$BUILD/wmp" "$ROOT/WMP"
"$BUILD/articles" "$ROOT/articles"
"$BUILD/screenshots" "$ROOT/screanshots"
"$BUILD/rss" "$ROOT"
"$BUILD/tree" "$ROOT"
"$BUILD/syscall-table" "$ROOT/linux/syscall-table"
if [ -f "$ROOT/resources/freebsd/syscall-table/syscalls.master" ]; then
  "$BUILD/freebsd-syscalls" "$ROOT/resources/freebsd/syscall-table"
fi
if [ -f "$ROOT/resources/openbsd/syscall-table/syscalls.master" ]; then
  "$BUILD/openbsd-syscalls" "$ROOT/resources/openbsd/syscall-table"
fi
