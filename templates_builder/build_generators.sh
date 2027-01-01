#!/usr/bin/env bash

set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
SRC="$ROOT/templates_builder"
CC=${CC:-cc}
CFLAGS=${CFLAGS:--O2 -Wall -Wextra}

if [ "$#" -lt 2 ]; then
  echo "usage: $0 <build-dir> <target>... (targets: manuals, moviesStats, musicStats, all)" >&2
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

build_moviesStats_headers() {
  build_header moviesStats/template.html.tt moviesStats_page.h
  build_header moviesStats/review_template.html.tt moviesStats_review_page.h
}

build_musicStats_headers() {
  build_header musicStats/template.html.tt musicStats_page.h
  build_header musicStats/playlist_template.html.tt playlist_page.h
  build_header musicStats/review_template.html.tt musicStats_review_page.h
  build_header musicStats/log_template.html.tt musicStats_log_page.h
}

build_moviesStats() {
  build_moviesStats_headers
  "$CC" $CFLAGS -I"$SRC" -I"$BUILD" -o "$BUILD/moviesStats" \
    "$SRC/moviesStats_main.c" "$SRC/common_util.c" "$SRC/common_json.c" "$SRC/moviesStats_cache.c" \
    "$SRC/moviesStats_net.c" "$SRC/moviesStats_stats.c" "$SRC/common_image.c" "$SRC/moviesStats_render.c" \
    "$SRC/common_atproto.c" "$SRC/common_http.c" "$SRC/common_progress.c" -lm -pthread
}

build_musicStats() {
  build_musicStats_headers
  "$CC" $CFLAGS -I"$SRC" -I"$BUILD" -o "$BUILD/musicStats" \
    "$SRC/musicStats_main.c" "$SRC/common_atproto.c" "$SRC/musicStats_util.c" "$SRC/musicStats_cache.c" "$SRC/musicStats_net.c" \
    "$SRC/musicStats_media.c" "$SRC/musicStats_stats.c" "$SRC/musicStats_playlist.c" "$SRC/musicStats_export.c" "$SRC/musicStats_render.c" \
    "$SRC/common_util.c" "$SRC/common_json.c" "$SRC/common_image.c" "$SRC/common_http.c" "$SRC/common_progress.c" -lm -pthread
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
  build_moviesStats
}

build_tt

for target in "$@"; do
  case "$target" in
    manuals) build_manuals ;;
    moviesStats) build_moviesStats ;;
    musicStats) build_musicStats ;;
    all)
      build_manuals
      build_musicStats
      ;;
    *)
      echo "unknown target: $target" >&2
      exit 2
      ;;
  esac
done
