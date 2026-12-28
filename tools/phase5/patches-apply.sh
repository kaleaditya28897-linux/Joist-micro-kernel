#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# patches-apply.sh - apply patches to a directory, each once (Phase 7 step
# 8: the Hurd's io.defs, tools/phase5/hurd-patches/; never by hand).
#
# usage: tools/phase5/patches-apply.sh DIR PATCH...
#   Each PATCH (-p1, relative to DIR) is applied unless it is there
#   already, which is found by trying it in reverse: so a work directory
#   made before a patch existed gets it at its next build, and one that
#   has it is left alone.  A patch that neither applies nor is applied
#   already stops the build.  (The test holds for patches that do not
#   change the same lines: one stacked on another is not found "there
#   already" once the later one is applied.  glibc's own patches, which
#   are stacked, are applied in order to a fresh source by glibc-cross.sh.)
set -eu
[ $# -ge 1 ] || { echo "usage: $0 DIR PATCH..." >&2; exit 2; }
dir=$1; shift
for p in "$@"; do
    [ -f "$p" ] || continue
    p=$(cd "$(dirname "$p")" && pwd)/$(basename "$p")
    if command -v patch > /dev/null; then
        if (cd "$dir" && patch -p1 -R -s -f --dry-run < "$p") > /dev/null 2>&1; then
            echo "patches-apply: $(basename "$p"): there already"
        else
            (cd "$dir" && patch -p1 --quiet --no-backup-if-mismatch < "$p") ||
                { echo "patches-apply: FAILED in $dir: $p" >&2; exit 1; }
            echo "patches-apply: $(basename "$p"): applied"
        fi
    else
        # git apply where patch(1) isn't installed: the same result.
        if (cd "$dir" && git apply -p1 -R --check "$p") > /dev/null 2>&1; then
            echo "patches-apply: $(basename "$p"): there already"
        else
            (cd "$dir" && git apply -p1 "$p") ||
                { echo "patches-apply: FAILED in $dir: $p" >&2; exit 1; }
            echo "patches-apply: $(basename "$p"): applied"
        fi
    fi
done
