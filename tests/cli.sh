#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Check the command line of osashcom: what it says for invalid arguments, what it
# prints for --version, and how it exits for devices it cannot use.
#
# Usage: tests/cli.sh /path/to/osashcom VERSION
exe=$1
version=$2
fails=0

check() {
        # check DESCRIPTION EXPECTED-STATUS PATTERN ARGUMENTS...
        desc=$1
        status=$2
        pattern=$3
        shift 3
        out=$("$exe" "$@" 2>&1)
        got=$?
        if [ "$got" != "$status" ] || ! printf '%s\n' "$out" | grep -q -- "$pattern"; then
                fails=$((fails + 1))
                echo "[FAIL] $desc: exit status $got, expected $status"
                printf '%s\n' "$out" | sed 's/^/         /'
        else
                echo "[ OK ] $desc"
        fi
}

# check_empty DESCRIPTION OUTPUT: the captured stream must be empty.
check_empty() {
        desc=$1

        if [ -n "$2" ]; then
                fails=$((fails + 1))
                echo "[FAIL] $desc"
                printf '%s\n' "$2" | sed 's/^/         /'
        else
                echo "[ OK ] $desc"
        fi
}

check "no argument" 2 "expected path to a device"
check "--help" 2 "^osashcom: --help: device path must be absolute" --help
check "--version" 0 "^osashcom $version"'$' --version
check "--version with an argument" 2 "too many arguments" --version /dev/null
check "relative path" 2 "^osashcom: ttyS1: device path must be absolute" ttyS1
check "too many arguments" 2 "too many arguments" /dev/null /dev/zero
check "missing device" 1 "Failed to open /nonexistent/osashcom" /nonexistent/osashcom
check "not a terminal" 1 "Failed to configure /dev/null" /dev/null

# The version and the usage go to stdout for --version only; the diagnostic and
# the usage for an invalid argument go to stderr.
check_empty "--version: nothing on stderr" "$("$exe" --version 2>&1 >/dev/null)"
check_empty "--help: nothing on stdout" "$("$exe" --help 2>/dev/null)"

echo "$fails checks failed"
exit $fails
