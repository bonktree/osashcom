===========================
``osashcom``: design notes
===========================

``osashcom`` is the C implementation of the sshd broker described in the `README <../README.rst>`__.
It does what the Python prototype did, with the same log lines, so `doc/testing.rst` applies to both.
The prototype is not part of the build; the regexes it searched with and the reasons behind its time-outs are recorded here.

Source layout
=============

.. list-table::
   :header-rows: 1
   :widths: 22 78

   * - File
     - Contents
   * - ``daemon/osashcom.c``
     - ``main()``: the command line, the self-pipe, the signal handlers, logging
   * - ``daemon/port.c``
     - opening the port, its raw mode, its line speed, ``TIOCEXCL`` and the port lock
   * - ``daemon/banner.c``
     - the scanner that tells a client's banner from noise
   * - ``daemon/sshd.c``
     - starting and stopping one ``sshd -i``
   * - ``daemon/relay.c``
     - the loop that moves data between the port and sshd
   * - ``daemon/virt.c``
     - whether this is a VirtualBox guest, from the DMI strings or the hypervisor's name for itself in CPUID, as systemd-detect-virt reads them; only the banner grace depends on it
   * - ``daemon/io_loop.c``
     - ``read_retry()`` and ``write_retry()``: ``read()`` and ``write()`` that start over after a signal
   * - ``daemon/osashcom.h.in``
     - the header they all include, with the constants and the small helpers; meson turns it into ``osashcom.h`` at configure time
   * - ``daemon/compiler.h``
     - what the compilers are asked for beyond C99: ``TEMP_FAILURE_RETRY()`` and ``intr_retry()`` where the former is missing, ``ARRAY_SIZE()`` with its guard against pointers, ``assert_cc()``
   * - ``etc/``
     - the systemd unit, the SysV init script and its sysconfig file, the first two as templates; ``etc/meson.build`` puts the prefix and ``sysconfdir`` in place of ``@PREFIX@`` and ``@SYSCONFDIR@`` and installs the unit under the prefix, the rest under ``sysconfdir``
   * - ``doc/man/``
     - the manual page ``osashcom(8)``: ``osashcom.rst`` is its source, without a version and a date; ``manpage.py`` adds both, the version from ``meson.build`` and the date from ``SOURCE_DATE_EPOCH``, and runs rst2man; ``doc/man/meson.build`` builds it where docutils is installed
   * - ``tests/test-banner.c``
     - unit tests of the scanner, ``meson test`` runs them
   * - ``tests/test-virt.c``
     - unit tests of the two readings that tell a VirtualBox guest, ``meson test`` runs them
   * - ``tests/cli.sh``
     - the command line's diagnostics, ``--version``, ``--help``, ``--`` and exit codes, ``meson test`` runs it
   * - ``tests/man.sh``
     - the manual page's header: the version and the date, ``meson test`` runs it as ``man`` where rst2man is installed
   * - ``tests/banner/``
     - the re2c oracle of the scanner (``banner.re``, ``fuzz-banner.c``), which compares the generated scanner with the hand-written one, both linked in and compiled apart; ``meson test`` runs it as ``banner-oracle`` where re2c is installed
   * - ``tests/meson.build``
     - the tests ``meson test`` runs, the root's ``meson.build`` pulls it in
   * - ``tests/test-pty.c``, ``tests/sshd-stand-in.c``
     - the broker over a pty with a stand-in for sshd behind it: a second copy of the broker is built with the stand-in in place of ``SSHD_PATH``, and the test plays the client on the other end of the pty, one scenario per test (``pty-*``, `doc/testing.rst`)

Every function that deals with APIs reliant on errno returns ``0`` or a negative errno, as in systemd's code; the ``log_*_errno()`` functions return the errno they were given, so ``return log_error_errno(r, ...)`` is one statement.

Command line
============

::

    osashcom DEVICE [-- SSHD [OPTION ...]]

