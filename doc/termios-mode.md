# Termios mode set by `serial-sshd`

`set_port_mode()` is the only place where `serial-sshd` touches
the port's line discipline.
It puts the port into a fully transparent 8-bit mode once, at startup,
and the port then stays open for the life of the process
(sessions run over pipes to `sshd -i`, see `README.md`).
This document explains why every change we make is needed.

```python
def set_port_mode(fd):
    mode = termios.tcgetattr(fd)
    mode[IFLAG] = mode[OFLAG] = mode[LFLAG] = 0
    mode[CFLAG] &= ~(termios.PARENB | termios.CSIZE)
    mode[CFLAG] |= termios.CS8
    mode[CC] = list(mode[CC])
    mode[CC][termios.VMIN] = 1
    mode[CC][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSAFLUSH, mode)
```

## The open flags (context, not termios)

See Python pseudocode:

```python
    OPEN_FLAGS = os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK
    ...
    fd = os.open(path, OPEN_FLAGS)
    set_port_mode(fd)
```

`serial-sshd` opens the device with `O_NONBLOCK`.
As a result, `read()` and `write()` never block: they return `EAGAIN` when there is nothing to read or when the transmit queue is full.
The relay loop waits in `select()` instead, so it can serve both directions at once.
A blocking write to the port (the Linux kernel's 4 KiB transmit buffer is full because the client is not draining) would stop the wrapper from reading, the tty input buffers would fill up and the kernel would start dropping received characters.

## Why nothing can be inherited

SSH is a binary protocol: after the identification string every byte in both
directions is encrypted, so any value from 0x00 to 0xFF can occur anywhere.
The port must therefore be a byte pipe.
The mode the port has when the wrapper starts is never a byte pipe:

* The Linux kernel's initial mode for a serial port is not in any way raw.
  `tty_std_termios` (`drivers/tty/tty_io.c`)
  sets `ICRNL | IXON` on input, `OPOST | ONLCR` on output
  and `ISIG | ICANON | IEXTEN | ECHO | ECHOE | ECHOK | ECHOCTL | ECHOKE` locally;
  the serial core overrides the line settings with `B9600 | CS8 | CREAD | HUPCL |
  CLOCAL` (`init_termios` in `drivers/tty/serial/serial_core.c`).
* If systemd is used, the bundled unit sets `TTYReset=yes`,
  so systemd re-applies a "cooked" mode right before `ExecStart`
  (`exec_context_tty_reset` in `src/core/execute.c`, calling
  `terminal_reset_ioctl` in `src/basic/terminal-util.c`): it sets
  `ICRNL | IMAXBEL | IUTF8`, adds `OPOST | ONLCR`, sets `lflag`
  to `ISIG | ICANON | IEXTEN | ECHO | ECHOE | ECHOK | ECHOCTL | ECHOKE`,
  restores the control characters, sets `VMIN = 1` and `VTIME = 0`,
  and only clears `IGNBRK | BRKINT | ISTRIP | INLCR | IGNCR | IUCLC`.
  Everything else is left as it was.
* Any other program that had the port open (a getty, or a manually run `stty`)
  may have changed any of the remaining bits.

In "cooked" mode the client's identification string `SSH-2.0-OpenSSH_9.6\r\n`
would arrive as `SSH-2.0-OpenSSH_9.6\n\n` (ICRNL), the server's banner would be
sent as `SSH-2.0-OpenSSH_9.6\r\r\n` (ONLCR), every byte received would be echoed
back to the client (ECHO), and reads would only return at line boundaries
(ICANON). So the function does not rely on any inherited bit: it zeroes the three
software-processing fields outright and fixes the hardware field explicitly.

## The structure being edited

`termios.tcgetattr(fd)` returns a list of seven items:

| Index | Field   | Contents                                                        |
|-------|---------|-----------------------------------------------------------------|
| 0     | `iflag` | input flags: what the line discipline does to received bytes    |
| 1     | `oflag` | output flags: what it does to bytes before transmitting them    |
| 2     | `cflag` | control flags: character framing, parity, flow control, baud    |
| 3     | `lflag` | local flags: line discipline behaviour (echo, signals, lines)   |
| 4, 5  | `ispeed`, `ospeed` | input and output baud rate (constants `B9600` etc.)  |
| 6     | `cc`    | list of 32 control characters, indexed by `VMIN`, `VTIME`, ...  |

On Linux `VMIN` is index 6 and `VTIME` is index 5 of the `cc` list
(`include/uapi/asm-generic/termbits.h`).

## Input flags: `mode[IFLAG] = 0`

Setting the whole field to zero clears every input flag. The ones defined on Linux:

| Flag      | When set                                                           | Why it must be off here                                                                                     |
|-----------|--------------------------------------------------------------------|-------------------------------------------------------------------------------------------------------------|
| `IGNBRK`  | Ignore break conditions on input.                                  | No breaks are generated on this link; cleared so the mode does not depend on it.                             |
| `BRKINT`  | Flush the queues and generate `SIGINT` on a break condition.       | A break must never flush pending session data. With both break flags clear a break is delivered as a `0x00` byte, which the SSH MAC would detect instead of silently losing data. |
| `IGNPAR`  | Ignore bytes received with parity or framing errors.               | Would remove bytes from the stream without a trace.                                                          |
| `PARMRK`  | Pass bytes with errors up preceded by `0xFF 0x00` (and a real `0xFF` as `0xFF 0xFF`). | Inserts bytes into the stream.                                                                        |
| `INPCK`   | Enable input parity checking.                                      | No parity on this line (see `PARENB` below); errors would be flagged in the byte stream.                     |
| `ISTRIP`  | Strip the eighth bit of every input character.                     | Destroys every byte above `0x7F`, i.e. half of all encrypted traffic.                                        |
| `INLCR`   | Translate NL to CR on input.                                       | Corrupts the stream (`0x0A` becomes `0x0D`).                                                                 |
| `IGNCR`   | Ignore CR on input.                                                | Removes bytes; the identification string itself contains a CR.                                               |
| `ICRNL`   | Translate CR to NL on input.                                       | Corrupts the stream (`0x0D` becomes `0x0A`). Set by the kernel default and by systemd's reset.                |
| `IUCLC`   | Map uppercase to lowercase on input (legacy; Linux applies it only while `IEXTEN` is set too). | Corrupts the stream.                                                                   |
| `IXON`    | `XON`/`XOFF` output control: a received `0x13` (Ctrl-S) pauses output, `0x11` (Ctrl-Q) resumes it, and both bytes are consumed. | Encrypted traffic contains `0x13` and `0x11` randomly (each with probability 1/256): output would stall and the stream would lose bytes. Set by the kernel default. |
| `IXANY`   | Any received character restarts paused output.                     | Meaningless without `IXON`; cleared with it.                                                                 |
| `IXOFF`   | Input flow control: transmit `XOFF` when the input queue is nearly full and `XON` when there is room again. | Linux's line discipline never raises it for a serial port, and a peer that honoured those bytes would find them inside its SSH stream; cleared so the mode does not depend on that. |
| `IMAXBEL` | In canonical mode, ring the bell when the input buffer is full instead of flushing the line. | Canonical mode only; set by systemd's reset, cleared with the field.                                         |
| `IUTF8`   | Input is UTF-8: erase removes whole multibyte characters.          | Canonical mode only; set by systemd's reset, cleared with the field.                                         |

## Output flags: `mode[OFLAG] = 0`

| Flag      | When set                                                           | Why it must be off here                                                                     |
|-----------|--------------------------------------------------------------------|---------------------------------------------------------------------------------------------|
| `OPOST`   | Enable output processing (the flags below apply only then).        | Output must be transmitted byte for byte. Set by the kernel default and by systemd's reset. |
| `OLCUC`   | Map lowercase to uppercase on output (legacy).                     | Corrupts the stream.                                                                        |
| `ONLCR`   | Map NL to CR-NL on output.                                         | Doubles every `0x0A` into `0x0D 0x0A`; the server banner would end in `\r\r\n`. Set by the kernel default and by systemd's reset. |
| `OCRNL`   | Map CR to NL on output.                                            | Corrupts the stream.                                                                        |
| `ONOCR`   | Do not output CR at column 0.                                      | Removes bytes.                                                                              |
| `ONLRET`  | NL also performs the carriage-return function.                     | Alters the stream.                                                                          |
| `OFILL`   | Use fill characters for delays instead of a timed delay.           | Inserts bytes.                                                                              |
| `OFDEL`   | The fill character is DEL instead of NUL.                          | Meaningless without `OFILL`.                                                                |
| `NLDLY`, `CRDLY`, `TABDLY`, `BSDLY`, `VTDLY`, `FFDLY` | Delay or expansion selections after NL, CR, TAB, BS, VT, FF (`XTABS` is the tab-expansion value of `TABDLY`). | Only meaningful with `OPOST`; zeroed with the field so that no expansion or delay is selected. |

## Local flags: `mode[LFLAG] = 0`

| Flag       | When set                                                                      | Why it must be off here                                                                                       |
|------------|-------------------------------------------------------------------------------|---------------------------------------------------------------------------------------------------------------|
| `ISIG`     | The `INTR` (Ctrl-C), `QUIT` (Ctrl-\) and `SUSP` (Ctrl-Z) characters are interpreted.           | Those bytes are removed from the stream, the input and output queues are flushed (`isig()` in `n_tty.c`) and a signal is sent to the tty's foreground process group. The port has none (`O_NOCTTY`), but the data is lost. Encrypted traffic contains `0x03`, `0x1C` and `0x1A` randomly. Set by the kernel default and by systemd's reset. |
| `ICANON`   | Canonical (line) mode: reads return one line at a time, erase and kill editing is applied, `EOF` (Ctrl-D) ends a read, lines are limited to 4095 characters. | Binary data contains no lines: reads would stall until a newline happens to arrive, editing characters would alter the data, Ctrl-D would look like end of file, and long runs without `0x0A` would be cut. Set by the kernel default and by systemd's reset. |
| `XCASE`    | Legacy case presentation for canonical mode.                                   | Canonical mode only; cleared with the field.                                                                   |
| `ECHO`     | Echo received characters back to the output.                                   | Every byte the client sends would be sent back to it, interleaved with sshd's output. Set by the kernel default and by systemd's reset. |
| `ECHOE`    | Erase character and previous character visually.                               | Echo variant; only meaningful with `ICANON` and `ECHO`.                                                        |
| `ECHOK`    | Echo the kill character, then a newline.                                       | Echo variant.                                                                                                 |
| `ECHONL`   | Echo NL even when `ECHO` is off.                                               | Echo variant; would add bytes to the output even with `ECHO` clear.                                            |
| `ECHOCTL`  | Echo control characters as `^X`.                                               | Echo variant.                                                                                                 |
| `ECHOPRT`  | Echo erased characters as they are erased.                                     | Echo variant.                                                                                                 |
| `ECHOKE`   | Erase a whole killed line on the screen.                                       | Echo variant.                                                                                                 |
| `FLUSHO`   | State bit: output is being flushed (set by the `DISCARD` character, Ctrl-O).   | A leftover state, not a configuration; zeroed so output starts unflushed.                                      |
| `NOFLSH`   | Do not flush the queues when `ISIG` generates a signal.                        | Only meaningful with `ISIG`.                                                                                  |
| `TOSTOP`   | A background process writing to the tty gets `SIGTTOU`.                        | Would stop the wrapper's writes if the port ever became a controlling terminal with the wrapper in a background process group. |
| `PENDIN`   | State bit: retype pending input at the next read (set by `REPRINT`, Ctrl-R).   | A leftover state; zeroed.                                                                                      |
| `IEXTEN`   | Extended input processing: `LNEXT` (Ctrl-V), `REPRINT` (Ctrl-R), `DISCARD` (Ctrl-O), `WERASE` (Ctrl-W). | Those bytes are consumed and alter the data. Set by the kernel default and by systemd's reset.           |
| `EXTPROC`  | External processing: the line discipline passes input through without processing it (meant for terminal multiplexers). | Not applicable; cleared so the mode is self-contained and the behaviour is defined by the flags above, not by a bypass. |

## Control flags: `mode[CFLAG] &= ~(PARENB | CSIZE)`, then `mode[CFLAG] |= CS8`

Only the character framing is forced; the rest of the hardware configuration is
kept as found, because transparency does not depend on it.

| Flag      | Action   | Meaning                                                          | Why                                                                                                   |
|-----------|----------|------------------------------------------------------------------|-------------------------------------------------------------------------------------------------------|
| `PARENB`  | cleared  | Generate and check a parity bit.                                 | SSH needs all 8 bits of the character for itself, so none can be spent on a parity bit; on an error-free link parity could only do harm (bytes dropped or marked, see `IGNPAR` and `PARMRK`). |
| `CSIZE`   | cleared  | Mask selecting the character size (`CS5` to `CS8`).              | Cleared first so that setting `CS8` cannot combine with an inherited size into an invalid value.       |
| `CS8`     | set      | 8 data bits per character.                                       | The protocol is 8-bit; 7 data bits would strip every byte above `0x7F`.                                |

Kept as found (values observed on the VM in brackets):

| Flag               | Meaning                                                     | Why it is kept                                                                                              |
|--------------------|-------------------------------------------------------------|-------------------------------------------------------------------------------------------------------------|
| `CBAUD`, `CIBAUD`  | Output and input baud rate (`B9600`). | This is the line's configuration, not a property of the protocol: on a real port it is the bit rate, with the VirtualBox backend it has no effect on throughput (no throttling by baud rate). It is left at the system's setting for the port, and so are `ispeed`/`ospeed` (indices 4 and 5). |
| `CREAD`            | Receiver enabled.                                           | Required; it is set by the kernel's serial default and by systemd's reset. Without it no input would arrive. |
| `HUPCL`            | Drop DTR and RTS when the last descriptor is closed.        | Irrelevant while the wrapper holds the port; at wrapper exit a hangup of the line is the desired outcome.   |
| `CLOCAL`           | Ignore modem control lines: no hangup on loss of carrier, `open()` does not wait for carrier. | Required by a daemon that holds the port open permanently: a carrier drop must not hang up the tty under it. It is set by the kernel's serial default and kept by systemd's reset, so it is trusted as found. |
| `CRTSCTS` | RTS/CTS hardware flow control: stop transmitting while CTS is not asserted. | Flow control changes the pace of the bytes, not the bytes themselves, so transparency does not require it to be off. It is left to the system's configuration for the port. With the VirtualBox backend CTS is permanently asserted and the flag makes no difference. On a real port, or behind a serial server that emulates the modem lines, clearing it would remove working flow control that the administrator may rely on: the kernel then holds back the transmitter while CTS is low, which the relay loop handles like any other slow consumer. Software flow control is a different matter, see `IXON` and `IXOFF` above. |
| `CSTOPB`, `PARODD` | Two stop bits; odd instead of even parity. | Only meaningful with two-stop-bit framing or with `PARENB`, which is cleared; both are clear on this port. |

On this VM the control flags are the same before and after (`0xD0CBD`, i.e. `CIBAUD
= B9600`, `CBAUD = B9600`, `CLOCAL`, `HUPCL`, `CREAD`, `CS8`, with `CRTSCTS`
clear), so here the two statements only remove a dependency on the inherited
character size and parity, for example a `stty cs7 parenb` issued on the port by
someone else.

The remaining `cc` entries (`VINTR`, `VERASE`, `VSTART`, ...) are not changed.
They are interpreted only under `ISIG`, `ICANON`, `IEXTEN` and `IXON`, all of
which are off.

## Read timing: `VMIN = 1`, `VTIME = 0`

`VMIN` and `VTIME` say when a read returns in non-canonical mode (they are
ignored in canonical mode):

| `MIN` | `TIME` | A blocking `read()` returns ...                                                |
|-------|--------|--------------------------------------------------------------------------------|
| > 0   | > 0    | as soon as `MIN` bytes have arrived, or when `TIME` (0.1 s units) elapses between two bytes after the first one. |
| > 0   | = 0    | when at least `MIN` bytes are available, with everything that is available, up to the requested count. No timer. |
| = 0   | > 0    | as soon as the first byte arrives, or after `TIME`; possibly with 0 bytes.     |
| = 0   | = 0    | immediately with whatever is available, possibly 0 bytes, which a caller cannot tell from end of file. |

`(1, 0)` is the safe case: a read never waits for more than the byte that has
already arrived, and never reports a false end of file.

With the descriptor opened `O_NONBLOCK` none of the four cases is in force:
`read()` returns `EAGAIN` if nothing has arrived and everything that has arrived
otherwise, regardless of `VMIN` and `VTIME`. The wrapper always waits in
`select()` before reading. The two assignments still serve a purpose: they pin
the non-blocking-safe semantics in case the serial port is ever reopened without
`O_NONBLOCK`, and they make the mode self-contained instead of depending on what
the previous owner left in these two slots.

## Applying the mode: `tcsetattr(fd, TCSAFLUSH, mode)`

We pass `TCSAFLUSH` to `tcsetattr()` so that pending output is transmitted and
pending input is discarded before the new mode takes effect.
The wrapper takes over the port when nobody is supposed to be connected:
whatever is already queued in the line discipline's read buffer was not
addressed to the session that is about to start (bytes a client sent while
the port was closed or between two sshd instances, leftovers of a previous
session).
An SSH stream must begin at a packet boundary, so it is
discarded rather than relayed.

What Linux 6.12 does for `TCSAFLUSH` (`set_termios()` in
`drivers/tty/tty_ioctl.c`): it waits until the tty write buffer is empty, resets
the line discipline's input and echo queues (`n_tty_flush_buffer()` in
`n_tty.c`), waits for the driver until the transmitter has drained, and only
then applies the new settings (`tty_set_termios()`).
`TCIFLUSH`, which
`read_banner()` calls with `tcflush()` before it starts waiting for each client,
performs the same reset of the line discipline queues at any time.

