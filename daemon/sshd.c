/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "sshd.h"

#include "compiler.h"
#include "io_loop.h"

/* sshd -i serves exactly one connection on its standard streams;
 * the options end a session whose client has abruptly vanished.
 */
static char *const sshd_arguments[] = {
        SSHD_PATH,
        "-i",
        "-o", "LoginGraceTime=30",
        "-o", "ClientAliveInterval=15",
        "-o", "ClientAliveCountMax=2",
        NULL,
};

/* Wait up to timeout for sshd to exit and collect its status. Its output
 * is read and dropped meanwhile, so that sshd, which cannot write to a
 * full pipe, never fails to reach its exit. The waits are short: a client
 * that reconnects right behind a session should not wait for this.
 */
static bool sshd_wait(Sshd *s, usec_t timeout, int *ret_status) {
        usec_t deadline = now_usec() + timeout;

        for (;;) {
                pid_t p = intr_retry(waitpid(s->pid, ret_status, WNOHANG));

                if (p == s->pid)
                        return true;
                if (p < 0) {
                        /* Nobody left to wait for. */
                        *ret_status = 0;
                        return true;
                }
                if (now_usec() >= deadline)
                        return false;

                if (s->out_r < 0) {
                        (void) sleep_usec(10 * 1000);
                        continue;
                }

                struct pollfd pfd = { .fd = s->out_r, .events = POLLIN };
                int n = poll(&pfd, 1, 10);

                /* An empty pipe with no writer left is reported through POLLHUP
                 * only.
                 */
                if (n > 0 && (pfd.revents & (POLLIN | POLLHUP))) {
                        uint8_t sink[4096];
                        if (read_retry(s->out_r, sink, ARRAY_SIZE(sink)) == 0)
                                /* Nothing more will come. */
                                take_fd_close(&s->out_r);
                }
        }
}

int sshd_start(Sshd *s) {
        int to_server[2] = { -EBADF, -EBADF }, from_server[2] = { -EBADF, -EBADF },
                report[2] = { -EBADF, -EBADF };
        int r;

        assert(s->pid == 0 && s->in_w < 0 && s->out_r < 0);

        if (pipe(to_server) < 0) {
                r = log_error_errno(errno, "data pipe: %m");
                goto fail;
        }
        if (pipe(from_server) < 0) {
                r = log_error_errno(errno, "data pipe: %m");
                goto fail;
        }
        /* exec() closes one end; anything else that comes through is the
         * errno of a failed exec().
         */
        if (pipe(report) < 0) {
                r = log_error_errno(errno, "pipe: %m");
                goto fail;
        }
        if (fd_cloexec(report[1]) < 0) {
                r = log_error_errno(errno, "fcntl: %m");
                goto fail;
        }

        /* O_NONBLOCK is a property of the open file description, and our ends of
         * the pipes are descriptions of their own: sshd's ends stay blocking. Set
         * before the fork, so that nothing is left running when it fails.
         * FD_CLOEXEC is copied to the child, which closes these two right after
         * the fork anyway.
         */
        if (fd_nonblock(to_server[1]) < 0 || fd_nonblock(from_server[0]) < 0 ||
            fd_cloexec(to_server[1]) < 0 || fd_cloexec(from_server[0]) < 0) {
                r = log_error_errno(errno, "fcntl: %m");
                goto fail;
        }

        pid_t pid = fork();

        if (pid < 0) {
                r = log_error_errno(errno, "fork: %m");
                goto fail;
        }

        if (pid == 0) {
                /* `sshd -i` speaks SSH over its standard streams. It starts a session of
                 * its own, so that no signal meant for this process reaches it; the port
                 * and the signal pipe are close-on-exec.
                 */
                uint8_t error;

                close(to_server[1]);
                close(from_server[0]);
                close(report[0]);

                error = 0;
                if (dup2(to_server[0], STDIN_FILENO) < 0 ||
                    dup2(from_server[1], STDOUT_FILENO) < 0)
                        error = errno;
                if (to_server[0] > STDOUT_FILENO)
                        close(to_server[0]);
                if (from_server[1] > STDOUT_FILENO)
                        close(from_server[1]);

                if (error != 0)
                        goto child_fail;

                /* A session of sshd's own: `sshd -i` does not call setsid() (only daemon()
                 * does, which -i mode skips), so without this it would share the broker's
                 * session and process group and get every terminal signal meant for the
                 * broker (Ctrl-C, Ctrl-Z, the hangup of a terminal the broker was started
                 * from). The broker handles those and ends sshd itself. The child of a
                 * fork is never a process group leader, so this cannot fail.
                 */
                (void) setsid();
                (void) signal(SIGPIPE, SIG_DFL);

                execv(SSHD_PATH, sshd_arguments);
                error = errno;

        child_fail:
                (void) write_retry(report[1], &error, 1);
                _exit(127);
        }

        s->pid = pid;
        s->in_w = to_server[1];
        s->out_r = from_server[0];

        take_fd_close(&to_server[0]);
        take_fd_close(&from_server[1]);
        take_fd_close(&report[1]);

        uint8_t error = 0;
        ssize_t n = read_retry(report[0], &error, 1);
        take_fd_close(&report[0]);

        if (n > 0) {
                int status;

                (void) intr_retry(waitpid(s->pid, &status, 0));
                s->pid = 0;
                r = log_error_errno(-error, "Failed to execute %s: %m", SSHD_PATH);
                goto fail_s;
        }

        log_info("client detected, sshd started (pid %d)", (int) s->pid);

        return 0;

fail_s:
        take_fd_close(&s->in_w);
        take_fd_close(&s->out_r);
        return r;

fail:
        take_fd_close(&to_server[0]);
        take_fd_close(&to_server[1]);
        take_fd_close(&from_server[0]);
        take_fd_close(&from_server[1]);
        take_fd_close(&report[0]);
        take_fd_close(&report[1]);
        return r;
}

void sshd_stop(Sshd *s, const char *note) {
        int status = 0;

        if (s->pid <= 0) {
                take_fd_close(&s->in_w);
                take_fd_close(&s->out_r);
                return;
        }

        /* EOF is the client's way of saying goodbye;
         * sshd will terminate on EOF at once. The signals
         * are for an sshd that keeps running regardless.
         */
        take_fd_close(&s->in_w);

        if (!sshd_wait(s, SSHD_STOP_GRACE_USEC, &status)) {
                (void) kill(s->pid, SIGTERM);
                if (!sshd_wait(s, SSHD_KILL_GRACE_USEC, &status)) {
                        (void) kill(s->pid, SIGKILL);
                        (void) intr_retry(waitpid(s->pid, &status, 0));
                }
        }

        take_fd_close(&s->out_r);
        s->pid = 0;

        if (WIFEXITED(status))
                log_info("sshd exited with status %d%s", WEXITSTATUS(status), note ? note : "");
        else if (WIFSIGNALED(status))
                log_info("sshd killed by signal %d (%s)%s",
                         WTERMSIG(status), strsignal(WTERMSIG(status)), note ? note : "");
        else
                log_info("sshd exited%s", note ? note : "");
}
