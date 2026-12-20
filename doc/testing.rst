====================
Testing ``osashcom``
====================

The tests with the VM drive the real thing from the host: ssh sessions through ``contrib/vbox-comconn``, as ProxyCommand (the `README <../README.rst>`__ shows a wrapper around that command), to the VM's serial port, which VirtualBox exposes as a TCP server (``localhost:2331``).
Nothing is mocked; banners, key exchange, bulk data and the failures all cross the emulated UART.
That is what they are for: VirtualBox's serial backend and a real sshd are theirs to cover.
The broker's own behaviour ``meson test`` covers over a pty, without the VM.

Example setup
-------------

* VM: ``osashcom`` installed as ``/usr/local/bin/osashcom``, ``osashcom@ttyS1`` enabled and active, root logs in with a key.

* Host: python3 and the OpenSSH client.

* The tests that need this VM stay in ``contrib/tests/``; ``tests/`` holds what ``meson test`` runs without it (defined in ``tests/meson.build``): the scanner's unit tests, those of the VirtualBox detection, the command line, ``banner-oracle``, which needs re2c and is only set up where it is installed, the header of the manual page, likewise only where ``rst2man`` is installed, and the broker over a pty, below.

* The VM's root shell is on ``localhost:2330``; ``contrib/tests/vmconsole.py`` drives it from a script (``vmconsole.py 'systemctl restart osashcom@ttyS1'``, or ``--put local remote`` to copy a file when the serial link itself is down).

* Progress is visible with ``journalctl -u osashcom@ttyS1 -f`` on the VM: ``waiting for a client``, ``client detected, sshd started``, ``sshd exited``.
  sshd logs through syslog like the system sshd, so its own messages (``Bad packet length``, ``Accepted publickey``) are under its syslog identity (``journalctl -t sshd``, or ``/var/log/messages``), not in the unit's journal.

* Runner: ``python3 contrib/tests/stress.py [--quick] [--load] [--host HOST] [--port PORT] --ssh-target USER@DEST [--device ttyS1] [--uart N] [--unit osashcom] [test ...]``.
  ``--unit`` names the systemd unit the broker runs as, so the Python prototype's ``serial-sshd`` is tested with ``--unit serial-sshd``.
  A full run takes about 3 minutes; ``--quick`` shrinks payloads and counts, ``--load`` adds the saturated-CPU test, named arguments select single tests.
  The runner leaves the service alone; on the VM it only creates and removes ``/tmp/stress*.bin``, and for ``load`` a CPU hog ``/tmp/stress-hog.sh``, which it stops again.

* Delays in the procedures below are chosen so that the preceding session has ended (a session takes about 0.5 s).

Pass criteria common to the VM tests
------------------------------------

* every ssh command exits 0 and prints its marker;

* the guest's serial buffer-overrun counter (``bo`` on the UART's line of ``/proc/tty/driver/serial``) does not grow: no byte was dropped between the emulated UART and sshd;

* sshd's log for the test sessions (``journalctl -t sshd``, or the syslog file on machines without the journal) shows no ``Bad packet length``, no ``message authentication code incorrect`` and no ``Timeout before authentication``;

* ``journalctl -u osashcom@ttyS1`` shows ``client detected, sshd started`` and ``sshd exited`` for every session and nothing else.

Tests over a pty
----------------

``tests/test-pty.c`` runs a second copy of the broker, built to start a stand-in for sshd (``tests/sshd-stand-in.c``) in place of ``/usr/sbin/sshd``, on the slave side of a pty.
The test is the client on the master side, reads the broker's log from its stderr, and sends it its signals.
The stand-in says its version like sshd, answers ``PING`` with ``PONG``, ``COUNT`` with the bytes it got that were no command, ``DATA <kib>`` with that many KiB of a byte pattern, and ends on ``EXIT <code>``; like sshd it is through as soon as the broker closes its stdin.
One scenario per test, each on a pty of its own:

