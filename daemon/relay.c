/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <poll.h>
#include <string.h>

#include "relay.h"

#include "banner.h"
#include "compiler.h"
#include "io_loop.h"
#include "osashcom.h"
#include "port.h"
#include "sshd.h"
#include "virt.h"

static const uint8_t nudge_line[] =
        "\r\n" PROGRAM_NAME ": waiting for SSH version 2+ client banner.\r\n";
static const uint8_t stopping_line[] = "\r\n" PROGRAM_NAME ": stopping.\r\n";

/* Everything the broker needs while it runs. The buffers are
 * fixed, so that relaying data never allocates.
 */
typedef struct relay {
        int port;
        int signal_fd;
        const char *path;

        Sshd sshd;
        BannerScanner scan;

        /* sshd has closed its stdout: what is still in to_client goes out,
         * then the session is over.
         */
        bool eof;
        /* A stop signal arrived: nothing new is read, and what is in
         * flight is drained.
         */
        bool stopping;
        /* A drain is on while drain_deadline is set, and gives up then:
         * every write the port takes moves drain_deadline ahead, but never
         * past drain_until.
         */
        usec_t drain_deadline;
        usec_t drain_until;
        /* How long bytes that can still begin a banner are held back from
         * sshd once the port is silent, see banner_grace().
         */
        usec_t banner_grace;

        /* From the client, waiting for sshd. */
        uint8_t to_server[BUFFER_SIZE];
        size_t to_server_len;
        /* From sshd, waiting for the client. */
        uint8_t to_client[BUFFER_SIZE];
        size_t to_client_len;

        /* One read from the client, looked through for a banner. */
        uint8_t chunk[CHUNK_SIZE];
} Relay;

/* For poll(): how long is left until the deadline, -1 for none. */
static int timeout_ms(usec_t deadline) {
        usec_t now;

        if (deadline == 0)
                return -1;

        now = now_usec();
        return now >= deadline ? 0 : (int) ((deadline - now + 999) / 1000);
}

static void buffer_consume(uint8_t *buffer, size_t *len, size_t n) {
        memmove(buffer, buffer + n, *len - n);
        *len -= n;
}

/* Give what is still on its way to the client time to go out: the port
 * may take nothing for stall, and the drain ends at total in any case. A
 * drain that is already on is not extended, be it by sshd's exit or by a
 * stop signal.
 */
static void relay_drain(Relay *r, usec_t stall, usec_t total) {
        usec_t now = now_usec();

        r->drain_deadline = earliest(r->drain_deadline, now + stall);
        r->drain_until = earliest(r->drain_until, now + total);
}

/* The port took some bytes: a drain that is on allows the port as long
 * again without progress, within drain_until.
 */
static void relay_port_progress(Relay *r) {
        usec_t now = now_usec();

        if (r->drain_deadline == 0)
                return;

        r->drain_deadline = earliest(now + DRAIN_TIMEOUT_USEC, r->drain_until);
}

/* Queue a line for the port. Lines are only written while no
 * session runs, so there is always room.
 */
static void relay_to_client(Relay *r, const uint8_t *data, size_t len) {
        assert(r->to_client_len + len <= sizeof(r->to_client));
        memcpy(r->to_client + r->to_client_len, data, len);
        r->to_client_len += len;
}

/* Queue data for sshd. Once its stdin is gone there is nothing
 * left to say to it.
 */
static void relay_to_server(Relay *r, const uint8_t *data, size_t len) {
        if (r->sshd.in_w < 0 || len == 0)
                return;
        assert(r->to_server_len + len <= sizeof(r->to_server));
        memcpy(r->to_server + r->to_server_len, data, len);
        r->to_server_len += len;
}

/* sshd will not read anything more: its exit shows up as EOF on
 * its stdout.
 */
static void relay_server_input_closed(Relay *r) {
        take_fd_close(&r->sshd.in_w);
        r->to_server_len = 0;
}

