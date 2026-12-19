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

static uint8_t random_byte(void) {
        static const uint8_t alphabet[] = { 'S', 'S', 'S', 'H', '-', '.', '0', '1', '9', '\r', '\n', 'x' };

        random_state ^= random_state << 13;
        random_state ^= random_state >> 7;
        random_state ^= random_state << 17;

        if ((random_state >> 40) & 1)
                return alphabet[(random_state >> 48) % sizeof(alphabet)];
        return (uint8_t) (random_state >> 56);
}

int main(int argc, char *argv[]) {
        unsigned iterations = argc > 1 ? (unsigned) atoi(argv[1]) : 200000;
        unsigned failures = 0;

        for (unsigned iteration = 0; iteration < iterations; iteration++) {
                bool in_session = iteration & 1;
                uint8_t buffer[256];
                size_t len = random_byte() % sizeof(buffer), i;
                const uint8_t *match = NULL, *match_end = NULL;
                size_t match_len = 0;
                BannerScanner scanner;
                bool matched = false;
                size_t data_len = 0;

                for (i = 0; i < len; i++)
                        buffer[i] = random_byte();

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
                /* The oracle is told nothing of the length cap; the inputs stay
                 * short of it.
                 */
                assert(len < BANNER_MAX);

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

        printf("%u streams, %u failed\n", iterations, failures);
        return failures ? 1 : 0;
}