.. list-table::
   :header-rows: 1
   :widths: 17 20 63

   * - Test
     - Exercises
     - Passes when
   * - ``pty-sessions``
     - sessions back to back, sshd's exit status
     - three PING/PONG sessions and one whose sshd exits with 7: four times ``client detected, sshd started``, ``sshd exited with status 0`` and then ``status 7``, ``waiting for a client`` after each
   * - ``pty-junk``
     - non-SSH input on the idle port
     - ``junk\nnotssh\x01\n`` starts nothing; the next banner starts a session, whose sshd saw none of it (``COUNT 0``)
   * - ``pty-new-client``
     - a banner while a session runs
     - ``sshd exited with status 0, new client detected``, then the new session answers PONG
   * - ``pty-restart``
     - a stop during a live session
     - SIGTERM ends the session and the broker within 2 s with ``sshd exited with status 0``; the next instance serves at once
   * - ``pty-stopped``
     - a client while the service is down
     - the banner that was written before the start begins nothing; a fresh one is served
   * - ``pty-sshd-arguments``
     - ``--`` on the command line
     - the stand-in, found by its bare name through the ``PATH`` compiled into the broker, is given ``-i``, then ``-oBanner=/none -e``, then the broker's three options, in that order and nothing more
   * - ``pty-stop-idle``
     - a stop while waiting for a client
     - ``osashcom: stopping.`` on the port, and the broker is gone within 1.5 s
   * - ``pty-stop-stalled``
     - a stop while the client reads nothing
     - exit after 4.5 to 7 s with ``the client stopped taking data, dropping what is left`` and ``sshd exited with status 0``, nothing about a slow client
   * - ``pty-drain-slow``
     - a stop while the client reads 16 KiB every 0.75 s
     - exit after 5.8 to 30 s with no ``dropping`` line; the byte pattern lies whole on the port, and all of it, short of what the last read left behind
   * - ``pty-idle-line``
     - the idle line
     - the first after 0.6 to 1.6 s, the second 1.5 to 2.6 s later, two in all, and a banner that late is a session
   * - ``pty-banner-timeout``
     - a banner that never completes
     - ``discarded an incomplete banner line`` after 9 to 12 s, and the next banner is a session
   * - ``pty-banner-grace``
     - a packet ending in a byte that can begin a banner
     - the byte is with sshd 25 ms to 1.5 s after the port fell silent (the stand-in notes ``partial line 6``); a banner in two parts 25 ms apart is a new client all the same; a candidate not completed within the grace is data (``COUNT 9``)

Run side by side, as Meson does, they take about 10 s.
Two things differ from a real port: the pty holds about 11 KiB for a reader that stalls, so the floods are 2 MiB; and the exclusivity the broker leaves on the slave outlives it for as long as the master is open, so ``pty-restart`` gives the next instance a pty of its own.

Automated tests with the VM
---------------------------

``stress.py`` runs these; each takes a session through the emulated UART.

