/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stddef.h>
#include <sys/types.h>

#include "osashcom.h"

/* What may follow `--` on osashcom's command line: sshd's executable and
 * its options, no more than SSHD_COMMAND_MAX words. Neither `-i` nor the
 * options the broker needs itself are among them: the broker puts `-i`
 * right behind the executable and its own options last. The command line
 * is a fixed array, so there is a limit at all.
 */
#define SSHD_COMMAND_MAX 64u

/* Room on sshd's command line for the options the broker needs itself;
 * sshd.c has them, and checks that they fit.
 */
#define SSHD_OPTIONS_MAX 8u

typedef struct Sshd {
        /* Zero while no sshd is running. */
        pid_t pid;
        /* Our end of sshd's stdin, -EBADF once closed: sshd reads EOF. */
        int in_w;
        /* Our end of sshd's stdout, -EBADF once closed. */
        int out_r;
        /* The command line sshd is run with, in this order: the executable,
         * SSHD_PATH unless `--` named one; `-i`; what else followed `--`;
         * the options the broker needs; the end. sshd_set_command() fills
         * it in, once, before the first session. No variable-length array
         * and no heap, so it is of a fixed size.
         */
        char *arguments[SSHD_COMMAND_MAX + 2 + SSHD_OPTIONS_MAX + 1];
} Sshd;

#define SSHD_NONE { .pid = 0, .in_w = -EBADF, .out_r = -EBADF }

/* Fill the command line in, once, before the first session: command[0]
 * is the executable and the rest its options, or SSHD_PATH alone when
 * count is 0. Returns -E2BIG when there are more than SSHD_COMMAND_MAX
 * words.
 */
int sshd_set_command(Sshd *s, char *const *command, size_t count);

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
