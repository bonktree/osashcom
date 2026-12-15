#!/bin/sh -e
# SPDX-License-Identifier: GPL-2.0-or-later
# Regenerate the re2c oracle for the banner scanner (IOW, a reference scanner)
# and compare it with the hand-written automaton on random streams.
# Needs re2c; not part of the build.
#
# The generated files go to BUILD-DIR.
#
# Usage: tests/banner/run.sh BUILD-DIR [iterations]
dir=$(dirname "$(readlink -f "$0")")
s="$dir/../.."
build=${1:?usage: tests/banner/run.sh BUILD-DIR [iterations]}
shift
mkdir -p "$build"
cd "$build"
re2c --no-generation-date -o banner-generated.c "$dir/banner.re"
"${CC:-cc}" -std=c99 -Wall -Wextra -I. -I"$s/daemon" -o fuzz-banner \
    "$dir/fuzz-banner.c" "$s/daemon/banner.c"
./fuzz-banner "$@"
