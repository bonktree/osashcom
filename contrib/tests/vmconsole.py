#!/usr/bin/python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run shell commands in the VM's root shell, which VirtualBox exposes on
localhost:2330, or copy a file there when the serial link is down.

    vmconsole.py [--host H] [--port P] [--timeout T] 'command' ['command' ...]
    vmconsole.py --put LOCAL REMOTE

Prints each command's output and exit status. The shell is logged in as root
when a login prompt shows up (the VM asks no password).
"""
import argparse
import base64
import hashlib
import re
import socket
import sys
import time

CHUNK = 1000


class Console:
    def __init__(self, host, port):
        self.sock = socket.create_connection((host, port), timeout=10)
        self.sock.settimeout(0.25)
        self.seen = b''

    def read_some(self, seconds):
        end = time.time() + seconds
        data = b''
        while time.time() < end:
            try:
                chunk = self.sock.recv(65536)
            except OSError:
                continue
            if not chunk:
                break
            data += chunk
        self.seen += data
        return data

    def wait_for(self, patterns, seconds):
        end = time.time() + seconds
        while True:
            for pattern in patterns:
                if pattern in self.seen:
                    return pattern
            if time.time() >= end:
                return None
            self.read_some(0.25)

    def send(self, text):
        self.sock.sendall(text.encode())

    def run(self, command, timeout=60.0):
        """Run one command; returns its output without the command echo and its status."""
        self.seen = b''
        self.send(command + '; echo "__RC=$?__"\n')
        self.wait_for([b'__RC='], timeout)
        self.read_some(0.3)
        text = self.seen.decode('utf-8', 'replace').replace('\r', '')
        status = None
        markers = re.findall(r'__RC=(\d+)__', text)
        if markers:
            status = int(markers[-1])
            text = text[:text.rfind('__RC=')]
        lines = [line for line in text.split('\n')
                 if line.strip() and not line.startswith('__') and command not in line]
        return lines, status


def login(host, port):
    con = Console(host, port)
    con.send('\n')
    if con.wait_for([b'login:'], 3) is not None:
        con.send('root\n')
        con.wait_for([b'#', b'$'], 10)
    else:
        con.read_some(1)
    return con


def put(local, remote, timeout, host='localhost', port=2330):
    with open(local, 'rb') as f:
        data = base64.b64encode(f.read()).decode()

    con = login(host, port)
    con.run('stty -echo; rm -f %s %s.b64' % (remote, remote), timeout)
    try:
        for offset in range(0, len(data), CHUNK):
            con.seen = b''
            con.send("printf '%%s' '%s' >> %s.b64; echo @@\n" % (data[offset:offset + CHUNK], remote))
            if con.wait_for([b'@@'], 30) is None:
                print('chunk at %d was not acknowledged' % offset, file=sys.stderr)
                return 1
        lines, status = con.run('base64 -d %s.b64 > %s && chmod 755 %s && rm -f %s.b64 && sha1sum %s'
                                % (remote, remote, remote, remote, remote), timeout)
    finally:
        con.run('stty echo', timeout)
    print('\n'.join(lines))
    with open(local, 'rb') as f:
        digest = hashlib.sha1(f.read()).hexdigest()
    return 0 if any(line.startswith(digest) for line in lines) else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--host', default='localhost')
    parser.add_argument('--port', type=int, default=2330)
    parser.add_argument('--timeout', type=float, default=60.0)
    parser.add_argument('--put', nargs=2, metavar=('LOCAL', 'REMOTE'), help='copy a file to the VM')
    parser.add_argument('commands', nargs='*')
    args = parser.parse_args()

    if args.put:
        return put(args.put[0], args.put[1], args.timeout, args.host, args.port)

    con = login(args.host, args.port)
    failed = False
    for command in args.commands:
        lines, status = con.run(command, args.timeout)
        print('$ ' + command)
        for line in lines:
            print('  ' + line)
        print('  (exit %s)' % status)
        if status != 0:
            failed = True

    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
