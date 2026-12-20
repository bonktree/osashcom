#!/usr/bin/python3
"""Stress tests for osashcom (guest) together with vbox-comconn (host).

Every test opens real ssh sessions to the VM through the serial port, i.e. through
the same path a user takes. Nothing on the VM is changed except for temporary
files under /tmp (removed at the end) and, with --load, a CPU hog that is stopped
again.

    python3 contrib/tests/stress.py                 # full run, about 3 minutes
    python3 contrib/tests/stress.py --quick         # smaller payloads and counts
    python3 contrib/tests/stress.py --load          # also load the guest CPU
    python3 contrib/tests/stress.py tests...        # run only the named tests

Tests that need a reboot or a stopped service are described in doc/testing.rst
and are not part of this runner.
"""
import argparse
import base64
import hashlib
import os
import random
import signal
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
COMCONN = os.path.join(ROOT, 'contrib', 'vbox-comconn')
SSH_OPTIONS = ['-o', 'BatchMode=yes', '-o', 'StrictHostKeyChecking=no',
               '-o', 'UserKnownHostsFile=/dev/null', '-o', 'ConnectTimeout=10',
               '-o', 'LogLevel=ERROR']

args = None
results = []


def ssh_base(extra_connector=(), extra_ssh=()):
    command = ['ssh', '-o', 'ProxyCommand=%s %s %s %s' % (COMCONN, args.host, args.port,
                                                         ' '.join(extra_connector))]
    return command + SSH_OPTIONS + list(extra_ssh) + [args.ssh_target]


def run(command, **kwargs):
    return subprocess.run(ssh_base() + [command], capture_output=True, text=True,
                          timeout=args.timeout, **kwargs)


def remote_uart_overruns():
    """Number of characters the guest dropped on the serial port (buffer overruns)."""
    command = ('n=$(grep "^%d:" /proc/tty/driver/serial | tr " " "\\n" | grep "^bo:" | cut -d: -f2); '
               'echo ${n:-0}' % args.uart)
    out = run(command).stdout.strip().split('\n')
    return int(out[-1]) if out and out[-1].isdigit() else None


def record(name, ok, detail):
    results.append((name, ok))
    print('[ %s ] %-14s %s' % (' OK ' if ok else 'FAIL', name, detail), flush=True)


def random_bytes(size):
    return os.urandom(size)


def sha1(data):
    return hashlib.sha1(data).hexdigest()


def test_sessions(count, gap, label='sessions'):
    ok = 0
    longest = 0.0
    for i in range(count):
        start = time.time()
        result = run('echo OK%d' % i)
        longest = max(longest, time.time() - start)
        ok += result.returncode == 0 and result.stdout.strip() == 'OK%d' % i
        time.sleep(gap)
    record(label, ok == count, '%d of %d sessions succeeded, slowest %.1f s' % (ok, count, longest))


def test_kill_reconnect():
    worst = 0.0
    ok = True
    for attempt in range(3):
        victim = subprocess.Popen(ssh_base() + ['sleep 60'], stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL, start_new_session=True)
        time.sleep(2)
        os.killpg(victim.pid, signal.SIGKILL)
        victim.wait()
        start = time.time()
        result = run('echo AFTER_KILL')
        elapsed = time.time() - start
        worst = max(worst, elapsed)
        ok = ok and result.returncode == 0 and result.stdout.strip() == 'AFTER_KILL'
    record('kill-reconnect', ok, 'new client right after SIGKILL of ssh and its proxy: ok, slowest %.1f s' % worst)


def test_kill_ssh_only():
    worst = 0.0
    ok = True
    for attempt in range(3):
        victim = subprocess.Popen(ssh_base() + ['sleep 60'], stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL)
        time.sleep(2)
        victim.kill()
        victim.wait()
        start = time.time()
        result = run('echo AFTER_SSH_KILL')
        worst = max(worst, time.time() - start)
        ok = ok and result.returncode == 0 and result.stdout.strip() == 'AFTER_SSH_KILL'
    time.sleep(1)
    left = subprocess.run(['pgrep', '-fc', 'vbox-comconn %s %s' % (args.host, args.port)],
                          capture_output=True, text=True).stdout.strip()
    record('kill-ssh-only', ok and left == '0',
           'ssh killed, connector left behind: retry ok, slowest %.1f s, connectors left: %s' % (worst, left or '0'))


