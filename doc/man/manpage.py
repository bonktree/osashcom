#!/usr/bin/python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Build a manual page from its reStructuredText source, with the version and
the date the build gives them.

    manpage.py SOURCE VERSION RST2MAN OUTPUT

The docinfo of SOURCE names neither a version nor a date: both are added
here, in front of its first field. VERSION is the project's. The date is the
day SOURCE_DATE_EPOCH names, in UTC, as reproducible builds fix it for a
build; without the variable it is today.

The result goes through RST2MAN, the rst2man of docutils, in strict mode, to
OUTPUT, which is "-" for standard output.
"""
import os
import subprocess
import sys
import time


def main():
    if len(sys.argv) != 5:
        sys.stderr.write(__doc__)
        return 2
    source, version, rst2man, output = sys.argv[1:]

    epoch = os.environ.get('SOURCE_DATE_EPOCH', '').strip()
    try:
        when = time.gmtime(int(epoch) if epoch else time.time())
    except (OSError, OverflowError, ValueError):
        sys.exit('SOURCE_DATE_EPOCH: expected a number of seconds, got %r' % epoch)
    date = time.strftime('%Y-%m-%d', when)

    with open(source) as f:
        lines = f.read().split('\n')

    if any(line.startswith((':Version:', ':Date:')) for line in lines):
        sys.exit('%s: names a version or a date; the build is to provide both' % source)
    for n, line in enumerate(lines):
        if line.startswith(':'):
            lines[n:n] = [':Version: ' + version, ':Date: ' + date]
            break
    else:
        sys.exit('%s: has no docinfo to add the version and the date to' % source)

    result = subprocess.run([rst2man, '--strict', '-', output],
                            input='\n'.join(lines), text=True)

    return result.returncode


if __name__ == '__main__':
    sys.exit(main())
