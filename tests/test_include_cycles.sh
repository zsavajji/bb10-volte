#!/bin/sh
# Fails when source files, or the areas their names start with, include each other in a circle.
# A file is a .c/.h pair; its area is the part of its name before the first underscore.
cd "$(dirname "$0")/../src" || exit 1

# $1: sed expression that turns a file's base name into the unit to check.
find_cycles()
{
    for f in *.c *.h; do
        unit=$(echo "${f%.*}" | sed "$1")
        sed -n 's/^#include "\(.*\)\.h"$/\1/p' "$f" | sed "$1" | while read -r dep; do
            [ "$dep" = "$unit" ] || echo "$dep $unit"
        done
    done | sort -u | tsort 2>&1 >/dev/null
}

modules=$(find_cycles 's/x/x/')
areas=$(find_cycles 's/_.*//')

if [ -n "$modules$areas" ]; then
    [ -z "$modules" ] || { echo "include cycle between files:"; echo "$modules"; }
    [ -z "$areas" ] || { echo "include cycle between areas:"; echo "$areas"; }
    exit 1
fi
echo "no include cycles"