def test_concurrent():
    first = subprocess.Popen(ssh_base() + ['sleep 5; echo FIRST'], stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, text=True)
    time.sleep(2)
    start = time.time()
    second = run('echo SECOND')
    elapsed = time.time() - start
    out, _ = first.communicate(timeout=args.timeout)
    third = run('echo THIRD')
    ok = second.returncode != 0 and elapsed < 4 and 'FIRST' in out and third.stdout.strip() == 'THIRD'
    record('concurrent', ok, 'second client refused in %.1f s while the first finished normally' % elapsed)


def transfer_upload(size):
    payload = base64.b64encode(random_bytes(size)).decode()
    start = time.time()
    result = subprocess.run(ssh_base() + ['base64 -d | sha1sum'], input=payload + '\n',
                            capture_output=True, text=True, timeout=args.timeout)
    elapsed = time.time() - start
    digest = result.stdout.split()[0] if result.stdout.split() else '-'
    return digest == sha1(base64.b64decode(payload)), size / elapsed / 1024


def transfer_download(size):
    result = subprocess.run(ssh_base() + ['head -c %d /dev/urandom > /tmp/stress.bin; sha1sum /tmp/stress.bin '
                                          '| cut -c1-40; base64 -w0 /tmp/stress.bin; rm -f /tmp/stress.bin' % size],
                            capture_output=True, text=True, timeout=args.timeout)
    lines = result.stdout.strip().split('\n')
    try:
        data = base64.b64decode(lines[1], validate=True)
    except (IndexError, ValueError):
        return False, 0.0
    return len(data) == size and sha1(data) == lines[0], len(data) / 1024


def test_transfer(size, label='transfer'):
    before = remote_uart_overruns()
    up_ok, up_rate = transfer_upload(size)
    start = time.time()
    down_ok, down_kib = transfer_download(size)
    down_rate = down_kib / (time.time() - start)
    after = remote_uart_overruns()
    dropped = None if before is None or after is None else after - before
    ok = up_ok and down_ok and dropped in (None, 0)
    record(label, ok, 'upload %d KB: sha1 %s (%.0f KB/s), download: sha1 %s (%.0f KB/s), dropped chars in guest: %s'
           % (size // 1024, 'OK' if up_ok else 'BAD', up_rate, 'OK' if down_ok else 'BAD', down_rate,
              'n/a' if dropped is None else dropped))


def test_pty():
    result = subprocess.run(ssh_base(extra_ssh=['-tt']) + ['tty; echo TERM=$TERM'],
                            capture_output=True, text=True, timeout=args.timeout)
    ok = result.returncode == 0 and '/dev/pts/' in result.stdout
    record('pty', ok, 'terminal session: %s' % result.stdout.replace('\r', '').strip().replace('\n', ' '))


def test_storm():
    clients = []
    for i in range(6):
        clients.append(subprocess.Popen(ssh_base() + ['echo STORM%d' % i], stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE, text=True))
        time.sleep(0.25)
    outputs = [client.communicate(timeout=args.timeout)[0].strip() for client in clients]
    after = run('echo AFTER_STORM')
    ok = any(outputs) and after.stdout.strip() == 'AFTER_STORM'
    record('storm', ok, 'six clients 0.25 s apart: %s succeeded (a client is refused while the previous '
                        'session is still running), service usable afterwards'
           % '/'.join(o or 'x' for o in outputs))


def test_soak(count):
    failures = 0
    before = remote_uart_overruns()
    start = time.time()
    for i in range(count):
        kind = i % 4
        if kind == 0:
            command, expected = 'echo S%d' % i, 'S%d' % i
        elif kind == 1:
            command, expected = 'head -c 20000 /dev/urandom | base64 -w0', None
        elif kind == 2:
            command, expected = 'stty -a >/dev/null; echo P%d' % i, 'P%d' % i
        else:
            command, expected = 'journalctl -u %s@%s -n 5 --no-pager -q' % (args.unit, args.device), None
        extra = ['-tt'] if kind == 2 else []
        result = subprocess.run(ssh_base(extra_ssh=extra) + [command], capture_output=True, text=True,
                                timeout=args.timeout)
        ok = result.returncode == 0 and (expected is None or expected in result.stdout)
        if kind == 1:
            ok = ok and len(result.stdout.strip()) > 26000
        failures += not ok
        time.sleep(random.uniform(0, 1.0))
    after = remote_uart_overruns()
    dropped = None if before is None or after is None else after - before
    record('soak', failures == 0 and dropped in (None, 0),
           '%d mixed sessions in %.0f s: failures=%d, dropped chars in guest: %s'
           % (count, time.time() - start, failures, 'n/a' if dropped is None else dropped))


