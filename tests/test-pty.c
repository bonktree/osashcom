/* SPDX-License-Identifier: GPL-2.0-or-later */

/* The broker over a pty. The pty slave is the port the broker is given; the
 * master is the client's side of the line, so that writing to it is a
 * client sending and reading from it a client receiving. Behind the broker
 * answers a stand-in for sshd (tests/sshd-stand-in.c), which the broker
 * under test was built to run in place of the real one. The broker's log
 * is read from its stderr, and its signals are sent to it directly.
 *
 * What this covers is the broker's own behaviour. The tests over the
 * VirtualBox serial backend and against a real sshd stay in contrib/tests/.
 *
 * One scenario per run, named on the command line; meson.build registers
 * each as a test of its own.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/prctl.h>
#endif

/* The broker's own headers: its constants and small helpers, among them
 * the clock, and ARRAY_SIZE(); and the bounds of the banner grace.
 */
#include "banner.h"
#include "compiler.h"
#include "osashcom.h"

/* What the broker writes to the port, and what the client sends. */
static const char idle_line[] = "\r\nosashcom: waiting for SSH version 2+ client banner.\r\n";
static const char stopping_line[] = "\r\nosashcom: stopping.\r\n";
static const char banner[] = "SSH-2.0-OpenSSH_9.6\r\n";
static const char server_banner[] = "SSH-2.0-stand-in\r\n";

static int master = -1, log_fd = -1;
static pid_t broker;
static char log_text[64 * 1024];
static size_t log_len, log_search;
/* Everything the port sent; a stalled drain leaves more than 200 KiB unread. */
static uint8_t port_data[4 * 1024 * 1024];
static size_t port_len, port_search;
static uint8_t scratch[64 * 1024];
static unsigned failures;
static const char *scenario;

static void fail(const char *what, ...) {
        va_list ap;

        fprintf(stderr, "%s: FAIL: ", scenario);
        va_start(ap, what);
        vfprintf(stderr, what, ap);
        va_end(ap);
        fputc('\n', stderr);
        failures++;
}

#define check(condition, ...) do { if (!(condition)) fail(__VA_ARGS__); } while (0)

/* Take what the port and the log have to say, for up to the given time;
 * returns as soon as poll() did. The port is read whole, or at most
 * at_most bytes when that is set, or not at all when read_port is false,
 * as a client that stalled has to stay one.
 */
static void pump(usec_t usec, bool read_port, size_t at_most) {
        struct pollfd fds[2] = {
                { .fd = read_port ? master : -1, .events = POLLIN },
                { .fd = log_fd, .events = POLLIN },
        };

        if (poll(fds, 2, usec ? (int) ((usec + 999) / 1000) : 0) <= 0)
                return;

        if (fds[0].revents) {
                for (;;) {
                        size_t want = at_most ? MIN(at_most, sizeof(scratch)) : sizeof(scratch);
                        ssize_t got = read(master, scratch, want);

                        if (got <= 0)
                                /* Nothing more now, or no broker holds the slave: EIO. */
                                break;
                        if (port_len + (size_t) got <= sizeof(port_data)) {
                                memcpy(port_data + port_len, scratch, (size_t) got);
                                port_len += (size_t) got;
                        }
                        if (at_most) {
                                at_most -= (size_t) got;
                                if (at_most == 0)
                                        break;
                        }
                }
        }

        if (fds[1].revents) {
                if (sizeof(log_text) - log_len <= 1) {
                        /* Full, which the broker's few lines never bring about. */
                        close(log_fd);
                        log_fd = -1;
                } else {
                        ssize_t got = read(log_fd, log_text + log_len,
                                            sizeof(log_text) - log_len - 1);

                        if (got > 0)
                                log_len += (size_t) got;
                        else if (got == 0) {
                                close(log_fd);
                                log_fd = -1;
                        }
                        log_text[log_len] = '\0';
                }
        }
}

/* Keep reading both sides for the given time. */
static void drain(usec_t usec) {
        usec_t end = now_usec() + usec;

        while (now_usec() < end)
                pump(end - now_usec(), true, 0);
}