static int relay_flush_client(Relay *r) {
        while (r->to_client_len > 0) {
                ssize_t n = write_retry(r->port, r->to_client, r->to_client_len);

                if (n > 0) {
                        buffer_consume(r->to_client, &r->to_client_len, (size_t) n);
                        relay_port_progress(r);
                        continue;
                }
                if (n < 0 && errno == EAGAIN)
                        return 0;
                if (n == 0)
                        /* A hung up tty takes nothing and says nothing. */
                        return log_error_errno(EIO, "%s: port does not take data", r->path);
                return log_error_errno(errno, "Failed to write to %s: %m", r->path);
        }

        return 0;
}

static int relay_flush_server(Relay *r) {
        while (r->to_server_len > 0) {
                ssize_t n = write_retry(r->sshd.in_w, r->to_server, r->to_server_len);

                if (n > 0) {
                        buffer_consume(r->to_server, &r->to_server_len, (size_t) n);
                        continue;
                }
                if (n < 0 && errno == EAGAIN)
                        return 0;
                if (n < 0 && errno == EPIPE) {
                        relay_server_input_closed(r);
                        return 0;
                }
                return log_error_errno(errno, "Failed to write to sshd: %m");
        }

        return 0;
}

static int relay_read_port(Relay *r, size_t want, size_t *ret_len) {
        ssize_t n;

        *ret_len = 0;

        n = read_retry(r->port, r->chunk, want);
        if (n > 0) {
                *ret_len = (size_t) n;
                return 0;
        }
        if (n < 0 && errno == EAGAIN)
                return 0;
        if (n == 0)
                return log_error_errno(EIO, "%s: port hung up", r->path);
        return log_error_errno(errno, "Failed to read from %s: %m", r->path);
}

static void relay_server_eof(Relay *r) {
        r->eof = true;
        relay_server_input_closed(r);
        /* Whatever is still on its way to the client gets time to go out. */
        relay_drain(r, DRAIN_TIMEOUT_USEC, DRAIN_TOTAL_TIMEOUT_USEC);
}

static int relay_read_server(Relay *r) {
        size_t want = MIN(CHUNK_SIZE, sizeof(r->to_client) - r->to_client_len);
        ssize_t n;

        /* POLLHUP comes unasked, with no room to read into: a read of
         * nothing says nothing about the end, least of all when sshd's last
         * output is still waiting in the pipe.
         */
        if (want == 0)
                return 0;
        n = read_retry(r->sshd.out_r, r->to_client + r->to_client_len, want);

        if (n > 0) {
                r->to_client_len += (size_t) n;
                return 0;
        }
        if (n < 0 && errno == EAGAIN)
                return 0;
        if (n == 0) {
                relay_server_eof(r);
                return 0;
        }
        return log_error_errno(errno, "Failed to read from sshd: %m");
}

/* 1 when the stop signal was just taken, 0 when there was nothing
 * new, negative on error.
 */
static int relay_take_signal(Relay *r) {
        uint8_t signals[16];
        ssize_t n = read_retry(r->signal_fd, signals, ARRAY_SIZE(signals));

        if (n < 0) {
                if (errno != EAGAIN)
                        return log_error_errno(errno, "Failed to read the signal pipe: %m");
                return 0;
        }
        if (n == 0 || r->stopping)
                return 0;

        log_info("Received %s, stopping.", strsignal(signals[0]));
        r->stopping = true;
        relay_drain(r, DRAIN_TIMEOUT_USEC, DRAIN_TOTAL_TIMEOUT_USEC);

        return 1;
}

/* A session starts for the client whose banner ended at chunk[from - 1].
 * What followed the banner in the same read belongs to that client too and
 * is not looked at again.
 */
static void relay_preface(Relay *r, size_t from, size_t to) {
        size_t line_len = banner_scanner_line_len(&r->scan);

        assert(line_len + to - from <= sizeof(r->to_server));

        /* sshd takes any line before the banner as a protocol error, so
         * its stream starts there.
         */
        memcpy(r->to_server, banner_scanner_line(&r->scan), line_len);
        memcpy(r->to_server + line_len, r->chunk + from, to - from);
        r->to_server_len = line_len + to - from;
        banner_scanner_init(&r->scan, true);
}

