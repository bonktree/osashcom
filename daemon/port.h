/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

/* Open the character device in raw, non-blocking mode, exclusive to
 * this process, and wait until no other process holds an advisory lock
 * on it. Returns -EINTR when a stop signal arrives during the wait.
 */
int port_open(const char *path, int signal_fd);

/* Make the port a transparent 8-bit pipe. TCSAFLUSH discards what
 * was queued.
 */
int port_set_mode(int fd);

/* The line speed the port reports, in bits per second; 0 when it hangs
 * up, does not tell, or names a speed that is not one of the usual.
 */
unsigned long port_speed(int fd);

/* Throw away what the kernel has not sent on the port yet.
 */
void port_oflush(int fd);

/* Close the port. The close of a tty waits, without a time limit, for
 * the kernel to send what is still in its transmit buffer, which a port
 * that takes nothing more turns into a hang right behind a drain that
 * has given that port up. So the buffer gets the drain's time to empty,
 * as long as it keeps shrinking, and what is left is thrown away.
 */
void port_close(int fd);