static bool expect_log_reading(const char *needle, usec_t timeout, bool read_port) {
        usec_t end = now_usec() + timeout;

        for (;;) {
                const char *at = strstr(log_text + log_search, needle);

                if (at) {
                        log_search = (size_t) (at - log_text) + strlen(needle);
                        return true;
                }
                if (now_usec() >= end)
                        return false;
                pump(end - now_usec(), read_port, 0);
        }
}

static bool expect_log(const char *needle, usec_t timeout) {
        return expect_log_reading(needle, timeout, true);
}

/* Whether the log holds `needle` anywhere, whatever was looked for last. */
static bool has_log(const char *needle) {
        return strstr(log_text, needle) != NULL;
}

static unsigned count_log(const char *needle) {
        unsigned n = 0;

        for (const char *at = log_text; (at = strstr(at, needle)) != NULL; at++)
                n++;
        return n;
}

static const uint8_t *find_bytes(const uint8_t *hay, size_t hay_len, const char *needle) {
        size_t needle_len = strlen(needle);

        if (needle_len == 0 || hay_len < needle_len)
                return NULL;
        for (size_t i = 0; i <= hay_len - needle_len; i++)
                if (hay[i] == (uint8_t) needle[0] && memcmp(hay + i, needle, needle_len) == 0)
                        return hay + i;
        return NULL;
}

/* The next `needle` on the port, after what was found before. */
static bool expect_port(const char *needle, usec_t timeout, usec_t *ret_when) {
        usec_t end = now_usec() + timeout;

        for (;;) {
                const uint8_t *at = find_bytes(port_data + port_search,
                                                port_len - port_search, needle);

                if (at) {
                        port_search = (size_t) (at - port_data) + strlen(needle);
                        if (ret_when)
                                *ret_when = now_usec();
                        return true;
                }
                if (now_usec() >= end)
                        return false;
                /* In bounded pieces, so that a flood is not taken at once. */
                pump(end - now_usec(), true, 64 * 1024);
        }
}

static unsigned count_port(const char *needle) {
        size_t needle_len = strlen(needle);
        unsigned n = 0;

        if (port_len >= needle_len)
                for (size_t i = 0; i <= port_len - needle_len; i++)
                        n += memcmp(port_data + i, needle, needle_len) == 0;
        return n;
}

/* A client sending. */
static int send(const char *data) {
        size_t len = strlen(data), sent = 0;
        usec_t end = now_usec() + 2 * USEC_PER_SEC;

        while (sent < len) {
                ssize_t n = write(master, data + sent, len - sent);

                if (n > 0) {
                        sent += (size_t) n;
                        continue;
                }
                if (n < 0 && errno == EINTR)
                        continue;
                if (n < 0 && errno == EAGAIN && now_usec() < end) {
                        struct pollfd fd = { .fd = master, .events = POLLOUT };

                        (void) poll(&fd, 1, 100);
                        continue;
                }
                return -1;
        }
        return 0;
}

/* A fresh pty: the port of the next broker instance. One the broker had is
 * not reused: the exclusivity it leaves on the slave outlives it for as
 * long as the master is open, where on a real port the last close ends it.
 */
static void open_pty(void) {
        if (master >= 0)
                close(master);
        master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
        if (master >= 0 && (grantpt(master) < 0 || unlockpt(master) < 0)) {
                close(master);
                master = -1;
        }
        if (master < 0) {
                fprintf(stderr, "%s: no pty: %s\n", scenario, strerror(errno));
                exit(EXIT_FAILURE);
        }
        (void) fcntl(master, F_SETFL, O_NONBLOCK);
        port_len = port_search = 0;
}

/* Nobody reads the port: it fills, and so does the broker, until the
 * stand-in says its output is stuck.
 */
static void stall(void) {
        check(expect_log_reading("sshd-stand-in: blocked", 10 * USEC_PER_SEC, false),
              "the port never filled");
}

/* Run the broker on the pty slave, its log on a pipe. `extra` is what
 * follows the slave on its command line, `--` and sshd's words, at most
 * four of them.
 */
