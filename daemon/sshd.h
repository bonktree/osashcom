/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <sys/types.h>

#include "osashcom.h"

typedef struct Sshd {
        /* Zero while no sshd is running. */
        pid_t pid;
        /* Our end of sshd's stdin, -EBADF once closed: sshd reads EOF. */
        int in_w;
        /* Our end of sshd's stdout, -EBADF once closed. */
        int out_r;
} Sshd;

#define SSHD_NONE { .pid = 0, .in_w = -EBADF, .out_r = -EBADF }

/* Start sshd -i for one client. Its input and output are non-blocking
 * pipes; its stderr is ours. Returns a negative errno and logs it when
 * sshd cannot be run, in which case nothing is left running.
 */
int sshd_start(Sshd *s);

/* End the session: sshd gets EOF, then SIGTERM, then SIGKILL; it is reaped
 * and its exit is logged, followed by note when given. Anything it still
 * writes is dropped.
 */
void sshd_stop(Sshd *s, const char *note);
