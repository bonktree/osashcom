=================================
Reliable SSH over a serial port
=================================

.. image:: https://repology.org/badge/vertical-allrepos/osashcom.svg
   :target: https://repology.org/project/osashcom/versions
   :alt: Packaging status

``osashcom`` is an SSH server for a serial port.
It keeps the port open, starts ``sshd -i`` as soon as a client's identification string arrives, and relays the session between the port and sshd, so a machine whose only way out is a serial line can be reached with a plain ``ssh``.
It runs on Linux and the open-source BSDs, needs nothing but libc, and ships with a systemd unit and a SysV init script.

Problem statement
=================

Imagine a machine has a serial port, transmitting and receiving bits at a fixed rate, as its only interface to the outside world.
There are no network interfaces, or they might be unavailable, or not be designated as part of the management plane, or reserved for a different occasion.

It is usual to run plain console services over such links, where basic chars (< 0x7F) have their ASCII meaning (e. g. the control characters, like backspace, ``LF``, ``CR``, ``BEL``, are used for typesetting), and 0x80-0xFF byte values have undefined interpretation.
Fortunately, for almost 30 years as of today everyone has been enjoying SSH, with transport encryption, server authentication, client authorisation, data channels, window width and height signaling, hangup and disconnection signaling and other comfort.

SSH has no inherent reliance on TCP, IP or other communication services; *it only requires a single bidirectional reliable 8-bit safe data forwarding mechanism.*
In many environments it is easy now to turn a serial port into a pipe for bytes, so octets are sent and received unmodified.
So if both ends are ready to talk SSH over the serial connection, *they can*!

Thankfully, the most popular SSH client today, ``ssh(1)`` from OpenSSH, supports "proxy commands": instead of ``22/tcp``, it talks to the standard input and reads from the standard output of a subprocess over two unidirectional unnamed pipes.
Now this is a recipe for success.

The primary use case for this tool was originally the VirtualBox ``tcpserver`` serial port.
Nevertheless, we believe it might be useful in other environments.

Common issues we prevent
========================

1. This one is specific to VirtualBox's ``tcpserver``.
   VirtualBox refuses new connections after an aborted one.
   If a client disconnects while the backend still holds data the guest has not read (a client that connected while sshd was down or restarting, or its final packets), the backend never notices the disconnect.
   It keeps the dead connection as "the" client and closes every new TCP connection immediately (``kex_exchange_identification: Connection closed by remote host``) until the guest reads or writes the port.
   This state survives guest reboots: after a reset the backend only reaps the dead connection once the guest transmits something, so a daemon that just listens stays locked out for good.
   Anything a client sends before sshd has the port open is discarded when the port is (re)opened.

2. Stale sshd instances eat the next client's banner.
   Nothing tells sshd that the TCP client is gone (the serial line carries no hangup signal, and ``ssh`` sends SIGHUP to its ProxyCommand the instant it has written its final DISCONNECT, so ``socat`` often dies before forwarding it).
   sshd keeps waiting, up to LoginGraceTime (120 s) or forever after authentication (ClientAliveInterval=0).
   The next attempt connects to that stale instance, which parses the new client's banner ``SSH-2.0-...`` as an SSH packet: ``Bad packet length 1397966893`` (0x5353482d = "SSH-") followed by ``message authentication code incorrect``.

The sshd broker
===============

``osashcom`` runs on the server; the `design notes <doc/osashcom.rst>`__ have the details, and ``osashcom(8)`` the command line.
The broker:

* keeps the port permanently open in raw mode, so nothing is flushed behind its back and VirtualBox notices client disconnects (fixes 1);

* transmits the line ``osashcom: waiting for SSH version 2+ client banner.`` to the port after a second of silence, then after two, four and every 8 s.
  The periodic write is what makes VirtualBox reap a connection left over from before a reboot (fixes 1), and someone who connected by hand (``socat - tcp:localhost:2331``) sees what is listening.
  ssh ignores such lines before the version string (RFC 4253 allows them), so sessions are unaffected;

* starts ``sshd -i`` only after a client's identification string has arrived, so the server banner is never missed by a client;

* runs ``sshd -i`` over pipes and relays both directions without ever blocking one on the other;

