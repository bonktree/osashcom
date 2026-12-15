# Reliable SSH over a serial port

The primary use-case for this tool was the VirtualBox `tcpserver` serial port.
Nevertheless, we believe it might be useful in other environments.

## Common problems we prevent

1. VirtualBox refuses new connections after an aborted one.
   If a client disconnects while the backend still holds data the guest has not read
   (a client that connected while sshd was down or restarting, or its final packets),
   the backend never notices the disconnect. It keeps the dead connection as "the"
   client and closes every new TCP connection immediately
   (`kex_exchange_identification: Connection closed by remote host`) until the guest
   reads or writes the port. This state survives guest reboots: after a reset the
   backend only reaps the dead connection once the guest transmits something, so
   a daemon that just listens stays locked out for good. Anything a client sends
   before sshd has the port open is discarded when the port is (re)opened.

2. Stale sshd instances eat the next client's banner.
   Nothing tells sshd that the TCP client is gone (the serial line carries no hangup
   signal, and `ssh` sends SIGHUP to its ProxyCommand the instant it has written its
   final DISCONNECT, so `socat` often dies before forwarding it). sshd keeps waiting,
   up to LoginGraceTime (120 s) or forever after authentication
   (ClientAliveInterval=0). The next attempt connects to that stale instance, which
   parses the new client's banner `SSH-2.0-...` as an SSH packet:
   `Bad packet length 1397966893` (0x5353482d = "SSH-") followed by
   `message authentication code incorrect`.

## The sshd broker

`osashcom` (guest, run by `osashcom@.service`; `doc/osashcom.md` has the design):

* keeps the port permanently open in raw mode, so nothing is flushed behind its
  back and VirtualBox notices client disconnects (fixes 1);
* transmits the line `osashcom: waiting for SSH version 2+ client banner.` to the
  port after a second of silence, then after two, four and every 8 s. The
  periodic write is what makes
  VirtualBox reap a connection left over from before a reboot (fixes 1), and
  someone who connected by hand (`socat - tcp:localhost:2331`) sees what is
  listening. ssh ignores such lines before the version string (RFC 4253 allows
  them), so sessions are unaffected;
* starts `sshd -i` only after a client's identification string has arrived, so the
  server banner is never missed by a client;
* runs `sshd -i` over pipes and relays both directions without ever blocking one
  on the other;
* if a new `SSH-2.0-...` line shows up while a session is active, the old session
  is stale and is replaced by a fresh `sshd -i` for the new client (fixes 2);
* starts sshd with `LoginGraceTime=30`, `ClientAliveInterval=15`,
  `ClientAliveCountMax=2` so dead sessions are reaped.

The termios mode it applies to the port is documented in `doc/termios-mode.md`.

### Install on the target

Consider the serial port device we are running on is `/dev/ttyS1`.

`meson` builds the program and installs it with its unit, its SysV script and its
sysconfig file (`/usr/local/bin/osashcom`, `/etc/systemd/system/osashcom@.service`,
`/etc/init.d/osashcom`, `/etc/sysconfig/osashcom`):

    meson setup build && meson compile -C build && meson install -C build
    systemctl daemon-reload
    systemctl enable --now osashcom@ttyS1

Without meson, `doc/osashcom.md` shows how to build the program with a bare
`cc`; the files are then installed by hand:

    install -m755 osashcom $DESTDIR/usr/local/bin/osashcom
    install -m644 etc/systemd/system/osashcom@.service $DESTDIR/etc/systemd/system/osashcom@.service

Alternatively, on machines not governed by systemd:

    install -m755 etc/init.d/osashcom /etc/init.d/osashcom
    install -m644 etc/sysconfig/osashcom /etc/sysconfig/osashcom
    chkconfig --add osashcom      # or: service osashcom start

Run either the unit or the script for a port, never both; the broker takes an
advisory lock on the device, so a second instance waits for the first to go.
`etc/` also carries the unit and the script of the Python prototype that preceded
`osashcom`, `serial-sshd`, for installations that still run it.

### Connect to VirtualBox guest from the host

`contrib/vbox-comconn` runs on host and is used as the ssh ProxyCommand,
but it is a plain stdio-to-TCP bidirectional relay and carries any protocol.

* ignores the SIGHUP that ssh sends it on exit, so the client's last packets
  (channel close, DISCONNECT) always reach the server. It keeps trying for at
  most 10 s after ssh is gone; if the VM's port stops taking data it drops the
  rest and exits instead of holding VirtualBox's single connection forever;
* shapes traffic towards the VM to 196608 bytes/s by default (`--ospeed BYTES`,
  in bytes per second, `0` disables the limit; `--burst BURST`, in bytes, is the
  amount that may go at full speed first, `0` selects its default of 16384).
  The emulated UART has no flow control and the guest silently drops input
  above roughly 300-400 KB/s (`bo` counter in `/proc/tty/driver/serial`),
  which corrupts bulk uploads.
  384 KB/s (393216) was still clean in tests,
  idle and with the single vCPU saturated;
* `-w`/`--connect-timeout SECONDS` time-bounds the TCP connect (default 10 s).
  See `doc/testing.md` for the stress tests behind these numbers.

    ssh -o ProxyCommand='/path/to/vbox-comconn localhost 2331 --ospeed 393216' \
        -o ConnectTimeout=10 root@ocvm

`contrib/vmssh` wraps that command with the default limit (BatchMode,
ConnectTimeout=10, no known-hosts checks; `VMSSH_HOSTPORT` overrides the
`localhost 2331` argument string, options included). Or in `~/.ssh/config`:

    Host vm
        ProxyCommand /path/to/vbox-comconn localhost 2331
        ConnectTimeout 10

Progress is visible with `journalctl -u osashcom@ttyS1 -f` on the VM:
`waiting for a client`, `client detected, sshd started`, `sshd exited`. sshd logs
through syslog like the system sshd, so its own messages (`Bad packet length`,
`Accepted publickey`) are under its syslog identity (`journalctl -t sshd`, or
`/var/log/messages`), not in the unit's journal.

## Limitations and trivia

* One session at a time; a second client is refused while a session is open.
* About 200 KB/s in each direction. With VirtualBox, use a 16750 UART type
  (`VBoxManage modifyvm <vm> --uart-type2 16750`)
  for a 64-byte FIFO and a higher ceiling.
* A client that vanishes without a trace leaves its session until the next attempt
  replaces it or the keepalive timeout (about 45 s) expires.
* A client that connects while the service is being (re)started, or in the first
  second of boot, loses its banner when the port is opened and times out; retry
  once `systemctl is-active osashcom@ttyS1` reports `active`.
* Port forwarding (`-L`, `-R`) and other SSH channels work unchanged.
* VirtualBox's serial backend is fragile. A client that hangs up while the
  port is still transmitting to it (a plain `socat` closed in the middle of the
  idle line, a client killed during a download) makes the backend's I/O thread
  give up for good: nothing is transmitted any more and every new client is
  closed at once until the VM is restarted. `osashcom` keeps its idle line out
  of the worst window (`doc/osashcom.md`) but cannot keep a client from hanging
  up. The symptom is a frozen `tx` counter in `/proc/tty/driver/serial` with
  every client refused.

## License

GPL-2.0-or-later; see SPDX headers in every file.