/* 1 once a session is running, 0 when the broker is stopping,
 * negative on error.
 */
static int relay_wait_for_banner(Relay *r) {
        usec_t nudge_at, interval = NUDGE_MIN_USEC, banner_deadline = 0;
        int res;

        if (r->stopping)
                return 0;

        r->drain_deadline = 0;
        r->drain_until = 0;
        r->to_server_len = 0;

        /* Nothing is flushed here. A client that reconnects while the previous
         * session is being taken down has its banner in the port already,
         * and a flush at this point would throw it away (the client would then
         * wait forever: the idle line keeps ssh from timing out). The scanner
         * drops whatever precedes a banner, so stale input needs no flush.
         * What was queued before the broker started was discarded by TCSAFLUSH.
         */
        banner_scanner_init(&r->scan, false);
        log_info("waiting for a client on %s", r->path);

        /* VirtualBox's serial port implementation has a bug: a write to a hung up
         * client it still believes attached can bring its I/O thread down for good
         * (VirtualBox's DrvChar loop), after which nothing is transmitted and
         * every new client is closed at once. We work this around: wait before
         * the first nudge.
         */
        nudge_at = now_usec() + interval;

        for (;;) {
                struct pollfd fds[2] = {
                        { .fd = r->signal_fd, .events = POLLIN },
                        { .fd = r->port },
                };
                usec_t deadline =
                        earliest(earliest(nudge_at, banner_deadline), r->drain_deadline);
                size_t len;
                usec_t now;
                int n;

                fds[1].events =
                        (r->stopping ? 0 : POLLIN) | (r->to_client_len > 0 ? POLLOUT : 0);

                n = poll(fds, ARRAY_SIZE(fds), timeout_ms(deadline));
                if (n < 0) {
                        if (errno == EINTR)
                                continue;
                        return log_error_errno(errno, "poll: %m");
                }

                if (fds[0].revents) {
                        res = relay_take_signal(r);
                        if (res < 0)
                                return res;
                        if (res > 0) {
                                /* Only idle lines are ever pending here, and they are not worth a
                                 * long wait: a port that stopped taking data must not hold the
                                 * stop up.
                                 */
                                banner_scanner_init(&r->scan, false);
                                r->to_client_len = 0;
                                relay_drain(r, IDLE_STOP_TIMEOUT_USEC, IDLE_STOP_TIMEOUT_USEC);
                                relay_to_client(r, stopping_line, sizeof(stopping_line) - 1);
                        }
                }

                if (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL))
                        return log_error_errno(EIO, "%s: port hung up", r->path);

                if (fds[1].revents & POLLOUT) {
                        res = relay_flush_client(r);
                        if (res < 0)
                                return res;
                }

                if ((fds[1].revents & POLLIN) && !r->stopping) {
                        res = relay_read_port(r, CHUNK_SIZE, &len);
                        if (res < 0)
                                return res;

                        /* Data shows that the line is alive on its own, for a while: the
                         * sequence starts over at the shortest interval.
                         */
                        interval = NUDGE_MIN_USEC;
                        nudge_at = now_usec() + interval;

                        for (size_t i = 0; i < len; i++) {
                                if (banner_feed(&r->scan, r->chunk[i]) != BANNER_MATCH)
                                        continue;

                                /* Nobody answers this client when sshd cannot be run; the next one
                                 * starts over.
                                 */
                                if (sshd_start(&r->sshd) < 0) {
                                        banner_scanner_init(&r->scan, false);
                                        break;
                                }
                                relay_preface(r, i + 1, len);
                                return 1;
                        }

                        if (banner_scanner_pending(&r->scan) > 0) {
                                if (banner_deadline == 0)
                                        banner_deadline = now_usec() + BANNER_TIMEOUT_USEC;
                        } else
                                banner_deadline = 0;
                }

                now = now_usec();

                /* The idle line tells whoever is connected what listens here, and makes a
                 * serial server with a dead client notice the client is gone. With every
                 * line the silence doubles, up to the longest interval, so that a human
                 * who connected sees it at once while a port nobody uses is written to
                 * every 8 s only.
                 */
                if (now >= nudge_at) {
                        if (!r->stopping && r->to_client_len == 0)
                                relay_to_client(r, nudge_line, sizeof(nudge_line) - 1);
                        interval = MIN(interval * 2, NUDGE_INTERVAL_USEC);
                        nudge_at = now + interval;
                }

                if (banner_deadline != 0 && now >= banner_deadline) {
                        log_info("discarded an incomplete banner line");
                        banner_scanner_init(&r->scan, false);
                        banner_deadline = 0;
                }

                if (r->stopping && (r->to_client_len == 0 || now >= r->drain_deadline)) {
                        /* Past the deadline the line is still pending: the port takes
                         * nothing, and must not hold the stop up in close() either.
                         */
                        if (r->to_client_len > 0)
                                port_oflush(r->port);
                        return 0;
                }
        }
}