``DEVICE`` is the absolute path of a character device.
``--version`` and ``--help``, alone, print the version and the usage line to stdout and exit with status 0.
Anything else that is not a device path is answered like an invalid argument, with a diagnostic, the version and the usage line on stderr, exit status 2: a relative path, a second word where ``--`` belongs, a ``--`` without a device in front of it, a ``--`` with nothing or with more than 64 words behind it.
Without ``--``, ``/usr/sbin/sshd`` is run as ``sshd -i -o ClientAliveCountMax=2 -o ClientAliveInterval=15 -o LoginGraceTime=30``.
What follows ``--`` is the command line of sshd instead, its executable first: ``-i`` goes right behind the executable and the three options last, in every case, so ``osashcom /dev/ttyS1 -- sshd -oLoginGraceTime=60 -d`` runs ``sshd -i -oLoginGraceTime=60 -d -o ClientAliveCountMax=2 -o ClientAliveInterval=15 -o LoginGraceTime=30``.
sshd keeps to the first value an option is given, so an option given there is the one that counts.
The executable is run with ``execvp()``: a name without a slash is looked up in ``PATH``, and that ``PATH`` is the one compiled into the broker (``SECURE_PATH``, by default ``/usr/local/sbin:/usr/sbin:/usr/bin:/sbin:/bin``), not the one the broker was started with; sshd then runs with it too.
A device that cannot be used makes for exit status 1, with a diagnostic.
A stop signal ends the program with status 0 once whatever was in flight has drained.

The port
========