* if a new ``SSH-2.0-...`` line shows up while a session is active, the old session is stale and is replaced by a fresh ``sshd -i`` for the new client (fixes 2);

* starts sshd with ``ClientAliveCountMax=2``, ``ClientAliveInterval=15``, ``LoginGraceTime=30`` so dead sessions are reaped.

Install on the target
---------------------

Consider the serial port device we are running on is ``/dev/ttyS1``.

``meson`` builds the program and installs it with its unit, its SysV script, its sysconfig file and, where docutils supplies ``rst2man``, its manual page.
The page names the version of the project and the day ``SOURCE_DATE_EPOCH`` names, or the day of the build without the variable.
Where, the options say: the binary under the prefix (``/usr/local/bin/osashcom`` by default), the unit under ``prefix/lib/systemd/system``, the manual page under ``prefix/share/man``, and the script with its configuration under ``sysconfdir``, which is relative to the prefix unless given absolute.
``/etc`` is what the system expects::

    meson setup build --sysconfdir=/etc
    meson compile -C build && meson install -C build
    systemctl daemon-reload
    systemctl enable --now osashcom@ttyS1

That puts ``/usr/local/bin/osashcom``, ``/usr/local/lib/systemd/system/osashcom@.service``, ``/usr/local/share/man/man8/osashcom.8``, ``/etc/init.d/osashcom`` and ``/etc/sysconfig/osashcom`` in place; the unit and the script name the binary and the configuration by these paths.

Without meson, the `design notes <doc/osashcom.rst>`__ show how to build the program with a bare ``cc``; the unit and the script are templates, installed by hand with their two placeholders replaced, and the manual page is built by the script meson runs::

    prefix=/usr/local; sysconfdir=/etc
    version=$(sed -n "s/^  version : '\(.*\)',/\1/p" meson.build)
    install -D -m755 osashcom $DESTDIR$prefix/bin/osashcom
    mkdir -p $DESTDIR$prefix/lib/systemd/system
    sed "s|@PREFIX@|$prefix|;s|@SYSCONFDIR@|$sysconfdir|" \
        etc/systemd/system/osashcom@.service.in \
        > $DESTDIR$prefix/lib/systemd/system/osashcom@.service
    mkdir -p $DESTDIR$prefix/share/man/man8
    doc/man/manpage.py doc/man/osashcom.rst "$version" rst2man \
        $DESTDIR$prefix/share/man/man8/osashcom.8

Alternatively, on machines not governed by systemd::

    sed "s|@PREFIX@|$prefix|;s|@SYSCONFDIR@|$sysconfdir|" etc/init.d/osashcom.in \
        > /etc/init.d/osashcom && chmod 755 /etc/init.d/osashcom
    install -m644 etc/sysconfig/osashcom /etc/sysconfig/osashcom
    chkconfig --add osashcom      # or: service osashcom start

Run either the unit or the script for a port, never both; the broker takes an advisory lock on the device, so a second instance waits for the first to go.

Connect from another machine over a serial cable
------------------------------------------------

``contrib/comconn`` is the ssh ProxyCommand for a machine whose serial port is wired to the server's: a stdio-to-serial relay that carries any protocol::

    ssh -o ProxyCommand='/path/to/comconn --baud 115200 /dev/ttyS1' \
        -o ConnectTimeout=10 root@server

* ``--baud RATE`` sets the speed of the client's port; without it the speed stays as the system configured it (Linux gives ``ttyS*`` 9600).
  The server's port keeps the speed it has as well, so both ends have to be set to the same;

* the port is put in raw 8-bit mode for the run, and the previous mode is restored afterwards, except that ``CLOCAL`` stays set and ``HUPCL`` cleared: without ``CLOCAL`` a line with no carrier signal reads as hung up, and dropping DTR on exit would hang up the server's port where the modem lines are wired;

* the port is locked for the run, with ``flock()`` and with ``TIOCEXCL``, which also keeps a non-root getty from reopening the port mid-session and is taken back on exit, so a second client on the same port is refused instead of interleaving on the line; to avoid locking and deal with possible consequences, pass the ``--no-lock`` command line option;

* until the server's banner comes back, what the line carries is dropped.
  After a client that died while the server was still sending, that output would otherwise reach ssh ahead of the banner, and the first connection would fail;

