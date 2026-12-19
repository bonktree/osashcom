/* SPDX-License-Identifier: GPL-2.0-or-later */

/* Compare the hand-written banner scanner with the re2c-generated
 * oracle on random streams. Both must find the same first banner,
 * at the same offset.
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "banner.h"

/* The scanner re2c generates from banner.re, banner-generated.c, and the
 * hand-written one in banner.c: meson.build links both instead of this file
 * including them, so that they are compiled apart. The enumerators are those
 * of banner.re.
 */
enum { ORACLE_NONE, ORACLE_BANNER, ORACLE_NEW_CLIENT };

int oracle_at(const uint8_t *start, const uint8_t *limit, size_t *len);

static uint64_t random_state = 0x243f6a8885a308d3;

static uint64_t random_next(void) {
        random_state ^= random_state << 13;
        random_state ^= random_state >> 7;
        random_state ^= random_state << 17;
        return random_state;
}

static unsigned random_below(unsigned n) {
        return (unsigned) (random_next() >> 24) % n;
}

/* Noise: half of its bytes from an alphabet leaning towards what a banner
 * is made of, half arbitrary.
 */
static uint8_t random_byte(void) {
        static const uint8_t alphabet[] = { 'S', 'S', 'S', 'H', '-', '.', '0', '1', '9', '\r', '\n', 'x' };
        uint64_t state = random_next();

        if ((state >> 40) & 1)
                return alphabet[(state >> 48) % sizeof(alphabet)];
        return (uint8_t) (state >> 56);
}

/* What a stream is made of, chosen per iteration. Left to random_byte()
 * alone, a complete banner turned up about once in half a million streams,
 * and the states behind a match stayed in the dark: so two streams in
 * three get a banner line, every other of them a damaged one, at a random
 * offset.
 */
enum { STREAM_BANNER, STREAM_BANNER_DAMAGED, STREAM_NOISE, STREAM_KINDS };

/* A banner line as a client sends it: "SSH-", one to three digits either
 * way, then either shape. Waiting for a client, the laxer line counts,
 * anything up to a newline; in a session only the strict one does, a dash
 * and software, and at most one carriage return, right before the newline.
 * Both are built: with a dash or with junk, with a carriage return at the
 * end, one in the middle, or none, and sometimes the newline is left out,
 * so that the line runs on into the noise behind it.
 */
static size_t random_banner(uint8_t *line) {
        static const uint8_t software[] =
                "OpenSSH_9.6p1 Debian-2+deb12u2 libssh-0.10.6 x.y-z_0123456789 ";
        size_t n = 0, body, i, cr;
        bool dash = random_below(2);

        memcpy(line, "SSH-", 4);
        n = 4;
        for (i = 0; i < 2; i++) {
                size_t digits = 1 + random_below(3);

                while (digits--)
                        line[n++] = (uint8_t) ('0' + random_below(10));
                if (i == 0)
                        line[n++] = '.';
        }
        if (dash)
                line[n++] = '-';
        body = random_below(24);
        for (i = 0; i < body; i++) {
                uint8_t c = dash ? software[random_below(sizeof(software) - 1)] : random_byte();

                line[n + i] = c;
        }
        /* Junk may hold a carriage return, anywhere but as the newline; the
         * software comment of a strict line may not, which is what damages
         * the second shape in a session.
         */
        for (i = 0; i < body; i++)
                if (line[n + i] == '\n')
                        line[n + i] = 'x';
        if (!dash && body && random_below(4) == 0) {
                cr = n + random_below(body);
                memmove(line + cr + 1, line + cr, body - (cr - n));
                line[cr] = '\r';
                body++;
        }
        n += body;
        switch (random_below(3)) {
        case 0:
                line[n++] = '\r';
                /* fall through */
        case 1:
                line[n++] = '\n';
        }
        return n;
}

/* One byte dropped or changed: a near miss, where both scanners have to
 * agree on where the candidate ends and the data begins again.
 */
static size_t damage(uint8_t *line, size_t len) {
        size_t at = random_below((unsigned) len);

        if (random_below(2)) {
                line[at] = random_byte();
        } else {
                memmove(line + at, line + at + 1, len - at - 1);
                len--;
        }
        return len;
}

