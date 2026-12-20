/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stddef.h>

/* Wait for clients on the port and relay each one to an sshd of
 * its own, until a stop signal arrives. The sshd gets the command line
 * that followed `--`, see sshd_set_command().
 * Returns a negative errno when the port failed.
 */
int relay_run(int port, int signal_fd, const char *path,
              char *const *sshd_argv, size_t sshd_argc);
