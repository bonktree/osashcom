#!/bin/sh
# Check that the ssh client tolerates the lines serial-sshd writes while waiting
# for a banner: the client's own banner is held back for HOLD seconds (default 9,
# longer than serial-sshd's idle interval), so at least one such line arrives
# before the server's version string. Expected output: several
# "kex_exchange_identification: banner line N: ..." debug lines, then
# "Remote protocol version 2.0", then DELAYED_BANNER_OK.
#
# Usage: contrib/tests/delayed-banner.sh [host] [port]      (env: VM=root@ocvm HOLD=9)
dir=$(dirname "$(readlink -f "$0")")
host=${1:-localhost}
port=${2:-2331}
HOLD=${HOLD:-9} HOST="$host" PORT="$port" timeout 60 ssh -v \
    -o ProxyCommand="python3 $dir/delay-proxy.py" \
    -o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
    -o ConnectTimeout=30 -o LogLevel=DEBUG1 "${VM:-root@ocvm}" 'echo DELAYED_BANNER_OK' 2>&1 |
    grep -e 'banner line' -e 'remote software version' -e 'DELAYED_BANNER_OK' \
         -e 'Connection closed' -e 'invalid' -e 'timed out'
