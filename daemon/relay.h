/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

/* Wait for clients on the port and relay each one to an sshd of
 * its own, until a stop signal arrives. Returns a negative errno
 * when the port failed.
 */
int relay_run(int port, int signal_fd, const char *path);
