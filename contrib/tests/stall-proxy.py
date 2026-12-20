#!/usr/bin/python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""ssh ProxyCommand for tests: connect to the serial TCP server at once and
forward what goes to the VM as it comes, but stop reading from the server
once STALL_AFTER bytes (default 65536) have arrived.

Used to stop osashcom while the serial port cannot take data and the broker
holds some of it (doc/testing.rst). Like contrib/vbox-comconn, it shapes what
goes to the VM, ignores the SIGHUP that ssh sends it and lets what is in
flight through after ssh is gone.

    SIGUSR1    read again, RESUME bytes every GAP seconds (RESUME=BURST:GAP;
               the default 0:0 reads everything)
    SIGUSR2    read everything.

After a signal, the connector leaves once a complete idle line of the broker
has arrived: by then the old session is over, the new instance is up and the
guest is through transmitting, so closing the connection is safe for
VirtualBox's serial backend. PIDFILE gets the pid, LOG a line per event.

    PIDFILE=/tmp/stall.pid LOG=/tmp/stall.log ssh -o \\
        ProxyCommand='python3 contrib/tests/stall-proxy.py' root@ocvm ...
"""
import os
import select
from signal import signal, SIGHUP, SIGPIPE, SIGUSR1, SIGUSR2, SIG_IGN
import socket
import sys
import time

HOST = os.environ.get('HOST', 'localhost')
PORT = int(os.environ.get('PORT', '2331'))
STALL_AFTER = int(os.environ.get('STALL_AFTER', '65536'))
RESUME = tuple(float(x) for x in os.environ.get('RESUME', '0:0').split(':'))
RCVBUF = int(os.environ.get('RCVBUF', '16384'))
PIDFILE = os.environ.get('PIDFILE')
LOG = os.environ.get('LOG')

# What goes to the VM: like vbox-comconn, up to BURST bytes at full speed,
# then RATE bytes per second (the emulated UART drops input above that).
RATE = 196608
BURST = 16384
MIN_CHUNK = 2048
IDLE_LINE = b'banner.\r\n'

log = open(LOG, 'a', buffering=1) if LOG else None
if PIDFILE:
    with open(PIDFILE, 'w') as f:
        f.write(str(os.getpid()))

signal(SIGHUP, SIG_IGN)
signal(SIGPIPE, SIG_IGN)

stalled = False
resumed = False
finishing = False
last_data = time.monotonic()
tail = b''


def say(text):
    if log:
        log.write('%.3f %s\n' % (time.time(), text))


def on_usr1(*_):
    global resumed, last_data, tail
    resumed = True
    last_data = time.monotonic()
    tail = b''
    say('SIGUSR1: reading again')


def on_usr2(*_):
    global finishing, resumed, last_data, tail
    finishing = resumed = True
    last_data = time.monotonic()
    tail = b''
    say('SIGUSR2: reading everything')


signal(SIGUSR1, on_usr1)
signal(SIGUSR2, on_usr2)

peer = socket.socket()
# A small receive buffer: the back-pressure reaches the guest sooner.
peer.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, RCVBUF)
peer.connect((HOST, PORT))
peer.setblocking(False)
say('connected, receive buffer %d' % peer.getsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF))

pending = bytearray()
out = bytearray()
tokens = float(BURST)
last = time.monotonic()
total = 0
idle_seen = False
idle_at = 0.0
next_read = 0.0
taken = 0
stdin_open = True
stdout_dead = False
half_closed = False
while True:
    now = time.monotonic()
    tokens = min(float(BURST), tokens + RATE * (now - last))
    last = now
    burst, gap = (0, 0.0) if finishing or not resumed else RESUME
    # A burst is read in whatever pieces the socket hands over, then the gap
    # follows; the receive buffer alone would cap a burst at a few KiB.
    if gap and taken >= burst and now >= next_read:
        taken = 0
    reading = (resumed or not stalled) and not idle_seen and (not gap or taken < burst or now >= next_read)
    readable = [peer] if reading else []
    if stdin_open and len(pending) < BURST:
        readable.append(0)
    writable = [1] if out and not stdout_dead else []
    if pending and tokens >= MIN_CHUNK and not half_closed:
        writable.append(peer)
    timeout = 0.1
    if pending and tokens < MIN_CHUNK and not half_closed:
        timeout = min(timeout, (MIN_CHUNK - tokens) / RATE)
    if reading and gap and now < next_read:
        timeout = min(timeout, next_read - now)
    ready, writ, _ = select.select(readable, writable, [], timeout)
    now = time.monotonic()
    if peer in ready:
        data = peer.recv(min(65536, int(burst) - taken) or 65536)
        if data == b'':
            say('the port closed the connection after %d bytes' % total)
            break
        total += len(data)
        out += data
        tail = (tail + data)[-64:]
        last_data = now
        if gap:
            taken += len(data)
            if taken >= burst:
                next_read = now + gap
        if resumed and IDLE_LINE in tail:
            idle_seen = True
            idle_at = now
            say('idle line of the new instance after %d bytes' % total)
        if not stalled and total >= STALL_AFTER:
            stalled = True
            say('stalled after %d bytes' % total)
    if 0 in ready:
        data = os.read(0, 65536)
        if data:
            pending += data
        else:
            stdin_open = False
            resumed = True
            tail = b''
            say('ssh closed its end after %d bytes' % total)
    if peer in writ:
        sent = peer.send(bytes(pending[:int(tokens)]))
        del pending[:sent]
        tokens -= sent
    if out and 1 in writ:
        try:
            n = os.write(1, bytes(out[:65536]))
            del out[:n]
        except OSError:
            stdout_dead = True
            out = bytearray()
            say('ssh no longer reads')
    if not stdin_open and not pending and not half_closed:
        try:
            peer.shutdown(socket.SHUT_WR)
        except OSError:
            pass
        half_closed = True
    if resumed and idle_seen and not out and now - idle_at >= 0.3 and now - last_data >= 0.3:
        say('leaving after %d bytes' % total)
        break
    if resumed and now - last_data > 60:
        say('nothing more arrived, leaving after %d bytes' % total)
        break

peer.close()
