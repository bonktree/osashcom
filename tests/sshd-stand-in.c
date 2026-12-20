/* SPDX-License-Identifier: GPL-2.0-or-later */

/* Stands in for `sshd -i` where the broker is tested over a pty
 * (tests/test-pty.c): it speaks over the pipes the broker gives it, says
 * its version first like sshd does, and answers a line protocol on what
 * the client sends after its own version line:
 *
 *   PING          PONG
 *   COUNT         COUNT <bytes received that were no command>
 *   DATA <kib>    <kib> KiB of a byte pattern
 *   EXIT <code>   ends with the code
 *   HANG          answers nothing from here on
 *
 * Anything else counts as data. Like sshd, it is through as soon as the
 * broker closes its stdin, whatever it still had to say.
 *
 * On the broker's stderr, which the test reads as the broker's log, it
 * notes the command line it was given, when its output is stuck for want
 * of a reader ("blocked"), a line it has only partly received ("partial
 * line"), which shows when the broker held bytes back, and on its way
 * out how much of the pattern went out.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MIN(a, b) ((a) < (b) ? (a) : (b))

/* How long the output may wait for a reader before the stand-in says so. */
#define BLOCKED_MS 300

static void note(const char *what, const char *text) {
        char line[256];
        int len = snprintf(line, sizeof(line), "sshd-stand-in: %s %s\n", what, text);
        ssize_t ignored = 0;

        if (len > 0)
                ignored = write(STDERR_FILENO, line, (size_t) len);
        (void) ignored;
}

static void note_count(const char *what, unsigned long n) {
        char text[32];

        (void) snprintf(text, sizeof(text), "%lu", n);
        note(what, text);
}

int main(int argc, char *argv[]) {
        static const uint8_t version[] = "SSH-2.0-stand-in\r\n";
        static uint8_t block[64 * 1024];
        static char reply[64], line[128];
        const size_t version_len = sizeof(version) - 1;
        size_t version_sent = 0, reply_len = 0, reply_sent = 0;
        size_t line_len = 0, counted = 0, left = 0, written = 0;
        bool first_line = true, hang = false, waiting_for_reader = false;

        for (size_t i = 0; i < sizeof(block); i++)
                block[i] = (uint8_t) i;
        for (int i = 1; i < argc; i++) {
                char what[32];

                (void) snprintf(what, sizeof(what), "argument %d", i);
                note(what, argv[i]);
        }

        if (fcntl(STDOUT_FILENO, F_SETFL, O_NONBLOCK) < 0)
                return 1;

        for (;;) {
                struct pollfd fds[2] = {
                        { .fd = STDIN_FILENO, .events = POLLIN },
                        { .fd = STDOUT_FILENO },
                };
                bool version_left = version_sent < version_len;
                bool reply_left = reply_sent < reply_len;
                bool to_say = version_left || reply_left || left > 0;
                int ready;

                fds[1].events = to_say ? POLLOUT : 0;
                ready = poll(fds, 2, waiting_for_reader ? BLOCKED_MS : -1);
                if (ready < 0) {
                        if (errno == EINTR)
                                continue;
                        return 1;
                }
                if (ready == 0) {
                        /* Still nothing taken: the broker has no room, the port is stuck. */
                        note_count("blocked", 0);
                        waiting_for_reader = false;
                }

                if (fds[1].revents & (POLLOUT | POLLERR | POLLHUP)) {
                        waiting_for_reader = false;
                        for (;;) {
                                ssize_t n = -1;

                                if (version_left) {
                                        n = write(STDOUT_FILENO, version + version_sent,
                                                  version_len - version_sent);
                                        if (n > 0) {
                                                version_sent += (size_t) n;
                                                version_left = version_sent < version_len;
                                        }
                                } else if (reply_left) {
                                        n = write(STDOUT_FILENO, reply + reply_sent,
                                                  reply_len - reply_sent);
                                        if (n > 0) {
                                                reply_sent += (size_t) n;
                                                reply_left = reply_sent < reply_len;
                                        }
                                } else if (left > 0) {
                                        n = write(STDOUT_FILENO, block,
                                                  MIN(left, sizeof(block)));
                                        if (n > 0) {
                                                left -= (size_t) n;
                                                written += (size_t) n;
                                        }
                                }
                                if (n > 0)
                                        continue;
                                /* Out of room: give the broker time before saying so. */
                                waiting_for_reader = left > 0;
                                break;
                        }
                        /* A pipe the broker no longer reads ends this, as it would sshd. */
                        if ((fds[1].revents & (POLLERR | POLLHUP)) && to_say) {
                                note_count("pattern bytes out", written);
                                return 0;
                        }
                }

                if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
                        char input[4096];
                        ssize_t n = read(STDIN_FILENO, input, sizeof(input));

                        if (n == 0) {
                                /* The client is gone. */
                                note_count("pattern bytes out", written);
                                return 0;
                        }
                        if (n < 0) {
                                if (errno == EINTR || errno == EAGAIN)
                                        continue;
                                return 1;
                        }

                        for (ssize_t i = 0; i < n; i++) {
                                if (input[i] != '\n') {
                                        if (line_len < sizeof(line) - 1)
                                                line[line_len++] = input[i];
                                        continue;
                                }
                                line[line_len] = '\0';

                                if (first_line)
                                        /* The client's version string, which sshd reads too. */
                                        first_line = false;
                                else if (hang)
                                        ;
                                else if (strcmp(line, "PING") == 0) {
                                        reply_len = (size_t) snprintf(reply, sizeof(reply),
                                                                      "PONG\n");
                                        reply_sent = 0;
                                } else if (strcmp(line, "COUNT") == 0) {
                                        reply_len = (size_t) snprintf(reply, sizeof(reply),
                                                                      "COUNT %zu\n", counted);
                                        reply_sent = 0;
                                } else if (strncmp(line, "DATA ", 5) == 0) {
                                        left = MIN(4u * 1024u * 1024u,
                                                   strtoul(line + 5, NULL, 10) * 1024u);
                                        written = 0;
                                } else if (strncmp(line, "EXIT ", 5) == 0) {
                                        note_count("pattern bytes out", written);
                                        exit((int) (strtoul(line + 5, NULL, 10) & 0xffu));
                                } else if (strcmp(line, "HANG") == 0)
                                        hang = true;
                                else
                                        counted += line_len + 1;
                                line_len = 0;
                        }

                        /* For a test of what the broker held back: a line that
                         * is only partly in.
                         */
                        if (line_len > 0)
                                note_count("partial line", line_len);
                }
        }
}