.. list-table::
   :header-rows: 1
   :widths: 13 17 40 30

   * - Test
     - Exercises
     - Procedure
     - Passes when
   * - ``sessions``, ``sessions-nogap``
     - back-to-back sessions without a restart in between
     - 20 sessions ``echo OK<i>`` 0.1 s apart, then 10 with no gap
     - all succeed; the slowest session time is reported
   * - ``kill-reconnect``
     - stale session left behind by an abruptly killed client
     - ``ssh 'sleep 60'``, after 2 s SIGKILL of ssh *and* its connector (process group), then at once ``echo AFTER_KILL``; three times
     - every retry succeeds; latency is reported (the new client's banner replaces the stale session)
   * - ``kill-ssh-only``
     - the connector outlives its parent and still delivers the tail (SIGHUP immunity)
     - kill only the ssh process, leave ``vbox-comconn`` running; reconnect; three times
     - every retry succeeds and no connector process is left a second later
   * - ``concurrent``
     - VirtualBox's single-connection limit
     - while ``sleep 5; echo FIRST`` runs, start a second client
     - the second client fails within 4 s, the first prints ``FIRST``, a third session works
   * - ``transfer``
     - bulk data in both directions, shaping
     - 1 MB upload through stdin (sha1), 1 MB download (sha1), overrun counter before and after
     - both sha1 match and 0 characters were dropped; KB/s are reported
   * - ``load``
     - shaping margin
     - the same upload with the guest's vCPU saturated by a busy loop
     - sha1 matches and 0 characters were dropped
   * - ``pty``
     - interactive terminal sessions
     - ``ssh -tt 'tty; echo TERM=$TERM'``
     - a pts and a TERM are reported
   * - ``storm``
     - many clients within a second
     - six clients started 0.25 s apart
     - at least one succeeds (the others are refused while the previous session still runs) and the service is usable right afterwards
   * - ``soak``
     - everything together over time
     - 40 sessions alternating exec, 20 KB download, pty, journal read, with random gaps of 0 to 1 s
     - 0 failures, 0 dropped characters
   * - ``rekey``
     - key exchange inside a busy session
     - 400 KB up and down with ``-o RekeyLimit=32k``
     - both sha1 match
   * - ``multiplex``
     - several channels in one connection (ControlMaster)
     - 4 concurrent channels, each downloading 80 to 83 KB
     - 4 of 4 payloads intact
   * - ``junk``
     - non-SSH input on the idle port
     - 3 s after a session ended a detached job writes ``junk\nnotssh\x01\n`` to ``/dev/ttyS1``; the next session reads the journal
     - no ``client detected`` was logged for the garbage
   * - ``keepalive``, ``keepalive+ssh``
     - the idle line, and the reaping of a dead client it triggers
     - a plain TCP client connects and reads.
       It closes only after the whole line has arrived and a short pause, because a client that hangs up while the port is still sending can take VirtualBox's serial backend down; then ssh
     - the idle line is seen within about 8 s; ssh works right after that client disconnects

Manual tests with the VM
------------------------

Delayed banner
~~~~~~~~~~~~~~

``contrib/tests/delayed-banner.sh``: the client's own banner is held back for 9 s (``contrib/tests/delay-proxy.py``), longer than the idle interval, so the idle line arrives before the server's version string.
Passes when ``ssh -v`` logs ``kex_exchange_identification: banner line 1: osashcom: waiting for SSH version 2+ client banner.``, then ``Remote protocol version 2.0``, then ``DELAYED_BANNER_OK``.

Client while the service is stopped
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

``systemctl stop osashcom@ttyS1``, an attempt, ``systemctl start``.
Passes when the attempt fails with ``Connection timed out during banner exchange`` (about 15 s; its banner was flushed when the port is reopened) and the next attempt after ``active`` succeeds.

Restart during a live session
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

``systemctl restart`` while ``ssh 'sleep 40'`` runs.
Passes when that session ends within a few seconds on the VM (its sshd is given EOF and leaves at once; the client's ``ssh`` gives up about 8 s later instead of hanging) and the next session works at once.
The same holds for ``systemctl stop`` and for ``service osashcom stop``.

Stop while the client reads nothing
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Four downloads share one multiplexed ssh connection whose ProxyCommand is ``contrib/tests/stall-proxy.py``, with ``PIDFILE=/tmp/stall.pid LOG=/tmp/stall.log`` in its environment: ``ssh -M -S /tmp/mux -o ControlPersist=yes -f -N root@ocvm``, then ``ssh -S /tmp/mux root@ocvm 'head -c 8000000 /dev/zero' >/dev/null`` four times in the background.
The connector relays like ``vbox-comconn`` but stops reading after 64 KiB.
One channel alone would not block the port, since its 2 MB of window fit into the socket buffers before the guest is; four do not.
Once the ``tx`` counter in ``/proc/tty/driver/serial`` stands still, ``systemctl restart osashcom@ttyS1`` through the console.

Passes when the restart takes about 5 s and the journal shows ``Received Terminated, stopping.``, five seconds later ``the client stopped taking data, dropping what is left``, then ``sshd exited``, with the new instance ``waiting for a client`` right behind, and the next session works.
Then ``kill -USR2 $(cat /tmp/stall.pid)``: the connector reads what is left and closes the connection only after the new instance's idle line has arrived (as in the ``keepalive`` test), and the multiplexed ssh ends.
With a plain ``close()`` of the port this restart took 35 s instead: the drain's 5 s and 30 s in the kernel's wait for its transmit buffer.

A client that trickles instead cannot be shown this way: VirtualBox writes to its client again only after about half a megabyte has left its socket, because ``DrvTCP`` waits for the socket to report room, which Linux does once the free space is at least half the queued data (about 465 KB of the 2.6 MB send buffer it had).
So ``kill -USR1`` with a small ``RESUME`` ends in the same five seconds, while ``RESUME=1048576:3`` in the connector's environment lets the first burst, two seconds into the stop, finish the drain: the restart takes 3.7 s and no ``dropping`` line appears.
A drain that goes on because the port keeps taking a little cannot be had through VirtualBox, only on a pty.

Reboot with a stale VirtualBox connection
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

This is the "port dead after boot" case.
With the service stopped, a raw TCP client sends data and disconnects; then ``systemctl reboot``; after boot the first ssh attempt is made without touching the console.
Passes when that attempt succeeds: the service starts, the port is opened and the idle write makes VirtualBox reap the dead client.
If the stale data looked like banners (it does in this test), the journal shows one short-lived bogus sshd (``Bad packet length 1397966893``, exit within 10 ms) before the real client's session; that is expected.

By hand
~~~~~~~

``socat -,cfmakeraw,escape=0xf tcp:localhost:2331`` shows ``osashcom: waiting for SSH version 2+ client banner.`` within 8 s, and ssh works after it is closed.

Unshaped bulk upload
~~~~~~~~~~~~~~~~~~~~

Negative, expected to fail: ``vbox-comconn --ospeed 0`` with 2 MB or more.
The guest's overrun counter rises by several hundred thousand characters and the session hangs or fails: the emulated UART has no flow control, which is why the connector shapes traffic.
Not a defect of ``osashcom``.
