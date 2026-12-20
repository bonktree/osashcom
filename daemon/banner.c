/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <string.h>

#include "banner.h"

/*
 * Two lines tell a client from noise, the same two the Python predecessor
 * searched for:
 *
 * While waiting for a client:
 *   SSH-[0-9]+ "." [0-9]+ [^\n]* "\n"
 * While a session is running:
 *   SSH-[0-9]+ "." [0-9]+ "-" [^\r\n]* "\r"? "\n"
 *
 * The second one is stricter because it is looked for in encrypted
 * traffic, where "SSH-" and a version turn up by chance: the dash after
 * the version and a line that ends right after its first CR make that a
 * great deal less likely.
 *
 * The scanner is a hand-written automaton rather than re2c output. re2c
 * matches at its cursor, so a search would still need a loop around it,
 * and the real work here is to hold back the bytes of a possible banner
 * instead of forwarding them to the running sshd, across any read
 * boundary; a generated tokenizer is of no help with that, and for this
 * handful of states it was no shorter than this file.
 *
 * The automaton keeps the longest suffix of what it was fed that can still
 * begin a banner: the candidate line. When that suffix shrinks, the bytes
 * in front of it cannot be part of a match any more ("SSSH-", "SSH-2S")
 * and are handed back as plain data at once. So a candidate is completed
 * or given up within one line, and it is given up once it is longer than
 * sshd would accept.
 */

static bool digit(uint8_t c) {
        return c >= '0' && c <= '9';
}

/* The state after the byte just stored, and the length of the
 * candidate that state stands for; "depth" counts the bytes stored
 * so far, that byte included.
 */
static BannerState step(const BannerScanner *s, size_t depth, size_t *ret_depth) {
        uint8_t c = s->bytes[s->end - 1];

        /* Longer than any line sshd accepts, whichever state. */
        if (s->state != BANNER_NONE && depth > BANNER_MAX)
                goto fail;

        switch (s->state) {
        case BANNER_NONE:
                *ret_depth = c == 'S' ? 1 : 0;
                return c == 'S' ? BANNER_S : BANNER_NONE;
        case BANNER_S:
                if (c == 'S') {
                        *ret_depth = 2;
                        return BANNER_SS;
                }
                goto fail;
        case BANNER_SS:
                if (c == 'S') {
                        *ret_depth = 2;
                        return BANNER_SS;
                }
                if (c == 'H') {
                        *ret_depth = 3;
                        return BANNER_SSH;
                }
                goto fail;
        case BANNER_SSH:
                if (c == '-') {
                        *ret_depth = 4;
                        return BANNER_DASH;
                }
                goto fail;
        case BANNER_DASH:
                if (digit(c)) {
                        *ret_depth = depth;
                        return BANNER_MAJOR;
                }
                goto fail;
        case BANNER_MAJOR:
                if (digit(c) || c == '.') {
                        *ret_depth = depth;
                        return c == '.' ? BANNER_DOT : BANNER_MAJOR;
                }
                goto fail;
        case BANNER_DOT:
                if (digit(c)) {
                        *ret_depth = depth;
                        return BANNER_MINOR;
                }
                goto fail;
        case BANNER_MINOR:
                if (digit(c)) {
                        *ret_depth = depth;
                        return BANNER_MINOR;
                }
                if (s->in_session) {
                        if (c == '-') {
                                *ret_depth = depth;
                                return BANNER_TAIL;
                        }
                        goto fail;
                }
                *ret_depth = depth;
                return c == '\n' ? BANNER_DONE : BANNER_LINE;
        case BANNER_LINE:
                *ret_depth = depth;
                return c == '\n' ? BANNER_DONE : BANNER_LINE;
        case BANNER_TAIL:
                *ret_depth = depth;
                if (c == '\n')
                        return BANNER_DONE;
                return c == '\r' ? BANNER_CR : BANNER_TAIL;
        case BANNER_CR:
                if (c == '\n') {
                        *ret_depth = depth;
                        return BANNER_DONE;
                }
                goto fail;
        default:
                assert(false);
        }

fail:
        /* Not a banner after all. The byte may begin the next candidate:
         * "SSH-2S" and "SSSH-" are plain data only up to their last S.
         */
        *ret_depth = c == 'S' ? 1 : 0;
        return c == 'S' ? BANNER_S : BANNER_NONE;
}

void banner_scanner_init(BannerScanner *s, bool in_session) {
        *s = (BannerScanner) { .in_session = in_session };
}

BannerResult banner_feed(BannerScanner *s, uint8_t c) {
        size_t depth;
        BannerState next;

        /* Whatever was released by the previous byte has been consumed. */
        s->released = s->start;

        if (s->end == sizeof(s->bytes)) {
                /* Slide the candidate to the front; a line never fills the buffer. */
                memmove(s->bytes, s->bytes + s->start, s->end - s->start);
                s->end -= s->start;
                s->released = s->start = 0;
        }

        s->bytes[s->end++] = c;

        next = step(s, s->end - s->start, &depth);
        s->start = s->end - depth;
        s->state = next == BANNER_DONE ? BANNER_NONE : next;

        if (next == BANNER_DONE)
                return BANNER_MATCH;

        return depth > 0 ? BANNER_HOLD : BANNER_PASS;
}

void banner_scanner_flush(BannerScanner *s) {
        /* The candidate is plain data from here on, handed back once. */
        s->released = s->start;
        s->start = s->end;
        s->state = BANNER_NONE;
}

uint64_t banner_grace(unsigned long bits_per_second, bool fakeslow) {
        uint64_t limit = fakeslow ? BANNER_GRACE_VBOX_MAX_USEC : BANNER_GRACE_MAX_USEC;
        uint64_t grace;

        if (bits_per_second == 0)
                return limit;

        grace = UINT64_C(2) * 255 * 10 * UINT64_C(1000000) / bits_per_second;
        if (grace < BANNER_GRACE_MIN_USEC)
                return BANNER_GRACE_MIN_USEC;
        return grace > limit ? limit : grace;
}
