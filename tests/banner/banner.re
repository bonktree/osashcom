/* SPDX-License-Identifier: GPL-2.0-or-later */

/* Oracle for daemon/banner.c: the two patterns of the Python predecessor,
 * run through re2c instead of the hand-written automaton. meson.build
 * generates banner-generated.c from it where re2c is installed and links
 * it into the banner-oracle test next to the hand-written scanner, which
 * the test compares it with; see doc/osashcom.rst.
 */

#include <stddef.h>
#include <stdint.h>

typedef uint8_t YYCTYPE;

enum { ORACLE_NONE, ORACLE_BANNER, ORACLE_NEW_CLIENT };

/* The input is complete, so there is nothing to refill from. re2c asks
 * for more before it has made up its mind, also when a line ends right
 * at the limit; the byte after the limit is there for that.
 */
#define YYFILL(n) { (void) (n); return ORACLE_NONE; }

/* Which of the two patterns matches at start, and how long the
 * match is. [start, limit) is the input; the byte at limit is read
 * as lookahead, so it has to be there, and it must not be a newline.
 */
int oracle_at(const uint8_t *start, const uint8_t *limit, size_t *len) {
        const uint8_t *YYCURSOR = start;
        const uint8_t *YYLIMIT = limit + 1;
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