int main(int argc, char *argv[]) {
        unsigned iterations = argc > 1 ? (unsigned) atoi(argv[1]) : 200000;
        unsigned failures = 0;
        unsigned long matched_in_session = 0, matched_idle = 0;

        for (unsigned iteration = 0; iteration < iterations; iteration++) {
                bool in_session = iteration & 1;
                /* Every 64th stream is longer than the scanner's storage, plain
                 * noise without an S: nothing is ever held, and the scanner
                 * has to slide its stored bytes to the front.
                 */
                bool long_noise = (iteration & 63) == 63;
                uint8_t buffer[sizeof(((BannerScanner *) 0)->bytes) + 64], line[64];
                size_t len = long_noise ? sizeof(buffer) - 1 : random_byte() % 256, i;
                size_t banner_len = 0, at = 0;
                unsigned stream_kind = random_below(STREAM_KINDS);
                const uint8_t *match = NULL, *match_end = NULL;
                size_t match_len = 0;
                BannerScanner scanner;
                bool matched = false;
                size_t data_len = 0;

                for (i = 0; i < len; i++) {
                        buffer[i] = random_byte();
                        if (long_noise && buffer[i] == 'S')
                                buffer[i] = 'x';
                }

                if (stream_kind != STREAM_NOISE && !long_noise) {
                        banner_len = random_banner(line);
                        if (stream_kind == STREAM_BANNER_DAMAGED)
                                banner_len = damage(line, banner_len);
                        if (banner_len <= len)
                                at = random_below((unsigned) (len - banner_len) + 1);
                        memcpy(buffer + at, line, banner_len);
                }
                /* The oracle reads one byte past the stream as lookahead. */
                buffer[len] = 0;

                for (i = 0; i < len && !match; i++) {
                        size_t l;
                        int kind = oracle_at(buffer + i, buffer + len, &l);

                        if (kind == ORACLE_NONE)
                                continue;
                        /* Waiting for a client, the laxer line is taken as well. */
                        if (!in_session || kind == ORACLE_NEW_CLIENT) {
                                match = buffer + i;
                                match_len = l;
                                match_end = match + l;
                        }
                }

                banner_scanner_init(&scanner, in_session);
                for (i = 0; i < len && !matched; i++) {
                        data_len += banner_scanner_data_len(&scanner);
                        matched = banner_feed(&scanner, buffer[i]) == BANNER_MATCH;
                }
                /* The oracle is told nothing of the length cap: a stream is
                 * short, or long noise without an S, so that no candidate
                 * line can outgrow it.
                 */
                assert(len < BANNER_MAX || long_noise);

                if (match) {
                        if (in_session)
                                matched_in_session++;
                        else
                                matched_idle++;
                }

                if (matched != (match != NULL)) {
                        failures++;
                        fprintf(stderr, "iteration %u: scanner %s, oracle %s\n", iteration,
                                matched ? "matched" : "did not match",
                                match ? "matched" : "did not match");
                        continue;
                }
                if (match) {
                        size_t line_len = banner_scanner_line_len(&scanner);

                        data_len += banner_scanner_data_len(&scanner);
                        if (line_len != match_len ||
                            memcmp(banner_scanner_line(&scanner), match, line_len) != 0 ||
                            data_len != (size_t) (match - buffer)) {
                                failures++;
                                fprintf(stderr, "iteration %u: scanner and oracle banners differ\n", iteration);
                        }
                } else {
                        data_len += banner_scanner_data_len(&scanner);
                        if (data_len + banner_scanner_pending(&scanner) != len ||
                            (match_end != NULL)) {
                                failures++;
                                fprintf(stderr, "iteration %u: %zu bytes in, %zu out and %zu pending\n",
                                        iteration, len, data_len, banner_scanner_pending(&scanner));
                        }
                }
        }

        printf("%u streams, %u failed; %lu matched in a session, %lu while idle\n",
               iterations, failures, matched_in_session, matched_idle);
        return failures ? 1 : 0;
}
