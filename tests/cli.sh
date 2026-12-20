#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Check the command line of osashcom: what it says for invalid arguments, what it
# prints for --version and --help, how `--` hands the rest to sshd, and how it
# exits for devices it cannot use.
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
check "--version" 0 "^osashcom $version"'$' --version
check "--version with an argument" 2 "too many arguments" --version /dev/null
check "--help" 0 "^osashcom $version"'$' --help
check "--help with an argument" 2 "too many arguments" --help /dev/null
check "relative path" 2 "^osashcom: ttyS1: device path must be absolute" ttyS1
check "a second word where -- belongs" 2 "too many arguments" /dev/null -oLogLevel=DEBUG3
check "-- without a device" 2 "expected path to a device" -- /dev/null
check "-- and nothing behind it" 2 "expected sshd's command line behind --" /dev/null --
check "an executable behind --" 1 "Failed to configure /dev/null" /dev/null -- sshd
check "a command line behind --" 1 "Failed to configure /dev/null" \
        /dev/null -- sshd -oLogLevel=DEBUG3
# 64 words may follow --; the 65th is refused.
set --
for word in $(seq 1 65); do
        set -- "$@" "word$word"
done
check "too many words behind --" 2 "no more than 64 words may follow --" /dev/null -- "$@"
check "missing device" 1 "Failed to open /nonexistent/osashcom" /nonexistent/osashcom
check "not a terminal" 1 "Failed to configure /dev/null" /dev/null

# The version and the usage go to stdout for --version and --help; the
# diagnostic and the usage for an invalid argument go to stderr.
check_empty "--version: nothing on stderr" "$("$exe" --version 2>&1 >/dev/null)"
check_empty "--help: nothing on stderr" "$("$exe" --help 2>&1 >/dev/null)"

echo "$fails checks failed"
exit $fails