def test_rekey():
    size = 400000
    payload = base64.b64encode(random_bytes(size)).decode()
    result = subprocess.run(ssh_base(extra_ssh=['-o', 'RekeyLimit=32k']) + ['base64 -d | sha1sum'],
                            input=payload + '\n', capture_output=True, text=True, timeout=args.timeout)
    up_ok = result.stdout.split()[0] == sha1(base64.b64decode(payload))
    result = subprocess.run(ssh_base(extra_ssh=['-o', 'RekeyLimit=32k']) +
                            ['head -c %d /dev/urandom > /tmp/stress.bin; sha1sum /tmp/stress.bin | cut -c1-40; '
                             'base64 -w0 /tmp/stress.bin; rm -f /tmp/stress.bin' % size],
                            capture_output=True, text=True, timeout=args.timeout)
    lines = result.stdout.strip().split('\n')
    try:
        down_ok = sha1(base64.b64decode(lines[1], validate=True)) == lines[0]
    except (IndexError, ValueError):
        down_ok = False
    record('rekey', up_ok and down_ok, '400 KB up and down with RekeyLimit=32k: sha1 %s / %s'
           % ('OK' if up_ok else 'BAD', 'OK' if down_ok else 'BAD'))


def test_multiplex():
    control = '/tmp/stress-control-%d' % os.getpid()
    master = subprocess.run(ssh_base(extra_ssh=['-o', 'ControlMaster=yes', '-o', 'ControlPath=' + control,
                                                '-o', 'ControlPersist=5', '-fN']) + [],
                            capture_output=True, text=True, timeout=args.timeout)
    if master.returncode != 0:
        record('multiplex', False, 'could not establish the master connection')
        return
    channels = []
    for i in range(4):
        channels.append(subprocess.Popen(
            ['ssh', '-o', 'ControlPath=' + control, '-o', 'BatchMode=yes', args.ssh_target,
             'f=/tmp/stress-mux-%d.bin; head -c %d /dev/urandom > $f; sha1sum $f | cut -c1-40; '
             'base64 -w0 $f; rm -f $f' % (i, 80000 + 1000 * i)],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True))
    ok = 0
    for i, channel in enumerate(channels):
        out, _ = channel.communicate(timeout=args.timeout)
        lines = out.strip().split('\n')
        try:
            data = base64.b64decode(lines[1], validate=True)
            ok += len(data) == 80000 + 1000 * i and sha1(data) == lines[0]
        except (IndexError, ValueError):
            pass
    subprocess.run(['ssh', '-O', 'exit', '-o', 'ControlPath=' + control, args.ssh_target], capture_output=True)
    record('multiplex', ok == 4, '%d of 4 concurrent channels over one serial connection carried intact payloads' % ok)


def test_junk():
    # The garbage must hit the port while no session is active, so it is written by a
    # detached job three seconds after the session that schedules it has ended.
    journal = ('journalctl -u %s@%s --no-pager -o cat | grep -c "client detected, sshd started"'
               % (args.unit, args.device))
    before = run(journal + '; setsid sh -c "sleep 3; printf \'junk\\nnotssh\\\\x01\\n\' > /dev/ttyS%d" '
                 '>/dev/null 2>&1 &' % args.uart).stdout.strip().split('\n')[-1]
    time.sleep(5)
    after = run(journal).stdout.strip().split('\n')[-1]
    ok = before.isdigit() and after.isdigit() and int(after) == int(before) + 1
    record('junk', ok, 'garbage written to the idle port from inside the VM: sessions started by it: %s'
           % ('0' if ok else 'unknown (%s -> %s)' % (before, after)))


