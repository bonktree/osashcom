## Testing `serial-sshd`

All tests drive the real thing from the host: ssh sessions through
`bin/vbox-comconn` (as ProxyCommand, `contrib/vmssh` wraps the command) to the
VM's serial port, which VirtualBox exposes as a TCP server (`localhost:2331`).
Nothing is mocked; banners, key exchange, bulk data and the failures all cross
the emulated UART.

### Example setup

* VM: `bin/serial-sshd` installed as `/usr/local/bin/serial-sshd`,
  `serial-sshd@ttyS1` enabled and active, root logs in with a key.
* Host: python3 and the OpenSSH client.
* Runner: `python3 contrib/tests/stress.py [--quick] [--load] [--host HOST]
  [--port PORT] [--ssh-target USER@DEST] [--device ttyS1] [--uart N] [test ...]`.
  A full run takes about 3 minutes; `--quick` shrinks payloads and counts,
  `--load` adds the saturated-CPU test, named arguments select single tests.
  The runner leaves the service alone; on the VM it only creates and removes
  `/tmp/stress*.bin`, and for `load` a CPU hog `/tmp/stress-hog.sh`, which it
  stops again.
* Delays in the procedures below are chosen so that the preceding session has
  ended (a session takes about 0.5 s).

### Pass criteria common to all tests

* every ssh command exits 0 and prints its marker;
* the guest's serial buffer-overrun counter (`bo` on the UART's line of
  `/proc/tty/driver/serial`) does not grow: no byte was dropped between the
  emulated UART and sshd;
* `journalctl -u serial-sshd@ttyS1` shows no `Bad packet length`, no
  `message authentication code incorrect` and no
  `Timeout before authentication` for the test sessions.

### Automated tests

| Test | Exercises | Procedure | Passes when |
|------|-----------|-----------|-------------|
| `sessions`, `sessions-nogap` | back-to-back sessions without a restart in between | 20 sessions `echo OK<i>` 0.1 s apart, then 10 with no gap | all succeed; the slowest session time is reported |
| `kill-reconnect` | stale session left behind by an abruptly killed client | `ssh 'sleep 60'`, after 2 s SIGKILL of ssh *and* its connector (process group), then at once `echo AFTER_KILL`; three times | every retry succeeds; latency is reported (the new client's banner replaces the stale session) |
| `kill-ssh-only` | the connector outlives its parent and still delivers the tail (SIGHUP immunity) | kill only the ssh process, leave `vbox-comconn` running; reconnect; three times | every retry succeeds and no connector process is left a second later |
| `concurrent` | VirtualBox's single-connection limit | while `sleep 5; echo FIRST` runs, start a second client | the second client fails within 4 s, the first prints `FIRST`, a third session works |
| `transfer` | bulk data in both directions, shaping | 1 MB upload through stdin (sha1), 1 MB download (sha1), overrun counter before and after | both sha1 match and 0 characters were dropped; KB/s are reported |
| `load` | shaping margin | the same upload with the guest's vCPU saturated by a busy loop | sha1 matches and 0 characters were dropped |
| `pty` | interactive terminal sessions | `ssh -tt 'tty; echo TERM=$TERM'` | a pts and a TERM are reported |
| `storm` | many clients within a second | six clients started 0.25 s apart | at least one succeeds (the others are refused while the previous session still runs) and the service is usable right afterwards |
| `soak` | everything together over time | 40 sessions alternating exec, 20 KB download, pty, journal read, with random gaps of 0 to 1 s | 0 failures, 0 dropped characters |
| `rekey` | key exchange inside a busy session | 400 KB up and down with `-o RekeyLimit=32k` | both sha1 match |
| `multiplex` | several channels in one connection (ControlMaster) | 4 concurrent channels, each downloading 80 to 83 KB | 4 of 4 payloads intact |
| `junk` | non-SSH input on the idle port | 3 s after a session ended a detached job writes `junk\nnotssh\x01\n` to `/dev/ttyS1`; the next session reads the journal | no `client detected` was logged for the garbage |
| `keepalive`, `keepalive+ssh` | the idle line, and the reaping of a dead client it triggers | a plain TCP client connects and just reads; then ssh | the idle line is seen within about 8 s; ssh works right after that client disconnects |

### Manual tests

**Delayed banner** (`contrib/tests/delayed-banner.sh`): the client's own
banner is held back for 9 s (`contrib/tests/delay-proxy.py`), longer than the
idle interval, so the idle line arrives before the server's version string.
Passes when `ssh -v` logs `kex_exchange_identification: banner line 1:
serial-sshd: waiting for SSH version 2+ client banner.`, then
`Remote protocol version 2.0`, then `DELAYED_BANNER_OK`.

**Client while the service is stopped**: `systemctl stop serial-sshd@ttyS1`,
an attempt, `systemctl start`. Passes when the attempt fails with
`Connection timed out during banner exchange` (about 15 s; its banner was
flushed when the port is reopened) and the next attempt after `active`
succeeds.

**Restart during a live session**: `systemctl restart` while
`ssh 'sleep 40'` runs. Passes when that session ends within a few seconds
(its sshd is killed) and the next session works at once.

**Reboot with a stale VirtualBox connection** (the "port dead after boot"
case): with the service stopped, a raw TCP client sends data and disconnects;
then `systemctl reboot`; after boot the first ssh attempt is made without
touching the console. Passes when that attempt succeeds: the service starts,
the port is opened and the idle write makes VirtualBox reap the dead client.
If the stale data looked like banners (it does in this test), the journal
shows one short-lived bogus sshd (`Bad packet length 1397966893`, exit within
10 ms) before the real client's session; that is expected.

**By hand**: `socat -,cfmakeraw,escape=0xf tcp:localhost:2331` shows
`serial-sshd: waiting for SSH version 2+ client banner.` within 8 s, and
ssh works after it is closed.

**Unshaped bulk upload** (negative, expected to fail): `vbox-comconn --ospeed 0`
with 2 MB or more. The guest's overrun counter rises by several hundred
thousand characters and the session hangs or fails: the emulated UART has no
flow control, which is why the connector shapes traffic. Not a `serial-sshd`
defect.
