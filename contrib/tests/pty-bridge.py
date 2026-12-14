#!/usr/bin/python3
"""Test fixture: a stand-in for VirtualBox's serial TCP server on one port.

Opens a pty, keeps both ends open for the life of the process, prints the slave
device name relative to /dev (for example `pts/3`) as the first line on stdout,
and bridges a TCP listener on 127.0.0.1:PORT (2341 by default) to the master
side. One client at a time; a second client is closed immediately, as
VirtualBox does.

serial-sshd can be pointed at the slave (/etc/sysconfig/serial-sshd: DEVICE=pts/3)
and restarted any number of times, so the SysV init script can be tested
without touching the real serial port or the systemd unit that owns it.
"""
import os
import pty
import selectors
import socket
import sys

port = int(sys.argv[1]) if len(sys.argv) > 1 else 2341
master, slave = pty.openpty()
print(os.path.relpath(os.ttyname(slave), '/dev'), flush=True)

listener = socket.socket()
listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
listener.bind(('127.0.0.1', port))
listener.listen(1)
selector = selectors.DefaultSelector()
selector.register(listener, selectors.EVENT_READ)
client = None

while True:
    for key, _ in selector.select():
        if key.fileobj is listener:
            connection, _ = listener.accept()
            if client is None:
                client = connection
                selector.register(connection, selectors.EVENT_READ)
                selector.register(master, selectors.EVENT_READ)
            else:
                connection.close()
        elif key.fileobj is master:
            data = os.read(master, 65536)
            if client is not None:
                try:
                    client.sendall(data)
                except OSError:
                    pass
        else:
            try:
                data = client.recv(65536)
            except OSError:
                data = b''
            if data:
                os.write(master, data)
                continue
            selector.unregister(client)
            selector.unregister(master)
            client.close()
            client = None
