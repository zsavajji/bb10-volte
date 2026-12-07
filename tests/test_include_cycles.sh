#!/bin/sh
# Fails when source files include each other in a circle. A module is a .c/.h pair.
cd "$(dirname "$0")/../src" || exit 1

cycles=$(for f in *.c *.h; do
    module=${f%.*}
    sed -n 's/^#include "\(.*\)\.h"$/\1/p' "$f" | while read -r dep; do
        [ "$dep" = "$module" ] || echo "$dep $module"
    done
done | sort -u | tsort 2>&1 >/dev/null)

if [ -n "$cycles" ]; then
    echo "include cycle:"
    echo "$cycles"
    exit 1
fi
echo "no include cycles"