``port_open()`` opens the device with ``O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC``, retries for a second when a tty that is being closed answers ``EIO``, and insists on a character device.
``O_NONBLOCK`` keeps ``read()`` and ``write()`` from ever blocking: the relay waits in ``poll()`` instead, so neither direction can stall the other.
A blocking write to the port (the Linux kernel's 4 KiB transmit buffer is full because the client is not draining) would stop the broker from reading, the tty input buffers would fill up and the kernel would start dropping received characters.
``O_CLOEXEC`` and an explicit ``close()`` keep the port out of sshd's hands; ``sshd`` inherits none of the broker's descriptors.

``O_EXCL`` is not used.
No known Unix-like kernel consults ``O_EXCL`` when a tty is opened.
Passing it would only suggest a safety that does not exist.
What a tty does offer is ``TIOCEXCL``, which we set after the open, best-effort.
Its scope is narrow and documented as such: every supported kernel lets root through (``CAP_SYS_ADMIN``, ``PRIV_TTY_EXCLUSIVE``, ``suser()``, kauth), so it keeps a stray unprivileged ``cat /dev/ttyS1`` off the port and nothing else.
A getty, ``stty``, the test that writes junk into the port and systemd's own ``TTYReset`` (which clears the flag again) all run as root.
The flag ends with the last close.

There is a case ``TIOCEXCL`` cannot cover: two privileged brokers on one port, for example, two instances of ``osashcom``.
For this reason, ``port_open()`` also takes an advisory ``flock(LOCK_EX)`` on the port, just like systemd takes one on ``/dev/console``.
The second instance logs that the port is in use, waits, and takes over when the first one lets go.
A stop signal during the wait ends it; a system without ``flock`` on device nodes is served without the lock.

``port_set_mode()`` applies the mode documented in `doc/termios-mode.rst`: ``c_iflag``, ``c_oflag`` and ``c_lflag`` zeroed, 8 data bits and no parity, ``VMIN = 1``, ``VTIME = 0``, ``TCSAFLUSH`` to drop whatever was queued before the broker got there.

``port_close()`` is more than ``close()``: the close of a tty waits, without a time limit, for the kernel to send what is still in its transmit buffer (``tty_wait_until_sent()``, called from ``tty_port_close_start()`` on Linux).
A port that takes nothing more would hold the exit there for good, right behind a drain that has just given that port up: on the VM the exit sat there for half a minute behind a stopped client.
So the buffer gets the drain's time to empty (``TIOCOUTQ`` tells how much is left; a port that does not tell is not waited for) and what is left is discarded (``TCOFLUSH``).
The relay discards the buffer itself when a drain drops data.

States
======

1. **Waiting for a client.**
   ``waiting for a client on DEVICE`` is logged, and the line ``\r\nosashcom: waiting for SSH version 2+ client banner.\r\n`` goes to the port after a second of silence, then after two, four and every eight seconds; any data from the client starts the sequence over at a second.
   The periodic write is what makes a serial server with a dead client notice that the client is gone (`README <../README.rst>`__), and it tells whoever connected by hand what listens there.
   The first second is there for the same serial server: if the client went away without a trace, VirtualBox's serial driver notices only at its next poll, and a second write to a client it still believes attached, right behind the last bytes of the session, ends the loop of its I/O thread for good (``DrvChar.cpp``: "Write failed ... skipping"), after which nothing is transmitted and every new client is closed at once until the VM is restarted.
   A second costs nothing and keeps that line out of the window.
   Every byte read is run through the scanner; noise is dropped without a word.
   **Nothing is flushed when this state is entered.**
   The prototype called ``tcflush(fd, TCIFLUSH)`` here to drop the previous session's leftovers, and that is a trap: a client that reconnects while the previous session is being taken down has its banner in the port already, and the flush threw the banner away.
   The client then waited forever, since the idle line keeps arriving and ``ssh`` tolerates any number of lines before the version string.
   The prototype won that race only by being quick enough at the end of a session (it killed sshd the moment its stdout closed and was waiting again within about 2 ms; the next client needs about 20 ms to reconnect).
   The ``sessions-nogap`` test caught it in ``osashcom``, which took up to 100 ms to notice sshd's exit.
   Leftovers need no flush: the scanner drops everything that precedes a banner, byte by byte.
   What was queued before the broker started is discarded by ``TCSAFLUSH`` (`doc/termios-mode.rst`).
   A candidate line that stays incomplete for 10 s is dropped (``discarded an incomplete banner line``), so a client that stalled half-way does not get its next attempt glued to the stale half.

2. **Session.**
   ``client detected, sshd started (pid N)`` is logged and the banner, with whatever followed it in the same read, is handed to sshd.
   The relay moves both ways without either waiting for the other.
   A banner that turns up in the client's stream while the session runs means the session's client is gone and another one has connected: the old sshd is stopped with ``sshd exited with status N, new client detected`` and a new one takes over.

3. **Draining.**
   When sshd closes its stdout, or a stop signal arrives, nothing new is read from the port, what is still on its way to the client is written, and the session ends once it is out.
   The port gets 5 s for every write it still has to take: each write starts that time afresh, and when it runs out the rest is dropped (``the client stopped taking data, dropping what is left``), the kernel's transmit buffer of the port included.
   A drain never lasts longer than 60 s, though, however much the port still takes (``the client is too slow, dropping what is left``), and neither sshd's exit nor a stop signal extends one that is already on.
   With the at most 7 s that sshd's exit may take on top, a stop ends within 67 s, inside systemd's default stop timeout of 90 s, which the unit leaves alone.
   sshd gets EOF on its stdin first and is expected to leave on its own; it gets ``SIGTERM`` after 2 s and ``SIGKILL`` after 5 more.
   While waiting for it to exit its output is read and dropped, so that it can never block on a full pipe instead of exiting, and the wait is polled every 10 ms, so that a client reconnecting right behind a session is served as soon as sshd is gone.
   A stop signal while no session runs sends ``\r\nosashcom: stopping.\r\n`` and exits once that line is out, or after two seconds when the port does not take it: only idle lines are ever pending there, and a serial server that stopped taking data must not hold the stop up (a shutdown of the machine otherwise waits for systemd's stop timeout and kills the broker).

Signals
=======

The self-pipe trick: the handlers for ``SIGTERM``, ``SIGINT`` and ``SIGHUP`` do one thing, ``write()`` the signal number to a pipe whose other end the relay polls.
``errno`` is saved around the write.
``SIGPIPE`` is ignored, so a write to an sshd that is gone is an ``EPIPE`` to handle rather than a signal to die from.

The handlers are installed with ``SA_RESTART``, so every blocking call of the setup phase restarts across a signal.
``poll()`` is never restarted, signal or not: it returns ``EINTR``, the loop iterates, and the pipe is readable.
That is also why the drain has a deadline rather than a sequence of waits: once the signal is in the pipe, the relay is in the draining state and the next ``poll()`` has a finite timeout.

Two facts about ``poll()`` shaped the relay.
``POLLERR`` and ``POLLHUP`` are reported whether they were asked for or not, so a hung-up port is fatal as soon as it shows either.
And an empty pipe whose writer has closed reports ``POLLHUP`` alone, without ``POLLIN``: sshd's stdout is therefore read on ``POLLIN | POLLHUP``, otherwise its exit would never be noticed and the unconditional ``POLLHUP`` would keep ``poll()`` from ever blocking.

A hung-up port (after ``vhangup()``, for instance) answers ``read()`` and ``write()`` with 0 forever and polls busy; both are treated as a dead port: logged, and the program exits with status 1.

Banner detection
================

The prototype searched for two lines::

    SSH-[0-9]+ "." [0-9]+ [^\n]* "\n"                 while waiting for a client
    SSH-[0-9]+ "." [0-9]+ "-" [^\r\n]* "\r"? "\n"     while a session is running

The second is stricter because it is looked for in encrypted traffic, where ``SSH-`` and a version turn up by chance: the dash after the version and a line ending right after its first CR make that a great deal less likely.
sshd itself rejects any line before the client's ``SSH-`` banner, so the stream handed to it has to start exactly there, and a server started before the banner is complete would miss nothing but might as well not be.

**re2c.**
The two patterns as a re2c grammar (``tests/banner/banner.re``) generate a scanner of about 130 lines of ``goto`` and ``switch``.
It is a tokenizer: it matches at its cursor, so a search still needs a loop around it, and the real work here is to hold back the bytes of a possible banner instead of forwarding them to the running sshd, across any read boundary.
A generated tokenizer is of no help with that, and it would be a build-time dependency.
The generated code serves as an oracle instead: where re2c is installed, Meson generates it into the build directory and runs ``tests/banner/fuzz-banner.c`` against the hand-written scanner as the ``banner-oracle`` test, on random streams two in three of which carry a whole or a damaged banner line at a random offset; both agree on five million.

**The automaton.**
``banner_feed()`` takes one byte at a time and keeps the longest suffix of what it was fed that can still begin a banner, the candidate line.
When that suffix shrinks, the bytes in front of it cannot be part of a match any more (``SSSH-``, ``SSH-2S``) and are handed back as plain data at once.
So the scanner returns, per byte, ``BANNER_PASS`` (plain data), ``BANNER_HOLD`` (a candidate is growing) or ``BANNER_MATCH`` (the candidate is a complete line), together with any plain data that was released before it.
While waiting, plain data is dropped; during a session it goes to sshd.
A byte that can begin a banner, an ``S``, holds back what follows it until the next byte decides.
A complete false match in an encrypted stream has probability 2^-57 per byte, but a lone ``S`` at the end of a packet has 2^-8, and right there the client stops, waiting for sshd's answer to a packet sshd never got whole: left alone, that cost about one session in a hundred.
So while a session runs, a candidate that is still pending once the port has been silent for the banner grace is passed on as data (``banner_scanner_flush()``, from ``relay_session()``): a client's banner comes in one go, 255 bytes at most including its line end (RFC 4253), so a longer silence is not a banner being written.
The grace is twice the time those 255 bytes take at the line speed the port reports (``banner_grace()``, of what ``port_speed()`` tells), kept between 50 ms and 512 ms.
It is 50 ms at 115200 baud and faster, where the minimum applies; 133 ms at 38400; 266 ms at 19200; and 512 ms at 9600 and slower, where the maximum applies, which is also what a port that does not tell its speed gets.
In a VirtualBox guest (``daemon/virt.c``) it is at most 125 ms: its serial port is as a rule a socket or a pipe that the emulation runs as fast as the guest takes, whatever speed the guest programs, 9600 by default; only a host serial device is set to that speed, and the guest cannot tell the two apart.

A candidate is given up once it is longer than ``BANNER_MAX`` (8192, the longest line sshd accepts, ``SSH_MAX_BANNER_LEN``), which is the one difference from the prototype's regular expressions: a longer line is treated as data and scanned afresh instead of being handed to sshd to be rejected.
A real client's banner is a few dozen bytes.

The relay
=========

Two linear buffers of 128 KiB, one for each direction, and a 64 KiB read buffer, all fixed; nothing allocates while data moves.
A side is read only when its buffer can take a whole read plus the longest candidate line, so that a banner which completes behind pending data always fits.
That is the back-pressure: a full buffer stops reads on that side, as in the prototype, and the SSH window does the rest.
Reads from the port are scanned byte by byte; the bytes after a completed banner in the same read are the same client's and are not scanned.

sshd
====

``sshd_start()`` forks, makes the pipes to sshd's stdin and stdout, and execs ``/usr/sbin/sshd -i -o ClientAliveCountMax=2 -o ClientAliveInterval=15 -o LoginGraceTime=30``, or what ``--`` named on osashcom's own command line in that order (see `Command line`_).
sshd starts a session of its own, so no signal meant for the broker reaches it.
A third pipe, close-on-exec on sshd's side, reports a failed ``execvp()``: the broker logs ``Failed to execute /usr/sbin/sshd: ...``, stays on the port, and the client's banner is consumed.
sshd logs through syslog like the system sshd, not to the broker's stderr (no ``-e``), so its own messages are found under its syslog identity, not in the unit's journal.

Portability
===========

Linux and the open-source BSDs.

``poll()`` rather than ``ppoll()`` or ``kqueue``; ``pipe()`` and ``fcntl()`` rather than ``pipe2()``; ``termios``, ``TIOCEXCL``, ``flock()``, ``strsignal()``, ``clock_gettime(CLOCK_MONOTONIC)`` are everywhere; ``TEMP_FAILURE_RETRY()`` is supplied on the platforms that miss it.
The feature-test macro is set once in ``meson.build``: ``_GNU_SOURCE`` on Linux, where glibc hides the POSIX interface unless asked; the BSDs expose theirs by default.
With ``-std=c99`` a BSD needs nothing else.

Without meson, a bare C compiler can do.
``osashcom.h`` is generated first, as meson would, with the version of ``meson.build`` in place of ``@PROJECT_VERSION@``, and in a build directory rather than next to the sources, where it would be found before the header meson generates::

    version=$(sed -n "s/^  version : '\(.*\)',/\1/p" meson.build)
    mkdir -p build && sed "s/@PROJECT_VERSION@/$version/" daemon/osashcom.h.in > build/osashcom.h
    cc -std=c99 -D_GNU_SOURCE -Wall -Wextra -I build -I daemon -o build/osashcom \
        daemon/osashcom.c daemon/io_loop.c daemon/port.c daemon/banner.c \
        daemon/sshd.c daemon/relay.c daemon/virt.c

Differences from the Python prototype
=====================================

* A stop signal is handled: what is in flight is drained (for at most 60 s) instead of being lost with the process.
  The prototype died where it stood.

* The port is not flushed between sessions, see above: a client that reconnects right behind a session is served instead of losing its banner.

* The idle line is written after a second of silence, then after two, four and every eight seconds, instead of every 8 s from the start, and it is never written right behind a session's last bytes, see above.

* sshd gets EOF as soon as its session is over or it is replaced, and usually leaves at once; the prototype waited its 2 s regardless.

* Lines longer than 8192 bytes are data, see above.

* A candidate line that turns out not to be a banner is released byte by byte as soon as that is known; the prototype kept 64 bytes of carry and could miss a long banner that straddled a read.

* The port is opened with ``O_CLOEXEC`` and, when the kernel allows, is exclusive and locked, see above.

* sshd logs through syslog, not to the broker's stderr.