static void start_broker(const char *path, char *const *extra) {
        const char *slave = ptsname(master);
        char *arguments[7] = { "osashcom", NULL, NULL, NULL, NULL, NULL, NULL };
        size_t extra_count = 0;
        int fds[2];

        arguments[1] = (char *) slave;
        if (extra)
                while (extra[extra_count]) {
                        check(extra_count < 4, "too many words for the broker's command line");
                        arguments[2 + extra_count] = extra[extra_count];
                        extra_count++;
                }

        check(slave != NULL, "ptsname: %s", strerror(errno));
        if (slave == NULL)
                exit(EXIT_FAILURE);
        if (pipe(fds) < 0) {
                fail("pipe: %s", strerror(errno));
                exit(EXIT_FAILURE);
        }

        log_len = log_search = 0;
        log_text[0] = '\0';
        /* What follows on the port is the new instance's. */
        port_search = port_len;

        broker = fork();
        if (broker == 0) {
                int null = open("/dev/null", O_RDWR);

                close(fds[0]);
                if (dup2(fds[1], STDERR_FILENO) < 0)
                        _exit(127);
                close(fds[1]);
                if (null >= 0) {
                        (void) dup2(null, STDIN_FILENO);
                        (void) dup2(null, STDOUT_FILENO);
                        if (null > STDERR_FILENO)
                                close(null);
                }
#ifdef __linux__
                /* Not to outlive the test, should that be killed. */
                (void) prctl(PR_SET_PDEATHSIG, SIGKILL);
#endif
                execv(path, arguments);
                _exit(127);
        }
        if (broker < 0) {
                fail("fork: %s", strerror(errno));
                exit(EXIT_FAILURE);
        }

        close(fds[1]);
        log_fd = fds[0];
        (void) fcntl(log_fd, F_SETFL, O_NONBLOCK);
        check(expect_log("waiting for a client", 5 * USEC_PER_SEC),
              "the broker did not start waiting");
}

/* Read the log to its end, which the broker's exit closes. What it said
 * last is otherwise still in the pipe when its exit is seen.
 */
static void finish_log(void) {
        usec_t end = now_usec() + USEC_PER_SEC;

        while (log_fd >= 0 && now_usec() < end)
                pump(end - now_usec(), false, 0);
}

/* Signal the broker and wait for it, for up to timeout. Returns how long
 * it took, UINT64_MAX when it is still running.
 */
static usec_t stop_broker(int sig, usec_t timeout, bool read_port, int *ret_status) {
        usec_t began = now_usec();

        *ret_status = -1;
        if (kill(broker, sig) < 0)
                fail("kill: %s", strerror(errno));
        for (;;) {
                int status;
                pid_t done = waitpid(broker, &status, WNOHANG);

                if (done == broker) {
                        broker = 0;
                        *ret_status = status;
                        finish_log();
                        return now_usec() - began;
                }
                if (done < 0) {
                        broker = 0;
                        return now_usec() - began;
                }
                if (now_usec() - began >= timeout)
                        return UINT64_MAX;
                pump(20 * 1000, read_port, 0);
        }
}

