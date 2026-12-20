/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A line longer than this is no identification string: sshd
 * rejects it (SSH_MAX_BANNER_LEN in OpenSSH's ssh.h).
 */
#define BANNER_MAX 8192u

/* How long the port may stay silent behind bytes that can still begin a
 * banner while a session runs, before they are passed on as data, see
 * banner_grace(): at least this whatever the line speed, at most this on a
 * slow one, and in a VirtualBox guest (virt.h) at most that, for its port
 * is as a rule run as fast as the guest takes, whatever speed it reports.
 */
#define BANNER_GRACE_MIN_USEC UINT64_C(50000)
#define BANNER_GRACE_MAX_USEC UINT64_C(512000)
#define BANNER_GRACE_VBOX_MAX_USEC UINT64_C(125000)

typedef enum BannerState {
        BANNER_NONE,
        BANNER_S,
        BANNER_SS,
        BANNER_SSH,
        BANNER_DASH,
        BANNER_MAJOR,
        BANNER_DOT,
        BANNER_MINOR,
        BANNER_LINE,
        BANNER_TAIL,
        BANNER_CR,
        /* Not a state: the candidate is a complete line. */
        BANNER_DONE,
} BannerState;

typedef struct BannerScanner {
        /* Which of the two lines counts as a banner, see banner.c. */
        bool in_session;

        BannerState state;

        /* The last bytes fed, with the candidate line at [start, end). */
        uint8_t bytes[BANNER_MAX + 2];
        size_t end;
        size_t start;
        /* Plain data that turned out not to begin a banner: [released,
         * start).
         */
        size_t released;
} BannerScanner;

typedef enum BannerResult {
        /* The byte is plain data. */
        BANNER_PASS,
        /* The byte may be the start of a banner; nothing is decided yet. */
        BANNER_HOLD,
        /* The candidate is a complete banner line: banner_scanner_line(). */
        BANNER_MATCH,
} BannerResult;

void banner_scanner_init(BannerScanner *s, bool in_session);

/* Feed one byte from the client. Whatever banner_scanner_data() returns
 * afterwards is plain data that came before the byte, and the byte itself
 * for BANNER_PASS. The scanner has to be initialized again after a match.
 */
BannerResult banner_feed(BannerScanner *s, uint8_t c);

/* Hand a candidate that is still pending over as plain data: afterwards
 * banner_scanner_data() returns it once, nothing is pending, and the
 * scanner goes on from the first state.
 */
void banner_scanner_flush(BannerScanner *s);

/* The grace for a port whose line speed is bits_per_second, as
 * port_speed() tells of it: twice the time the longest identification
 * string, 255 bytes (RFC 4253) of ten bits on the line, takes at that
 * speed, between BANNER_GRACE_MIN_USEC and BANNER_GRACE_MAX_USEC, or
 * BANNER_GRACE_VBOX_MAX_USEC in a VirtualBox guest; the maximum when the
 * speed is 0. A client's banner comes in one go, and behind a packet of
 * the running client's that ends in bytes that can begin one, sshd waits
 * for the rest.
 */
uint64_t banner_grace(unsigned long bits_per_second, bool fakeslow);

static inline const uint8_t *banner_scanner_data(const BannerScanner *s) {
        return s->bytes + s->released;
}

static inline size_t banner_scanner_data_len(const BannerScanner *s) {
        return s->start - s->released;
}

static inline const uint8_t *banner_scanner_line(const BannerScanner *s) {
        return s->bytes + s->start;
}

static inline size_t banner_scanner_line_len(const BannerScanner *s) {
        return s->end - s->start;
}

/* Bytes of an unfinished candidate line. */
static inline size_t banner_scanner_pending(const BannerScanner *s) {
        return s->end - s->start;
}
