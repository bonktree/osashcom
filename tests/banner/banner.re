/* SPDX-License-Identifier: GPL-2.0-or-later */

/* Oracle for daemon/banner.c: the two patterns of the Python predecessor,
 * run through re2c instead of the hand-written automaton. meson.build
 * generates banner-generated.c from it where re2c is installed and links
 * it into the banner-oracle test next to the hand-written scanner, which
 * the test compares it with; see doc/osashcom.md.
 */

#include <stddef.h>
#include <stdint.h>

typedef uint8_t YYCTYPE;

enum { ORACLE_NONE, ORACLE_BANNER, ORACLE_NEW_CLIENT };

/* The input is complete, so there is nothing to refill from. */
#define YYFILL(n) { (void) (n); return ORACLE_NONE; }

/* Which of the two patterns matches at start, and how long the
 * match is.
 */
int oracle_at(const uint8_t *start, const uint8_t *limit, size_t *len) {
        const uint8_t *YYCURSOR = start;
        const uint8_t *YYLIMIT = limit;
        const uint8_t *YYMARKER;

        /*!re2c
                "SSH-" [0-9]+ "." [0-9]+ "-" [^\r\n]* "\r"? "\n" {
                        *len = (size_t) (YYCURSOR - start);
                        return ORACLE_NEW_CLIENT;
                }
                "SSH-" [0-9]+ "." [0-9]+ [^\n]* "\n" {
                        *len = (size_t) (YYCURSOR - start);
                        return ORACLE_BANNER;
                }
                * {
                        return ORACLE_NONE;
                }
        */
}
