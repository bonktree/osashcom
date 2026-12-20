#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Check the header of the manual page: its version is that of the project,
# and its date is the one SOURCE_DATE_EPOCH gives, in UTC, or today's without
# the variable.
#
# Usage: tests/man.sh /path/to/manpage.py SOURCE RST2MAN VERSION
generator=$1
source=$2
rst2man=$3
version=$4
fails=0
out=$(mktemp) || exit 2
own=$out.own
trap 'rm -f "$out" "$own"' EXIT

# check_page DESCRIPTION DATE EPOCH [TZ]: with SOURCE_DATE_EPOCH=EPOCH, in the
# time zone TZ when one is given, the page is built and its .TH line names
# DATE.
check_page() {
        desc=$1
        date=$2
        epoch=$3
        tz=$4
        want=".TH \"osashcom\" \"8\" \"$date\" \"$version\" \"System Administration\""
        rm -f "$out"
        log=$(SOURCE_DATE_EPOCH=$epoch TZ=$tz "$generator" "$source" "$version" \
              "$rst2man" "$out" 2>&1)
        got=$?
        th=$(grep -m1 '^\.TH ' "$out" 2>/dev/null)
        if [ "$got" != 0 ] || [ "$th" != "$want" ]; then
                fails=$((fails + 1))
                echo "[FAIL] $desc: exit status $got, header: ${th:-none}"
                printf '%s\n' "$log" | sed 's/^/         /'
        else
                echo "[ OK ] $desc"
        fi
}

# check_refused DESCRIPTION EPOCH SOURCE: with SOURCE_DATE_EPOCH=EPOCH no page
# is built from SOURCE.
check_refused() {
        desc=$1
        epoch=$2
        src=$3
        rm -f "$out"
        log=$(SOURCE_DATE_EPOCH=$epoch "$generator" "$src" "$version" "$rst2man" "$out" 2>&1)
        got=$?
        if [ "$got" = 0 ] || [ -e "$out" ]; then
                fails=$((fails + 1))
                echo "[FAIL] $desc: exit status $got, a page was built"
                printf '%s\n' "$log" | sed 's/^/         /'
        else
                echo "[ OK ] $desc"
        fi
}

check_page 'SOURCE_DATE_EPOCH=0' 1970-01-01 0
check_page 'SOURCE_DATE_EPOCH=1000000000' 2001-09-09 1000000000
check_page '23:59:59 UTC is that day, 14 hours ahead of UTC' 2000-02-29 951868799 XXX-14
check_page '00:00:00 UTC is that day, 12 hours behind UTC' 2000-03-01 951868800 XXX+12
check_page 'SOURCE_DATE_EPOCH with blanks around it' 1970-01-02 ' 86400 '
check_page 'without SOURCE_DATE_EPOCH' "$(date -u +%Y-%m-%d)" ''

check_refused 'SOURCE_DATE_EPOCH that is not a number' yesterday "$source"
awk '/^:Manual group:/ {print; print ":Version: 0.0"; next} {print}' "$source" > "$own"
check_refused 'a source that names its own version' 0 "$own"

echo "$fails checks failed"
exit $fails