static bool exited_cleanly(int status) {
        return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/* Signal the broker and see it end cleanly: how long that took. */
static usec_t end_broker(int sig, usec_t timeout, bool read_port) {
        int status;
        usec_t took = stop_broker(sig, timeout, read_port, &status);

        check(took != UINT64_MAX && exited_cleanly(status),
              "the broker did not exit cleanly on SIGTERM");
        return took;
}

/* A banner, and a session behind it: the broker starts the stand-in, whose
 * version string reaches the client, and what follows the banner is the
 * client's first words to it.
 */
static void open_session(const char *then) {
        check(send(banner) == 0, "writing the banner: %s", strerror(errno));
        check(send(then) == 0, "writing %s", then);
        check(expect_log("client detected, sshd started", 5 * USEC_PER_SEC),
              "no session was started for the banner");
        check(expect_port(server_banner, 5 * USEC_PER_SEC, NULL),
              "the server's version string did not arrive");
}

/* Sessions back to back, ended by sshd's exit, cleanly or not. */
static void run_sessions(const char *path) {
        start_broker(path, NULL);
        for (unsigned i = 1; i <= 3; i++) {
                open_session("PING\n");
                check(expect_port("PONG\n", 5 * USEC_PER_SEC, NULL),
                      "no PONG in session %u", i);
                check(send("EXIT 0\n") == 0, "writing EXIT: %s", strerror(errno));
                check(expect_log("sshd exited with status 0", 5 * USEC_PER_SEC),
                      "session %u did not end", i);
                check(expect_log("waiting for a client", 5 * USEC_PER_SEC),
                      "the broker did not wait for the next client");
        }
        /* An sshd that fails is shown the door as well. */
        open_session("EXIT 7\n");
        check(expect_log("sshd exited with status 7", 5 * USEC_PER_SEC),
              "the exit status 7 was not logged");
        check(expect_log("waiting for a client", 5 * USEC_PER_SEC),
              "the broker did not wait for the next client");
        check(count_log("client detected, sshd started") == 4,
              "%u sessions, 4 expected", count_log("client detected, sshd started"));
}

/* Garbage on the idle port starts nothing and reaches no sshd; the next
 * banner starts one all the same.
 */
static void run_junk(const char *path) {
        start_broker(path, NULL);
        check(send("junk\nnotssh\x01\n") == 0, "writing the garbage: %s", strerror(errno));
        drain(700 * 1000);
        check(count_log("client detected") == 0, "the garbage started a session");
        open_session("COUNT\n");
        check(expect_port("COUNT 0\n", 5 * USEC_PER_SEC, NULL),
              "the garbage reached sshd, or the answer is lost");
}

/* A banner while a session runs: the old session ends, the new client is
 * served, what the old one still had to say is not for the new one.
 */
static void run_new_client(const char *path) {
        start_broker(path, NULL);
        open_session("HANG\n");
        check(send(banner) == 0, "writing the banner: %s", strerror(errno));
        check(send("PING\n") == 0, "writing PING: %s", strerror(errno));
        check(expect_log("sshd exited with status 0, new client detected", 5 * USEC_PER_SEC),
              "the old session was not ended for the new client");
        check(expect_log("client detected, sshd started", 5 * USEC_PER_SEC),
              "no session for the new client");
        check(expect_port(server_banner, 5 * USEC_PER_SEC, NULL) &&
              expect_port("PONG\n", 5 * USEC_PER_SEC, NULL),
              "the new session did not answer");
        check(count_log("client detected, sshd started") == 2,
              "%u sessions, 2 expected", count_log("client detected, sshd started"));
}

/* A stop during a live session: it ends at once, and the next start
 * works at once.
 */
static void run_restart(const char *path) {
        usec_t took;

        start_broker(path, NULL);
        open_session("HANG\n");
        drain(200 * 1000);
        took = end_broker(SIGTERM, 10 * USEC_PER_SEC, true);
        check(took < 2 * USEC_PER_SEC, "the stop took %.2f s", (double) took / 1e6);
        check(expect_log("Received Terminated, stopping.", 0), "the signal was not logged");
        check(expect_log("sshd exited with status 0", 0),
              "the session's sshd was not taken down");

        open_pty();
        start_broker(path, NULL);
        open_session("PING\n");
        check(expect_port("PONG\n", 5 * USEC_PER_SEC, NULL), "no PONG after the restart");
        (void) end_broker(SIGTERM, 10 * USEC_PER_SEC, true);
}

/* A client that connected while the service was down: its banner is thrown
 * away when the port is opened again, and a fresh one is served.
 */
static void run_stopped(const char *path) {
        check(send(banner) == 0, "writing the banner: %s", strerror(errno));
        check(send("PING\n") == 0, "writing PING: %s", strerror(errno));
        start_broker(path, NULL);
        drain(700 * 1000);
        check(count_log("client detected") == 0,
              "the banner from before the start began a session");
        open_session("PING\n");
        check(expect_port("PONG\n", 5 * USEC_PER_SEC, NULL), "no PONG after the start");
}

/* What follows `--` is the command line of sshd: its executable, here a
 * name without a slash, which the broker looks up in the PATH compiled
 * into it, and its options. The broker puts `-i` right behind the
 * executable and its own options last, so that the operator's value of an
 * option is the one sshd keeps; the stand-in notes what it was given.
 */
static void run_sshd_arguments(const char *path) {
        static char *const extra[] = { "--", "sshd-stand-in", "-oBanner=/none", "-e", NULL };

        start_broker(path, extra);
        open_session("PING\n");
        check(expect_port("PONG\n", 5 * USEC_PER_SEC, NULL), "no PONG from that sshd");
        /* The stand-in notes its command line before it says its version, so
         * all of that is in the log by now; where in it, the race of two
         * processes decides, hence a search over all of it.
         */
        drain(100 * 1000);
        check(has_log("sshd-stand-in: argument 1 -i\n"
                      "sshd-stand-in: argument 2 -oBanner=/none\n"
                      "sshd-stand-in: argument 3 -e\n"),
              "`-i` is not first, or what followed -- is not behind it");
        check(has_log("sshd-stand-in: argument 4 -o\n"
                      "sshd-stand-in: argument 5 LoginGraceTime=30\n"
                      "sshd-stand-in: argument 6 -o\n"
                      "sshd-stand-in: argument 7 ClientAliveInterval=15\n"
                      "sshd-stand-in: argument 8 -o\n"
                      "sshd-stand-in: argument 9 ClientAliveCountMax=2\n"),
              "the broker's options for sshd are not where they belong");
        check(!has_log("sshd-stand-in: argument 10 "),
              "sshd got a word beyond its command line");
}

/* A stop while nothing is pending: the line says so and the broker is
 * gone at once.
 */
static void run_stop_idle(const char *path) {
        usec_t took;

        start_broker(path, NULL);
        check(expect_port(idle_line, 3 * USEC_PER_SEC, NULL), "no idle line within 3 s");
        took = end_broker(SIGTERM, 5 * USEC_PER_SEC, true);
        check(took < 1500 * 1000, "the stop took %.2f s", (double) took / 1e6);
        check(expect_log("Received Terminated, stopping.", 0), "the signal was not logged");
        check(expect_port(stopping_line, 0, NULL), "no stopping line on the port");
}

/* A stop while the client reads nothing: the port is given up after the
 * drain's 5 s, and the broker leaves without a hang in close().
 */
static void run_stop_stalled(const char *path) {
        usec_t took;

        start_broker(path, NULL);
        open_session("DATA 2048\n");
        stall();
        took = end_broker(SIGTERM, 20 * USEC_PER_SEC, false);
        check(took >= 4500 * 1000 && took <= 7000 * 1000,
              "the stop took %.2f s; the port is given up after 5 s", (double) took / 1e6);
        check(expect_log("Received Terminated, stopping.", 0), "the signal was not logged");
        check(expect_log("the client stopped taking data, dropping what is left", 0),
              "nothing was logged about the client that stopped taking data");
        check(expect_log("sshd exited with status 0", 0),
              "the session's sshd was not taken down");
        check(count_log("too slow") == 0, "the drain was called too slow");
}

/* A stop while the client reads on, slowly: every write the port takes
 * starts the drain's 5 s afresh, so the stop outlasts them without a
 * drop, until the data is through.
 */
static void run_drain_slow(const char *path) {
        usec_t began, took;
        int status = -1;

        start_broker(path, NULL);
        open_session("DATA 2048\n");
        stall();
        began = now_usec();
        check(kill(broker, SIGTERM) == 0, "SIGTERM: %s", strerror(errno));
        /* The client takes 16 KiB at a time, well within the drain's 5 s. */
        for (;;) {
                if (waitpid(broker, &status, WNOHANG) == broker) {
                        broker = 0;
                        finish_log();
                        break;
                }
                if (now_usec() - began > 40 * USEC_PER_SEC)
                        break;
                sleep_usec(750 * 1000);
                pump(50 * 1000, true, 16 * 1024);
        }
        took = now_usec() - began;
        check(broker == 0 && exited_cleanly(status),
              "the broker did not exit cleanly on SIGTERM");
        check(took >= 5800 * 1000,
              "the stop took %.2f s: the drain was given no time for the port's progress",
              (double) took / 1e6);
        check(took <= 30 * USEC_PER_SEC, "the stop took %.2f s", (double) took / 1e6);
        check(expect_log("Received Terminated, stopping.", 0), "the signal was not logged");
        check(count_log("dropping") == 0, "data was dropped although the port kept taking it");
        check(expect_log("sshd exited with status 0", 0),
              "the session's sshd was not taken down");

        /* The pattern behind the version string is whole, and all of what
         * sshd wrote came out, short of the last read's worth, which the
         * port still holds when the broker is gone.
         */
        {
                const char note[] = "sshd-stand-in: pattern bytes out ";
                const char *count = strstr(log_text, note);
                const uint8_t *start = find_bytes(port_data, port_len, server_banner);
                size_t got = 0, wrote = count ? strtoul(count + sizeof(note) - 1, NULL, 10) : 0;
                bool whole = start != NULL;

                if (start) {
                        start += strlen(server_banner);
                        got = port_len - (size_t) (start - port_data);
                }
                for (size_t i = 0; whole && i < got; i++)
                        whole = start[i] == (uint8_t) i;
                check(whole, "the pattern on the port is not whole");
                check(wrote >= got && wrote - got <= 16 * 1024,
                      "%zu pattern bytes on the port, sshd wrote %zu", got, wrote);
        }
}

/* The idle line: a second after the broker starts waiting, then after
 * twice that; a client whose banner comes that late is served all the
 * same.
 */
static void run_idle_line(const char *path) {
        usec_t t0, t1 = 0, t2 = 0;

        start_broker(path, NULL);
        t0 = now_usec();
        check(expect_port(idle_line, 3 * USEC_PER_SEC, &t1), "no idle line within 3 s");
        check(t1 - t0 >= 600 * 1000 && t1 - t0 <= 1600 * 1000,
              "the first idle line came after %.2f s, 1 s expected", (double) (t1 - t0) / 1e6);
        check(expect_port(idle_line, 4 * USEC_PER_SEC, &t2), "no second idle line within 7 s");
        check(t2 - t1 >= 1500 * 1000 && t2 - t1 <= 2600 * 1000,
              "the second idle line came %.2f s after the first, 2 s expected",
              (double) (t2 - t1) / 1e6);
        open_session("PING\n");
        check(expect_port("PONG\n", 5 * USEC_PER_SEC, NULL), "no PONG behind the idle lines");
        check(count_port(idle_line) == 2, "%u idle lines while waiting, 2 expected",
              count_port(idle_line));
}

/* A banner that never completes is dropped after 10 s, and the next one
 * is a session.
 */
static void run_banner_timeout(const char *path) {
        usec_t began, took;

        start_broker(path, NULL);
        check(send("SSH-2.0-Open") == 0, "writing the partial banner: %s", strerror(errno));
        began = now_usec();
        check(expect_log("discarded an incomplete banner line", 13 * USEC_PER_SEC),
              "the incomplete banner was not discarded");
        took = now_usec() - began;
        check(took >= 9 * USEC_PER_SEC && took <= 12 * USEC_PER_SEC,
              "the incomplete banner was discarded after %.1f s, 10 s expected",
              (double) took / 1e6);
        open_session("PING\n");
        check(expect_port("PONG\n", 5 * USEC_PER_SEC, NULL),
              "no session after the discarded banner");
}

/* Bytes that can begin a banner at the end of what the client sent are
 * held back from sshd for a new client's sake, but no longer than the
 * banner grace once the port is silent (twice a longest banner at the
 * 38400 baud a pty reports, 133 ms): a banner comes in one go,
 * and behind a packet of the running client's sshd waits for its last
 * byte. The stand-in notes a line it has only partly received.
 */
static void run_banner_grace(const char *path) {
        usec_t began, took;

        start_broker(path, NULL);
        open_session("PING\n");
        check(expect_port("PONG\n", 5 * USEC_PER_SEC, NULL), "no PONG");

        /* The tail of a packet: with sshd within the grace. */
        began = now_usec();
        check(send("AAAAAS") == 0, "writing the tail: %s", strerror(errno));
        check(expect_log("\nsshd-stand-in: partial line 6\n", 3 * USEC_PER_SEC),
              "the byte that can begin a banner stayed behind");
        took = now_usec() - began;
        check(took >= BANNER_GRACE_MIN_USEC / 2 && took <= BANNER_GRACE_MAX_USEC + USEC_PER_SEC,
              "the last byte was passed on after %.0f ms, %d to %d ms expected",
              (double) took / 1e3, (int) (BANNER_GRACE_MIN_USEC / 1000),
              (int) (BANNER_GRACE_MAX_USEC / 1000));

        /* A banner in two parts, within the grace, is a new client all the same. */
        check(send("SSH-2.0") == 0, "writing the first part: %s", strerror(errno));
        sleep_usec(BANNER_GRACE_MIN_USEC / 2);
        check(send("-late\r\n") == 0, "writing the rest of the banner: %s", strerror(errno));
        check(send("PING\n") == 0, "writing PING: %s", strerror(errno));
        check(expect_log("sshd exited with status 0, new client detected", 5 * USEC_PER_SEC),
              "a banner in two parts was not taken for a new client");
        check(expect_log("client detected, sshd started", 5 * USEC_PER_SEC),
              "no session for the new client");
        check(expect_port(server_banner, 5 * USEC_PER_SEC, NULL) &&
              expect_port("PONG\n", 5 * USEC_PER_SEC, NULL),
              "the new session did not answer");

        /* A candidate that is not completed within the grace is data. */
        check(send("SSH-2.0") == 0, "writing the candidate: %s", strerror(errno));
        check(expect_log("\nsshd-stand-in: partial line 7\n", 3 * USEC_PER_SEC),
              "the candidate stayed behind past the grace");
        check(send("x\n") == 0, "writing x: %s", strerror(errno));
        check(send("COUNT\n") == 0, "writing COUNT: %s", strerror(errno));
        check(expect_port("COUNT 9\n", 5 * USEC_PER_SEC, NULL),
              "the candidate given up did not reach sshd as data");
}

static const struct {
        const char *name;
        void (*run)(const char *broker_path);
} scenarios[] = {
        { "sessions", run_sessions },
        { "sshd-arguments", run_sshd_arguments },
        { "junk", run_junk },
        { "new-client", run_new_client },
        { "restart", run_restart },
        { "stopped", run_stopped },
        { "stop-idle", run_stop_idle },
        { "stop-stalled", run_stop_stalled },
        { "drain-slow", run_drain_slow },
        { "idle-line", run_idle_line },
        { "banner-timeout", run_banner_timeout },
        { "banner-grace", run_banner_grace },
};

int main(int argc, char *argv[]) {
        void (*run)(const char *broker_path) = NULL;
        int status;

        if (argc != 3) {
                fprintf(stderr, "usage: %s BROKER SCENARIO\n", argv[0]);
                return 2;
        }
        scenario = argv[2];
        for (size_t i = 0; i < ARRAY_SIZE(scenarios); i++)
                if (strcmp(scenarios[i].name, scenario) == 0)
                        run = scenarios[i].run;
        if (!run) {
                fprintf(stderr, "%s: unknown scenario\n", scenario);
                return 2;
        }

        open_pty();

        run(argv[1]);

        if (broker > 0) {
                (void) kill(broker, SIGKILL);
                (void) waitpid(broker, &status, 0);
                broker = 0;
        }
        if (log_fd >= 0)
                close(log_fd);
        close(master);

        if (failures) {
                fprintf(stderr, "--- the broker's log:\n%s", log_text);
                return 1;
        }
        printf("ok\n");
        return 0;
}
