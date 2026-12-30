#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
SRC="$ROOT/templates_builder"
BUILD="$SRC/build"
CC=${CC:-cc}

mkdir -p "$BUILD"

# 1. Build the template compiler (tt).
"$CC" -O2 -Wall -Wextra -o "$BUILD/tt" "$SRC/tt.c"

# 2. Compile the templates into C headers of OUT() calls.
"$BUILD/tt" "$ROOT/manuals/index.html.tt" > "$BUILD/manuals_page.h"
"$BUILD/tt" "$ROOT/resume/archive/index.html.tt" > "$BUILD/archive_page.h"
"$BUILD/tt" "$ROOT/patches/index.html.tt" > "$BUILD/patches_page.h"
"$BUILD/tt" "$ROOT/WMP/index.html.tt" > "$BUILD/wmp_page.h"
"$BUILD/tt" "$ROOT/articles/index.html.tt" > "$BUILD/articles_page.h"
"$BUILD/tt" "$ROOT/screanshots/index.html.tt" > "$BUILD/screenshots_page.h"
"$BUILD/tt" "$ROOT/tree/index.html.tt" > "$BUILD/tree_page.h"
"$BUILD/tt" "$ROOT/rss.xml.tt" > "$BUILD/rss_page.h"
"$BUILD/tt" "$ROOT/linux/syscall-table/index.html.tt" > "$BUILD/syscalls_page.h"
"$BUILD/tt" "$ROOT/resources/freebsd/syscall-table/index.html.tt" > "$BUILD/freebsd_syscalls_page.h"
"$BUILD/tt" "$ROOT/resources/openbsd/syscall-table/index.html.tt" > "$BUILD/openbsd_page.h"
"$BUILD/tt" "$ROOT/opnshelfstats/template.html.tt" > "$BUILD/opnshelfstats_page.h"
"$BUILD/tt" "$ROOT/opnshelfstats/review_template.html.tt" > "$BUILD/ops_review_page.h"
"$BUILD/tt" "$ROOT/tealstats/template.html.tt" > "$BUILD/tealstats_page.h"
"$BUILD/tt" "$ROOT/tealstats/playlist_template.html.tt" > "$BUILD/playlist_page.h"
"$BUILD/tt" "$ROOT/tealstats/review_template.html.tt" > "$BUILD/teal_review_page.h"

# 3. Build the index generators.
"$CC" -O2 -Wall -Wextra -I"$BUILD" -o "$BUILD/manuals" "$SRC/manuals.c"
"$CC" -O2 -Wall -Wextra -I"$BUILD" \
  '-DPAGE_HEADER="archive_page.h"' \
  '-DDEFAULT_DIR="resume/archive"' \
  -o "$BUILD/archive" "$SRC/manuals.c"
"$CC" -O2 -Wall -Wextra -I"$BUILD" \
  '-DPAGE_HEADER="patches_page.h"' \
  '-DDEFAULT_DIR="patches"' \
  -o "$BUILD/patches" "$SRC/manuals.c"
"$CC" -O2 -Wall -Wextra -I"$BUILD" \
  '-DPAGE_HEADER="wmp_page.h"' \
  '-DDEFAULT_DIR="WMP"' \
  -o "$BUILD/wmp" "$SRC/manuals.c"
"$CC" -O2 -Wall -Wextra -I"$BUILD" \
  '-DPAGE_HEADER="articles_page.h"' \
  '-DDEFAULT_DIR="articles"' \
  -DLIST_DIRS \
  -o "$BUILD/articles" "$SRC/manuals.c"
"$CC" -O2 -Wall -Wextra -I"$BUILD" \
  '-DPAGE_HEADER="screenshots_page.h"' \
  '-DDEFAULT_DIR="screanshots"' \
  -o "$BUILD/screenshots" "$SRC/manuals.c"
"$CC" -O2 -Wall -Wextra -I"$BUILD" -o "$BUILD/tree" "$SRC/tree.c"
"$CC" -O2 -Wall -Wextra -I"$BUILD" -o "$BUILD/rss" "$SRC/rss.c"
"$CC" -O2 -Wall -Wextra -I"$BUILD" -o "$BUILD/syscall-table" "$SRC/syscall_table.c"
"$CC" -O2 -Wall -Wextra -I"$BUILD" -o "$BUILD/freebsd-syscalls" "$SRC/freebsd_syscalls.c"
"$CC" -O2 -Wall -Wextra -I"$BUILD" -o "$BUILD/openbsd-syscalls" "$SRC/openbsd_syscalls.c"
"$CC" -O2 -Wall -Wextra -I"$BUILD" -o "$BUILD/opnshelfstats" \
  "$SRC/ops_main.c" "$SRC/ops_util.c" "$SRC/ops_json.c" "$SRC/ops_cache.c" \
  "$SRC/ops_net.c" "$SRC/ops_stats.c" "$SRC/ops_image.c" "$SRC/ops_render.c" \
  "$SRC/atproto.c" "$SRC/teal_http.c" "$SRC/teal_util.c" -lm -pthread
"$CC" -O2 -Wall -Wextra -I"$SRC" -I"$BUILD" -o "$BUILD/tealstats" \
  "$SRC/teal_main.c" "$SRC/atproto.c" "$SRC/teal_util.c" "$SRC/teal_cache.c" "$SRC/teal_net.c" \
  "$SRC/teal_http.c" "$SRC/teal_media.c" "$SRC/teal_stats.c" "$SRC/teal_playlist.c" "$SRC/teal_render.c" \
  "$SRC/ops_util.c" "$SRC/ops_json.c" "$SRC/ops_image.c" -lm -pthread

# 4. Render the index pages from the repo root.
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
