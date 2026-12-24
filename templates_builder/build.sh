#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
SRC="$ROOT/src_build"
BUILD="$SRC/build"
CC=${CC:-cc}

mkdir -p "$BUILD"

# 1. Build the template compiler (tt).
"$CC" -O2 -Wall -Wextra -o "$BUILD/tt" "$SRC/tt.c"

# 2. Compile the template into a C header of OUT() calls.
"$BUILD/tt" "$ROOT/manuals/index.html.tt" > "$BUILD/manuals_page.h"

# 3. Build the manuals index generator.
"$CC" -O2 -Wall -Wextra -I"$BUILD" -o "$BUILD/manuals" "$SRC/manuals.c"

# 4. Render manuals/index.html.
"$BUILD/manuals" "$ROOT/manuals"
