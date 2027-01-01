#!/usr/bin/env bash

set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
SRC="$ROOT/templates_builder"
CC=${CC:-cc}
CFLAGS=${CFLAGS:--O2 -Wall -Wextra}

if [ "$#" -lt 2 ]; then
  echo "usage: $0 <build-dir> <target>... (targets: manuals, opnshelfstats, tealstats, all)" >&2
  exit 2
fi

BUILD=$1
shift
mkdir -p "$BUILD"

build_tt() {
  "$CC" $CFLAGS -o "$BUILD/tt" "$SRC/tt.c"
}

build_header() {
  "$BUILD/tt" "$ROOT/$1" > "$BUILD/$2"
}

build_manuals_headers() {
  build_header manuals/index.html.tt manuals_page.h
  build_header resume/archive/index.html.tt archive_page.h
  build_header patches/index.html.tt patches_page.h
  build_header WMP/index.html.tt wmp_page.h
  build_header articles/index.html.tt articles_page.h
  build_header screanshots/index.html.tt screenshots_page.h
  build_header tree/index.html.tt tree_page.h
  build_header rss.xml.tt rss_page.h
  build_header linux/syscall-table/index.html.tt syscalls_page.h
  build_header resources/freebsd/syscall-table/index.html.tt freebsd_syscalls_page.h
  build_header resources/openbsd/syscall-table/index.html.tt openbsd_page.h
}

build_opnshelfstats_headers() {
  build_header opnshelfstats/template.html.tt opnshelfstats_page.h
  build_header opnshelfstats/review_template.html.tt ops_review_page.h
}

build_tealstats_headers() {
  build_header tealstats/template.html.tt tealstats_page.h
  build_header tealstats/playlist_template.html.tt playlist_page.h
  build_header tealstats/review_template.html.tt teal_review_page.h
  build_header tealstats/log_template.html.tt teal_log_page.h
}

build_opnshelfstats() {
  build_opnshelfstats_headers
  "$CC" $CFLAGS -I"$SRC" -I"$BUILD" -o "$BUILD/opnshelfstats" \
    "$SRC/ops_main.c" "$SRC/ops_util.c" "$SRC/ops_json.c" "$SRC/ops_cache.c" \
    "$SRC/ops_net.c" "$SRC/ops_stats.c" "$SRC/ops_image.c" "$SRC/ops_render.c" \
    "$SRC/atproto.c" "$SRC/teal_http.c" "$SRC/teal_util.c" -lm -pthread
}

build_tealstats() {
  build_tealstats_headers
  "$CC" $CFLAGS -I"$SRC" -I"$BUILD" -o "$BUILD/tealstats" \
    "$SRC/teal_main.c" "$SRC/atproto.c" "$SRC/teal_util.c" "$SRC/teal_cache.c" "$SRC/teal_net.c" \
    "$SRC/teal_http.c" "$SRC/teal_media.c" "$SRC/teal_stats.c" "$SRC/teal_playlist.c" "$SRC/teal_export.c" "$SRC/teal_render.c" \
    "$SRC/ops_util.c" "$SRC/ops_json.c" "$SRC/ops_image.c" -lm -pthread
}

build_manuals() {
  build_manuals_headers
  "$CC" $CFLAGS -I"$SRC" -I"$BUILD" -o "$BUILD/manuals" "$SRC/manuals.c"
  "$CC" $CFLAGS -I"$SRC" -I"$BUILD" \
    '-DPAGE_HEADER="archive_page.h"' \
    '-DDEFAULT_DIR="resume/archive"' \
    -o "$BUILD/archive" "$SRC/manuals.c"
  "$CC" $CFLAGS -I"$SRC" -I"$BUILD" \
    '-DPAGE_HEADER="patches_page.h"' \
    '-DDEFAULT_DIR="patches"' \
    -o "$BUILD/patches" "$SRC/manuals.c"
  "$CC" $CFLAGS -I"$SRC" -I"$BUILD" \
    '-DPAGE_HEADER="wmp_page.h"' \
    '-DDEFAULT_DIR="WMP"' \
    -o "$BUILD/wmp" "$SRC/manuals.c"
  "$CC" $CFLAGS -I"$SRC" -I"$BUILD" \
    '-DPAGE_HEADER="articles_page.h"' \
    '-DDEFAULT_DIR="articles"' \
    -DLIST_DIRS \
    -o "$BUILD/articles" "$SRC/manuals.c"
  "$CC" $CFLAGS -I"$SRC" -I"$BUILD" \
    '-DPAGE_HEADER="screenshots_page.h"' \
    '-DDEFAULT_DIR="screanshots"' \
    -o "$BUILD/screenshots" "$SRC/manuals.c"
  "$CC" $CFLAGS -I"$SRC" -I"$BUILD" -o "$BUILD/tree" "$SRC/tree.c"
  "$CC" $CFLAGS -I"$SRC" -I"$BUILD" -o "$BUILD/rss" "$SRC/rss.c"
  "$CC" $CFLAGS -I"$SRC" -I"$BUILD" -o "$BUILD/syscall-table" "$SRC/syscall_table.c"
  "$CC" $CFLAGS -I"$SRC" -I"$BUILD" -o "$BUILD/freebsd-syscalls" "$SRC/freebsd_syscalls.c"
  "$CC" $CFLAGS -I"$SRC" -I"$BUILD" -o "$BUILD/openbsd-syscalls" "$SRC/openbsd_syscalls.c"
  build_opnshelfstats
}

build_tt

for target in "$@"; do
  case "$target" in
    manuals) build_manuals ;;
    opnshelfstats) build_opnshelfstats ;;
    tealstats) build_tealstats ;;
    all)
      build_manuals
      build_tealstats
      ;;
    *)
      echo "unknown target: $target" >&2
      exit 2
      ;;
  esac
done