Neither call touches the emulated device's own queue, and neither has to. The
serial core reprograms the UART only when `cflag`, the speeds or the break and
parity input bits change (`uart_set_termios()` in `serial_core.c`), none of which
`set_port_mode()` alters in the normal case. The device's queue is flushed by the
register writes of the open path instead (`uart_port_activate()`, run by the
`os.open()` in `main()` after systemd's `TTYVHangup` shut the port down), so everything a
client sent before the wrapper was ready is gone at all three levels before the
first session starts. A client whose bytes straddle that instant loses them; that
is the one window in which a client has to retry.

## Resulting mode on the VM

Measured on `/dev/ttyS1` while the service was running (read-only `tcgetattr`),
compared with the mode the unit leaves at `ExecStart` at first boot (kernel
default, then systemd's `TTYReset`):

| Field   | Before `set_port_mode()`                                | After                        |
|---------|---------------------------------------------------------|------------------------------|
| `iflag` | `ICRNL \| IXON \| IMAXBEL \| IUTF8` (0x6500)            | 0                            |
| `oflag` | `OPOST \| ONLCR` (0x5)                                  | 0                            |
| `cflag` | `CIBAUD=B9600 \| CBAUD=B9600 \| CLOCAL \| HUPCL \| CREAD \| CS8` (0xD0CBD) | unchanged (0xD0CBD) |
| `lflag` | `ISIG \| ICANON \| IEXTEN \| ECHO \| ECHOE \| ECHOK \| ECHOCTL \| ECHOKE` (0x8A3B) | 0                  |
| `cc`    | `VMIN=1` (index 6), `VTIME=0` (index 5)                 | unchanged                    |
| speeds  | 9600 / 9600                                             | unchanged                    |

On a service restart the port already carries the wrapper's mode, so `IXON` is
absent from the "before" column; everything else is the same.

## Why not `tty.setraw()`

Python's `tty.setraw()` (`cfmakeraw()` in `Lib/tty.py`, 3.14) only clears a fixed list of flags and keeps the rest.
On the hardware side the two are equivalent: 8 data bits, no parity, everything else inherited.
On the software side, `setraw()` keeps, compared with `set_port_mode()`:

* on input: `IUCLC`, `IMAXBEL`, `IUTF8`;
* on output: every sub-flag, i.e. `OLCUC`, `OCRNL`, `ONLCR`, `ONOCR`, `ONLRET`, `OFILL`, `OFDEL` and the delay selections;
* locally: `ECHOPRT`, `FLUSHO`, `PENDIN`, `XCASE`, `EXTPROC`, `ECHOE`, `ECHOK`, `ECHOCTL`, `ECHOKE`, `NOFLSH`, `TOSTOP`;
Most of these are inert once `ICANON`, `ECHO`, `ISIG`, `IEXTEN`, `IXON` and `OPOST` are off.
Zeroing the three software fields is shorter than either list
and leaves no bit that a previous owner might have set; the only hardware bits
that matter for transparency (character size and parity) are fixed explicitly,
and the baud rate, which is irrelevant to the VirtualBox backend, is left alone.
