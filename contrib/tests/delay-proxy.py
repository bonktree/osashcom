#!/usr/bin/python3
"""ssh ProxyCommand for tests: connect to the serial TCP server at once, forward
server output immediately, but hold the client's bytes for HOLD seconds (default
9) before forwarding them.

Used to check that the ssh client tolerates the lines serial-sshd writes while
it waits for a banner (they arrive before the server's version string).

    HOLD=9 ssh -v -o ProxyCommand='python3 contrib/tests/delay-proxy.py' root@ocvm
"""
import os
import select
import socket
import sys
import time

HOST = os.environ.get('HOST', 'localhost')
PORT = int(os.environ.get('PORT', '2331'))
HOLD = float(os.environ.get('HOLD', '9'))

peer = socket.create_connection((HOST, PORT))
peer.setblocking(False)
started = time.monotonic()
held = b''
forwarding = False
stdin_open = True

while True:
    readable, writable = [peer], [peer] if forwarding and held else []
    if stdin_open:
        readable.append(0)
    ready, writ, _ = select.select(readable, writable, [], 0.2)
    if not forwarding and time.monotonic() - started >= HOLD:
        forwarding = True
    if 0 in ready:
        data = os.read(0, 65536)
        if data:
            held += data
        else:
            stdin_open = False
            try:
                peer.shutdown(socket.SHUT_WR)
            except OSError:
                pass
    if peer in writ and held:
        sent = peer.send(held)
        held = held[sent:]
    if peer in ready:
        try:
            data = peer.recv(65536)
        except BlockingIOError:
            data = b''
        if data == b'':
            break
        try:
            sys.stdout.buffer.write(data)
            sys.stdout.buffer.flush()
        except BrokenPipeError:
            break
    if not stdin_open and not held:
        peer.settimeout(5)
        try:
            while peer.recv(65536):
                pass
        except OSError:
            pass
        break
