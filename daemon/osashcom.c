/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "osashcom.h"

#include "io_loop.h"
#include "port.h"
#include "relay.h"
#include "sshd.h"

void log_full(const char *format, ...) {
        va_list ap;

        va_start(ap, format);
        fprintf(stderr, "%s: ", PROGRAM_NAME);
        vfprintf(stderr, format, ap);
        fputc('\n', stderr);
        va_end(ap);
}

int log_full_errno(int error, const char *format, ...) {
        va_list ap;

        errno = error < 0 ? -error : error;

        va_start(ap, format);
        fprintf(stderr, "%s: ", PROGRAM_NAME);
        vfprintf(stderr, format, ap);
        fputc('\n', stderr);
        va_end(ap);

        return error < 0 ? error : -error;
}

static void fprint_usage(FILE* out) {
        fprintf(out, "%s %s\n", PROGRAM_NAME, PROGRAM_VERSION);
        fprintf(out,
                "usage: %s DEVICEFILE [-- SSHD [OPTION ...]]\n",
                PROGRAM_NAME);
}

/* --version and --help say what this is and leave: the version and the
 * usage line go to stdout. Any other exit goes through here too, with the
 * usage on stderr behind the diagnostic.
 */
static void help_usage(int exit_code) {
        FILE *out = exit_code == EXIT_SUCCESS ? stdout : stderr;
        fprint_usage(out);

        exit(exit_code);
}

/* sshd's streams are dup2()ed onto ours, so all three have to
 * exist.
 */
static int normalize_stdio(void) {
        for (int fd = 0; fd < 3; fd++) {
                int n;

                if (fcntl(fd, F_GETFD) >= 0)
                        continue;

                n = open("/dev/null", O_RDWR);
                if (n < 0)
                        return -errno;
                if (n != fd) {
                        close(n);
                        return -EBADF;
                }
        }

        return 0;
}

/* The write end of the self-pipe: the only thing a signal handler
 * touches.
 */
static int signal_write_fd = -EBADF;

static void sig_handler(int sig) {
        int saved_errno = errno;
        uint8_t c = sig;

        if (write_retry(signal_write_fd, &c, 1) < 0)
                _exit(127);
        errno = saved_errno;
}

/* The self-pipe trick: a handler only writes its signal number to a pipe,
 * and the relay sees it on the other end. poll() is never restarted across
 * a signal, so the relay gets back control right away, and every other
 * call is restarted.
 */
static int install_signal_handlers(int *ret_read_fd) {
        struct sigaction sa = {
                .sa_handler = sig_handler,
                .sa_flags = SA_RESTART,
        };
        int fds[2], r;

        if (pipe(fds) < 0)
                return -errno;

        if (fd_nonblock(fds[0]) < 0 || fd_nonblock(fds[1]) < 0 ||
            fd_cloexec(fds[0]) < 0 || fd_cloexec(fds[1]) < 0) {
                r = -errno;
                goto fail;
        }

        /* A write to a pipe nobody reads is reported as an error, not a
         * signal.
         */
        if (sigaction(SIGPIPE, &(struct sigaction) { .sa_handler = SIG_IGN }, NULL) < 0) {
                r = -errno;
                goto fail;
        }

        signal_write_fd = fds[1];
        sigemptyset(&sa.sa_mask);
        if (sigaction(SIGTERM, &sa, NULL) < 0 ||
            sigaction(SIGINT, &sa, NULL) < 0 ||
            sigaction(SIGHUP, &sa, NULL) < 0) {
                r = -errno;
                goto fail;
        }

        *ret_read_fd = fds[0];
        return 0;

fail:
        close(fds[0]);
        close(fds[1]);
        return r;
}

int main(int argc, char *argv[]) {
        const char *device;
        char *const *sshd_argv = NULL;
        size_t sshd_argc = 0;
        int signal_fd = -EBADF;
        int port = -EBADF;
        int r;

        /* A leading -- ends osashcom's arguments before any device was named. */
        if (argc < 2 || strcmp(argv[1], "--") == 0) {
                log_error("expected path to a device.");
                help_usage(EXIT_INVALIDARGUMENT);
        }
        if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "--help") == 0) {
                if (argc > 2) {
                        log_error("too many arguments.");
                        help_usage(EXIT_INVALIDARGUMENT);
                }
                help_usage(EXIT_SUCCESS);
        }

        device = argv[1];
        if (device[0] != '/') {
                log_error("%s: device path must be absolute.", device);
                help_usage(EXIT_INVALIDARGUMENT);
        }

        /* `--` ends osashcom's arguments; what follows is the command line of
         * sshd, its executable first. The broker puts `-i` right behind the
         * executable and the options it needs itself last, see
         * sshd_set_command().
         */
        if (argc > 2 && strcmp(argv[2], "--") != 0) {
                log_error("too many arguments (sshd's command line goes behind --).");
                help_usage(EXIT_INVALIDARGUMENT);
        }
        if (argc > 2) {
                if (argc == 3) {
                        log_error("expected sshd's command line behind --.");
                        help_usage(EXIT_INVALIDARGUMENT);
                }
                sshd_argc = (size_t) (argc - 3);
                sshd_argv = argv + 3;
        }
        if (sshd_argc > SSHD_COMMAND_MAX) {
                log_error("no more than %u words may follow --.", SSHD_COMMAND_MAX);
                help_usage(EXIT_INVALIDARGUMENT);
        }

        r = normalize_stdio();
        if (r >= 0)
                r = install_signal_handlers(&signal_fd);
        if (r < 0)
                return EXIT_FAILURE;

        port = port_open(device, signal_fd);
        /* -EINTR: stopped by a signal while waiting for the lock. */
        if (port < 0)
                return port == -EINTR ? EXIT_SUCCESS : EXIT_FAILURE;

        r = port_set_mode(port);
        if (r < 0) {
                log_error_errno(r, "Failed to configure %s: %m", device);
                goto out;
        }

        r = relay_run(port, signal_fd, device, sshd_argv, sshd_argc);

out:
        if (port >= 0)
                port_close(port);

        /* -EINTR: stopped by a signal before anything was relayed. */
        return r < 0 && r != -EINTR ? EXIT_FAILURE : EXIT_SUCCESS;
}