/* 1 to go back to waiting for a client, 0 when the broker is
 * stopping, negative on error.
 */
static int relay_session(Relay *r) {
        /* When a candidate for a banner that is still pending is given up,
         * see below; 0 while nothing is pending.
         */
        usec_t banner_deadline = 0;
        int res = 0;

        r->eof = false;
        r->drain_deadline = 0;
        r->drain_until = 0;

        for (;;) {
                size_t len;
                usec_t now = now_usec();
                int n;

                /* Bytes that can still begin a new client's banner are held back
                 * from sshd until more decide; once the port has stayed silent for
                 * the banner grace behind them, they are the tail of a packet of
                 * the running client's, which sshd is waiting for: a banner comes
                 * in one go. Passed on as data.
                 */
                if (banner_deadline != 0 && now >= banner_deadline) {
                        banner_scanner_flush(&r->scan);
                        relay_to_server(r, banner_scanner_data(&r->scan),
                                        banner_scanner_data_len(&r->scan));
                        banner_deadline = 0;
                }

                /* A side is read only when its buffer can take a whole read, so
                 * that a candidate banner always fits behind the data in front of
                 * it.
                 */
                size_t server_room = sizeof(r->to_server) - r->to_server_len;
                size_t port_want = server_room > BANNER_MAX + 2 ?
                        MIN(CHUNK_SIZE, server_room - (BANNER_MAX + 2)) : 0;
                size_t sshd_want = MIN(CHUNK_SIZE, sizeof(r->to_client) - r->to_client_len);
                struct pollfd fds[4] = {
                        { .fd = r->signal_fd, .events = POLLIN },
                        { .fd = r->port },
                        { .fd = r->sshd.out_r, .events = POLLIN },
                        { .fd = r->sshd.in_w },
                };

                if (r->eof && r->to_client_len == 0) {
                        /* sshd is through and the client has everything it sent. */
                        sshd_stop(&r->sshd, NULL);
                        return r->stopping ? 0 : 1;
                }
                if (r->drain_deadline != 0 && now >= r->drain_deadline) {
                        /* Either the port has taken nothing for a while, or it takes
                         * data but will not be done in time.
                         */
                        log_info(now >= r->drain_until ?
                                 "the client is too slow, dropping what is left" :
                                 "the client stopped taking data, dropping what is left");
                        sshd_stop(&r->sshd, NULL);
                        /* What the kernel still holds goes with it: it would otherwise
                         * hold the next stop up, or reach whoever listens next.
                         */
                        port_oflush(r->port);
                        return r->stopping ? 0 : 1;
                }

                fds[1].events =
                        (!r->eof && !r->stopping && port_want > 0 ? POLLIN : 0) |
                        (r->to_client_len > 0 ? POLLOUT : 0);
                /* Not polled while there is no room for a read: the POLLHUP of
                 * an sshd that is through would come back at once, again and
                 * again, and nothing could be read of it.
                 */
                fds[2].fd = !r->eof && sshd_want > 0 ? r->sshd.out_r : -1;
                fds[3].events =
                        r->sshd.in_w >= 0 && r->to_server_len > 0 && !r->eof && !r->stopping ?
                        POLLOUT : 0;

                n = poll(fds, ARRAY_SIZE(fds),
                         timeout_ms(earliest(r->drain_deadline, banner_deadline)));
                if (n < 0) {
                        if (errno == EINTR)
                                continue;
                        res = log_error_errno(errno, "poll: %m");
                        goto fail;
                }

                if (fds[0].revents) {
                        res = relay_take_signal(r);
                        if (res < 0)
                                goto fail;
                        if (res > 0)
                                /* EOF is how sshd learns that its client is gone; what it says on
                                 * its way out is still relayed.
                                 */
                                relay_server_input_closed(r);
                }

                if (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                        res = log_error_errno(EIO, "%s: port hung up", r->path);
                        goto fail;
                }
                if (fds[1].revents & POLLOUT) {
                        res = relay_flush_client(r);
                        if (res < 0)
                                goto fail;
                }

                if (fds[3].revents & (POLLERR | POLLNVAL))
                        relay_server_input_closed(r);
                else if (fds[3].revents & POLLOUT) {
                        res = relay_flush_server(r);
                        if (res < 0)
                                goto fail;
                }

                if (fds[2].revents & POLLNVAL) {
                        res = log_error_errno(EBADF, "sshd's output is gone");
                        goto fail;
                }
                /* POLLHUP comes unasked, and an empty pipe whose writer is gone
                 * shows POLLHUP alone: the end of sshd's output is read here, not
                 * polled for.
                 */
                if (fds[2].revents & (POLLIN | POLLHUP)) {
                        res = relay_read_server(r);
                        if (res < 0)
                                goto fail;
                }

                if (fds[1].revents & POLLIN) {
                        size_t i;

                        res = relay_read_port(r, port_want, &len);
                        if (res < 0)
                                goto fail;

                        for (i = 0; i < len; i++) {
                                BannerResult result = banner_feed(&r->scan, r->chunk[i]);

                                relay_to_server(r, banner_scanner_data(&r->scan),
                                                banner_scanner_data_len(&r->scan));
                                if (result == BANNER_MATCH)
                                        break;
                        }
                        if (len > 0)
                                banner_deadline = banner_scanner_pending(&r->scan) > 0 ?
                                        now_usec() + r->banner_grace : 0;
                        if (i == len)
                                continue;

                        /* A banner while a session runs: that session's client is gone, and this
                         * one is next. Nothing more goes to the old sshd, and what it still had to
                         * say is not for the new client.
                         */
                        r->to_server_len = 0;
                        sshd_stop(&r->sshd, ", new client detected");
                        if (sshd_start(&r->sshd) < 0)
                                /* Nobody to serve this client either. */
                                return 1;
                        relay_preface(r, i + 1, len);
                        banner_deadline = 0;
                }
        }

fail:
        sshd_stop(&r->sshd, NULL);
        return res;
}

static Relay s_relay;

int relay_run(int port, int signal_fd, const char *path,
              char *const *sshd_argv, size_t sshd_argc) {
        int res;

        struct relay* relay = &s_relay;
        relay->port = port;
        relay->signal_fd = signal_fd;
        relay->path = path;
        relay->sshd = (Sshd) SSHD_NONE;
        relay->banner_grace = banner_grace(port_speed(port), virt_in_virtualbox());

        res = sshd_set_command(&relay->sshd, sshd_argv, sshd_argc);
        if (res < 0)
                return res;

        for (;;) {
                res = relay_wait_for_banner(relay);
                if (res <= 0)
                        return res;
                res = relay_session(relay);
                if (res <= 0)
                        return res;
        }
}
