#!/bin/bash
# Fills the ogles2-m9-1 package directory ($1): where the binner keeps its
# tile state (ogles2's GitHub issue 7), m9_tilestate. Called by
# ../build_package.sh. LIB=<a library>: that one instead of the one built here.
set -eu
PKG=$1
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
B=${B:-$HOME/ogles2-build-pi3/m68k-sync}
make -C "$REPO" -j8 B="$B" EXTRA_CFLAGS=-DOGLES2_LOG_SYNC > /dev/null
make -C "$REPO" B="$B" test-v3dp > /dev/null
mkdir -p "$PKG/bin/libs" "$PKG/libs"
cp "${LIB:-$B/ogles2.library}" "$PKG/libs/ogles2.library"
cp "${LIB:-$B/ogles2.library}" "$PKG/bin/libs/ogles2.library" # OGLES2Open: before an older installed one
cp "$B/tests/m9_tilestate" "$PKG/bin/"
cp "$B"/v3dp/*.v3dp "$PKG/bin/"
