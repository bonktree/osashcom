================
SysV init script
================

(This was only ever reviewed by large language model agents.)

``etc/init.d/osashcom.in`` is the SysV init script for machines that boot with a SysV init (only tested on ALT's variety of SysV rc).
It runs a small supervisor that restarts the broker one second after it exits, sends the broker's output to syslog (``logger``), keeps ``TERM=dumb`` for the sessions, and on ``stop`` terminates the broker and hangs up the sshd it started.
The port is configured in ``@SYSCONFDIR@/sysconfig/osashcom`` (``DEVICE=ttyS1``).

The script is the Python prototype's init script, which it had as ``serial-sshd``, under other names: ``NAME=osashcom``, ``DAEMON=@PREFIX@/bin/osashcom``, config ``@SYSCONFDIR@/sysconfig/osashcom``, which ``etc/meson.build`` substitutes.
The only other difference is ``clean_orphans()``, which looks for the daemon itself now (``pgrep -f "^$DAEMON $PORT$"``) instead of the interpreter running the prototype.
``osashcom``'s script was put through the main checks the same way on 2026-12-16, with the unit stopped and the port to itself: ``start`` shows "[ DONE ]" and the pidfile holds the supervisor with ``logger -t osashcom`` and the daemon as its children; ``status`` says running (rc 0); ``start`` again says "already running"; ssh through the instance works with ``TERM=dumb``, and the daemon's lines are in ``/var/log/messages``; ``stop`` during a live session ends the client's ssh within about 7 s and leaves no daemon, supervisor or logger, pidfile or lockfile; ``status`` says stopped (rc 3).
``chkconfig``, ``condrestart`` and the orphan cases were not repeated for it.

Actions: ``start``, ``stop``, ``restart``, ``condrestart``, ``condstop``, ``status``.

The init script is tested without taking the serial port away from the systemd unit for long:

* ``contrib/tests/pty-bridge.py`` (copied to ``/tmp`` on the VM) stands in for VirtualBox's serial TCP server: it opens a pty, keeps both ends open, prints the slave name (``pts/N``) and bridges a TCP listener on 127.0.0.1:2341 to it, one client at a time.
  The sysconfig file is set to ``DEVICE=pts/N`` so the init script manages a broker on the pty while the unit keeps ``/dev/ttyS1``.

* The host reaches 2341 through ``ssh -L`` over the serial link, with ``vbox-comconn`` as ProxyCommand::

      ssh -f -N -o ProxyCommand='/path/to/vbox-comconn localhost 2331' \
          -o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
          -o ConnectTimeout=10 -L 127.0.0.1:2341:127.0.0.1:2341 root@ocvm

  and the test sessions use ``vbox-comconn localhost 2341`` as ProxyCommand.
  Because the link takes one connection at a time, every other command to the VM has to share that ssh connection (``ControlMaster``), otherwise it is refused.

The checks below were made on the prototype's script (2026-12-15, script sha1 ``74e665b7818fd9af2f50f7e9bccebbdc59f22a6a``), which the record calls the wrapper:

.. list-table::
   :header-rows: 1
   :widths: 28 72

   * - Check
     - Result
   * - ``start``
     - pidfile holds the supervisor (``/bin/sh /etc/init.d/serial-sshd supervise``), its children are ``logger -t serial-sshd`` and the wrapper; lockfile created; "Starting serial-sshd service: [ DONE ]"
   * - ``status`` while running
     - ``serial-sshd is running``, rc 0
   * - ``start`` again
     - "already running", rc 0, no second instance
   * - ssh through the instance
     - works; ``TERM=dumb`` in the session as with the unit
   * - logging
     - wrapper's lines appear in syslog (``/var/log/messages`` on this VM: ``serial-sshd: serial-sshd: waiting for a client on ...``)
   * - wrapper killed with SIGKILL
     - new wrapper after 1.1 s, next session works
   * - ``stop`` during a live session
     - sshd of the instance gone, the client's ssh ends (rc 255) instead of hanging, no wrapper, supervisor or logger left; pidfile, lockfile and FIFO removed
   * - ``status`` when stopped
     - ``serial-sshd is stopped``, rc 3
   * - ``stop`` again
     - "not running", rc 0
   * - ``condrestart`` when stopped
     - no-op, rc 0
   * - ``start``, ``restart``, ``condrestart`` when running
     - new wrapper pid each time, rc 0
   * - supervisor killed with SIGKILL, then ``start``
     - the orphaned wrapper is cleaned up, exactly one new instance, sessions work
   * - ``condstop``
     - stops when running, rc 0 also when stopped
   * - unknown action
     - usage line, rc 1
   * - ``chkconfig --list serial-sshd``
     - header accepted ("supports chkconfig, but is not referenced in any runlevel")

On the real port (unit stopped for about a minute, then started again): ``start`` → ``status`` running, wrapper on ``/dev/ttyS1``, syslog lines present, and ``python3 contrib/tests/stress.py --quick sessions kill-reconnect concurrent transfer keepalive`` passed all 7 checks through the init script's instance.
Afterwards the unit was active and enabled again and the script was left installed but not referenced in any runlevel.