* ignores the SIGHUP that ssh sends it on exit, so the client's last packets (channel close, DISCONNECT) reach the server: what is still in flight is written to the line, which gets at most 5 s to send it (hardware flow control could hold it forever) before the port is released.

Connect to a VirtualBox guest from the host
-------------------------------------------

``contrib/vbox-comconn`` is ``comconn`` for a VirtualBox serial port configured as a TCP server on the host: the same stdio-to-serial relay, with a TCP connection in place of the device, and with the port's speed replaced by a rate limit::

    ssh -o ProxyCommand='/path/to/vbox-comconn localhost 2331 --ospeed 393216' \
        -o ConnectTimeout=10 root@ocvm

* like ``comconn``, ignores the SIGHUP that ssh sends it on exit, so the client's last packets always reach the server; if the VM's port stops taking data it drops the rest and exits instead of holding VirtualBox's single connection forever;

* shapes traffic towards the VM to 196608 bytes/s by default (``--ospeed BYTES``, in bytes per second, ``0`` disables the limit; ``--burst BURST``, in bytes, is the amount that may go at full speed first, ``0`` selects its default of 16384).
  The emulated UART has no flow control and the guest silently drops input above roughly 300-400 KB/s (``bo`` counter in ``/proc/tty/driver/serial``), which corrupts bulk uploads.
  384 KB/s (393216) was still clean in tests, idle and with the single vCPU saturated;
  see `doc/testing.rst <doc/testing.rst>`__ for the stress tests behind these numbers;

* ``-w``/``--connect-timeout SECONDS`` time-bounds the TCP connect (default 10 s).

It is useful to wrap that command like the following::

    exec timeout "${SSHVM_TIMEOUT:-300}" ssh \
        -o ProxyCommand="/path/to/vbox-comconn localhost 2331" \
        -o BatchMode=yes \
        -o StrictHostKeyChecking=no \
        -o UserKnownHostsFile=/dev/null \
        -o ConnectTimeout=10 \
        -o LogLevel=ERROR \
        "$@"

Or in ``~/.ssh/config``::

    Host vm
        ProxyCommand /path/to/vbox-comconn localhost 2331
        ConnectTimeout 10

Limitations and trivia
======================

* One session at a time; a second client is refused while a session is open.

* About 200 KB/s in each direction.
  With VirtualBox, use a 16750 UART type (``VBoxManage modifyvm <vm> --uart-type2 16750``) for a 64-byte FIFO and a higher ceiling.

* Port forwarding (``-L``, ``-R``) and other SSH channels work unchanged.

* A client that vanishes without a trace leaves its session until the next attempt replaces it or the keepalive timeout (about 45 s) expires.

* A client that connects while the service is being (re)started, or in the first second of boot, loses its banner when the port is opened and times out; retry once ``systemctl is-active osashcom@ttyS1`` reports ``active``.

* VirtualBox's serial backend is fragile.
  A client that hangs up while the port is still transmitting to it (a plain ``socat`` closed in the middle of the idle line, a client killed during a download) makes the backend's I/O thread give up for good: nothing is transmitted any more and every new client is closed at once until the VM is restarted.
  ``osashcom`` keeps its idle line out of the `worst window <doc/osashcom.rst>`__ but cannot keep a client from hanging up.
  The symptom is a frozen ``tx`` counter in ``/proc/tty/driver/serial`` with every client refused.

Documentation
=============

* ``osashcom(8)`` is the reference of the command line, the signals and the exit status; it is installed with the program, and its source is ``doc/man/osashcom.rst``.

* The `design notes <doc/osashcom.rst>`__ describe how the broker is built, why it does what it does, and how it differs from the Python prototype.

* `doc/termios-mode.rst <doc/termios-mode.rst>`__ explains the mode ``osashcom`` applies to the port, flag by flag, and answers the questions around it: why the settings of a getty cannot be inherited, why ``cfmakeraw()`` is not used, why the line speed is left alone and what happens to input that arrived before the broker started.

* `doc/testing.rst <doc/testing.rst>`__ describes the tests, over a pty and with a VirtualBox VM.

* `doc/sysv-init.rst <doc/sysv-init.rst>`__ is about the SysV init script.

License
=======

GPL-2.0-or-later; see the SPDX headers in every file and ``COPYING``.
