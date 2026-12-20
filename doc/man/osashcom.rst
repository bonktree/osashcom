========
osashcom
========

------------------------------------------------------------------
SSH server broker for a serial port, one session at a time
------------------------------------------------------------------

:Manual section: 8
:Manual group: System Administration
:Version: 0.4
:Date: 2026-12-22

SYNOPSIS
========
**osashcom** *DEVICEFILE* **--** *SSHD* \[*OPTION* ...\]

**osashcom** **--version**

**osashcom** **--help**

DESCRIPTION
===========
``osashcom`` makes a serial port serve SSH sessions.
It keeps *DEVICEFILE* open in raw mode for good, watches the port for the identification string of an SSH client, starts one ``sshd -i`` per client, and relays data between the port and sshd over pipes, in both directions and without either side ever blocking the other.
Nothing but a byte pipe is needed of the link, so any client that can turn its end of the serial line into one works: ``ssh(1)`` with a ``ProxyCommand``, for instance the relay ``contrib/comconn`` for a serial port or ``contrib/vbox-comconn`` for a VirtualBox serial port exposed as a TCP server.
``osashcom`` runs on Linux and the open-source BSDs and needs no library but libc.

While no session runs, the line ``osashcom: waiting for SSH version 2+ client banner.`` goes to the port after a second of silence, then after two, four and every eight seconds.
A client ignores such lines (RFC 4253 allows them before the version string), whoever connected by hand sees what listens there, and a serial server with a dead client notices that the client is gone.

A session starts only once a client's identification string has arrived, so no client misses the server's banner.
Every byte read from the port is looked at for a new identification string.
One that turns up while a session runs means that the session's client is gone and another one has connected: the old sshd is stopped and a new one serves the new client.
A client that vanishes without a trace leaves its session until the next client replaces it or sshd's keepalive ends it.

Progress is logged to standard error, one line per event: ``waiting for a client on DEVICEFILE``, ``client detected, sshd started (pid N)``, ``sshd exited with status N``, ``sshd exited with status N, new client detected``, ``the client stopped taking data, dropping what is left`` and ``the client is too slow, dropping what is left``.
sshd logs through syslog like the system sshd, not to the broker's standard error.

ARGUMENTS
=========
DEVICEFILE
    The absolute path of the character device to serve, ``/dev/ttyS1`` for instance.
    The port is switched to a transparent mode (8 data bits, no parity, no translation of any kind); its line speed is left as found, so both ends of the line have to be set to the same speed by the system.
    Whatever was queued on the port before is discarded.
    The broker takes an advisory ``flock(2)`` on the device and sets ``TIOCEXCL``, so a second instance on the same port waits for the first to go, and unprivileged processes cannot open the port meanwhile.

    Without ``--``, ``/usr/sbin/sshd`` is run for every client.

**--**
    Ends ``osashcom``'s own arguments.
    What follows is the command line of sshd, its executable first, of which at most 64 words may be given.
    The broker puts ``-i`` right behind the executable and its own options last (see `SSHD`_), so ``osashcom /dev/ttyS1 -- sshd -oLoginGraceTime=60 -d`` runs ``sshd -i -oLoginGraceTime=60 -d -o LoginGraceTime=30 -o ClientAliveInterval=15 -o ClientAliveCountMax=2``.
    sshd keeps to the first value an option is given, so an option given here is the one that counts.

**--version**
    Print the version and the usage line to standard output and exit with status 0.
    It must be the only argument.

**--help**
    The same as ``--version``.

SSHD
====
sshd is run with ``-i`` and these options, which end a session whose client has abruptly vanished:

``-o LoginGraceTime=30``
    Close the connection if the client has not authenticated within 30 seconds.

``-o ClientAliveInterval=15`` ``-o ClientAliveCountMax=2``
    Send a keepalive message every 15 seconds and end the session once two in a row went unanswered.

A sshd named without a slash behind ``--`` is looked up in the ``PATH`` compiled into the broker (``/usr/local/sbin:/usr/sbin:/usr/bin:/sbin:/bin`` by default), not in the ``PATH`` the broker was started with; sshd then runs with that ``PATH`` too.
sshd starts a session of its own, so no signal meant for the broker reaches it, and it inherits none of the broker's descriptors.
If sshd cannot be executed, the broker logs ``Failed to execute ...``, stays on the port and consumes that client's banner; the client has to connect again.

SIGNALS
=======
SIGTERM, SIGINT, SIGHUP
    Stop the broker: nothing new is read from the port, what is still on its way to the client is written, and the program exits with status 0 once it is out.
    The port gets 5 seconds for every write it still has to take, and no drain lasts longer than 60 seconds.
    sshd gets EOF on its stdin first and is expected to leave on its own; it gets SIGTERM after 2 seconds and SIGKILL after 5 more.
    A stop therefore ends within 67 seconds, inside the default stop timeout of ``systemd.service(5)``.
    While no session runs, the line ``osashcom: stopping.`` is sent instead, and the broker waits at most 2 seconds for the port to take it.

SIGPIPE
    Ignored: a write to an sshd that is gone is an ``EPIPE`` to handle, not a signal to die from.

EXIT STATUS
===========
0
    The broker was stopped by a signal and whatever was in flight has drained; or ``--help`` or ``--version`` was given.

1
    The device cannot be opened or configured, the port hung up, or a relay call failed.
    A diagnostic on standard error says which.

2
    The command line is invalid: no device, a relative path, ``--`` in the wrong place, a word where ``--`` belongs, more than 64 words behind ``--``, or an argument behind ``--version`` or ``--help``.
    The diagnostic, the version and the usage line are printed to standard error.

127
    A stop signal arrived and could not be recorded by the broker.

ENVIRONMENT
===========
PATH
    Only consulted for a sshd named without a slash behind ``--``, and replaced as described in `SSHD`_.

TERM
    Passed on to sshd and its sessions unchanged; the bundled unit sets it to ``dumb``.

FILES
=====
/usr/sbin/sshd
    The sshd that is run unless ``--`` names another.

prefix/lib/systemd/system/osashcom@.service
    The systemd unit, installed under the prefix by ``meson``: ``systemctl enable --now osashcom@ttyS1`` serves ``/dev/ttyS1``.
    It restarts the broker a second after it exits.

sysconfdir/init.d/osashcom
    The SysV init script for machines not governed by systemd, with its configuration in sysconfdir/sysconfig/osashcom (``DEVICE=ttyS1``).
    Run either the unit or the script for a port, never both.

share/man/man8/osashcom.8
    This manual page.

EXAMPLES
========
Serve ``/dev/ttyS1`` with the system sshd::

    osashcom /dev/ttyS1

The same, with sshd in debug mode, its log going to syslog::

    osashcom /dev/ttyS1 -- sshd -d

Start the listener right now, and schedule at boot, on ``/dev/ttyS1``::

    systemctl enable --now osashcom@ttyS1

Connect from a machine whose serial port is wired to the server's, with the relay ``contrib/comconn`` as ProxyCommand::

    ssh -o ProxyCommand='/path/to/comconn --baud 115200 /dev/ttyS1' \
        -o ConnectTimeout=10 root@server

SEE ALSO
========
``sshd(8)``, ``ssh(1)``, ``ssh_config(5)``, ``systemd.service(5)``, ``termios(3)``, ``tty_ioctl(4)``

The source tree has the design notes in ``doc/osashcom.rst`` and the mode the port is set to, flag by flag, in ``doc/termios-mode.rst``.
RFC 4253, section 4.2, has the protocol version exchange the broker watches for.