def test_keepalive():
    start = time.time()
    try:
        peer = socket.create_connection((args.host, int(args.port)), timeout=5)
        peer.settimeout(12)
        seen = b''
        # Read the whole line and let the serial server finish sending it before
        # closing: a client that hangs up while the port is still transmitting to
        # it can take VirtualBox's serial backend down for good (README.rst).
        while b'waiting for SSH version 2+' not in seen or not seen.endswith(b'\r\n'):
            data = peer.recv(4096)
            if not data:
                break
            seen += data
        time.sleep(0.3)
        peer.close()
    except OSError:
        seen = b''
    record('keepalive', b'waiting for SSH version 2+' in seen,
           'idle message seen by a plain TCP client after %.1f s' % (time.time() - start))
    if b'waiting for SSH version 2+' in seen:
        time.sleep(0.5)
        record('keepalive+ssh', run('echo AFTER_RAW_CLIENT').stdout.strip() == 'AFTER_RAW_CLIENT',
               'ssh works right after the plain TCP client disconnected')


def test_load(size):
    run('printf "#!/bin/sh\\nwhile :; do :; done\\n" > /tmp/stress-hog.sh; chmod +x /tmp/stress-hog.sh; '
        'setsid nohup /tmp/stress-hog.sh >/dev/null 2>&1 & sleep 1; echo started')
    try:
        before = remote_uart_overruns()
        up_ok, up_rate = transfer_upload(size)
        after = remote_uart_overruns()
        dropped = None if before is None or after is None else after - before
        record('load', up_ok and dropped in (None, 0),
               'upload %d KB with the guest CPU saturated: sha1 %s (%.0f KB/s), dropped chars: %s'
               % (size // 1024, 'OK' if up_ok else 'BAD', up_rate, 'n/a' if dropped is None else dropped))
    finally:
        run('pkill -x stress-hog.sh; sleep 0.5; rm -f /tmp/stress-hog.sh; echo stopped')


def main():
    global args
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--host', default='localhost', help='host of the serial TCP server (default: localhost)')
    parser.add_argument('--port', default='2331', help='TCP port of the serial port (default: 2331)')
    parser.add_argument('--ssh-target', required=True, help='ssh destination, for example root@vm')
    parser.add_argument('--device', default='ttyS1', help='serial device the service runs on (default: ttyS1)')
    parser.add_argument('--unit', default='osashcom',
                        help='systemd unit the daemon runs as, the device left off (default: osashcom)')
    parser.add_argument('--uart', type=int, default=1, help='UART index of that device in /proc/tty/driver/serial')
    parser.add_argument('--timeout', type=float, default=300.0, help='per-command timeout in seconds')
    parser.add_argument('--quick', action='store_true', help='smaller payloads and fewer sessions')
    parser.add_argument('--load', action='store_true', help='also run the transfer test with the guest CPU saturated')
    parser.add_argument('tests', nargs='*', help='tests to run (default: all)')
    args = parser.parse_args()

    size = 300000 if args.quick else 1000000
    count = 8 if args.quick else 20
    selected = args.tests or ['sessions', 'kill-reconnect', 'kill-ssh-only', 'concurrent', 'transfer', 'pty',
                              'storm', 'soak', 'rekey', 'multiplex', 'junk', 'keepalive'] + (['load'] if args.load else [])
    for name in selected:
        started = time.time()
        if name == 'sessions':
            test_sessions(count, 0.1)
            test_sessions(max(2, count // 2), 0.0, 'sessions-nogap')
        elif name == 'kill-reconnect':
            test_kill_reconnect()
        elif name == 'kill-ssh-only':
            test_kill_ssh_only()
        elif name == 'concurrent':
            test_concurrent()
        elif name == 'transfer':
            test_transfer(size)
        elif name == 'pty':
            test_pty()
        elif name == 'storm':
            test_storm()
        elif name == 'soak':
            test_soak(12 if args.quick else 40)
        elif name == 'rekey':
            test_rekey()
        elif name == 'multiplex':
            test_multiplex()
        elif name == 'junk':
            test_junk()
        elif name == 'keepalive':
            test_keepalive()
        elif name == 'load':
            test_load(size)
        else:
            print('unknown test: %s' % name, file=sys.stderr)
            return 2
        print('          (%s took %.0f s)' % (name, time.time() - started), flush=True)

    failed = [name for name, ok in results if not ok]
    print('\n%d checks, %d failed%s' % (len(results), len(failed), (': ' + ', '.join(failed)) if failed else ''))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
