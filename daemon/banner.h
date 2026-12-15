/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A line longer than this is no identification string: sshd
 * rejects it (SSH_MAX_BANNER_LEN in OpenSSH's ssh.h).
 */
#define BANNER_MAX 8192u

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
