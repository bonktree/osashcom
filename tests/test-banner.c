/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "banner.h"

static unsigned checks, failures;

#define CHECK(cond) do { \
        checks++; \
        if (!(cond)) { \
                failures++; \
                fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
} while (0)

/* The stream fed to a scanner, and what came back: the plain data
 * released before the first banner, and the banner itself.
 */
#define INPUT_MAX 65536u

typedef struct Run {
        BannerScanner scanner;
        uint8_t data[INPUT_MAX];
        size_t data_len;
        bool matched;
        size_t fed;
} Run;

static void run_init(Run *run, bool in_session) {
        banner_scanner_init(&run->scanner, in_session);
        run->data_len = 0;
        run->matched = false;
        run->fed = 0;
}

static void run_feed(Run *run, uint8_t c) {
        if (run->matched)
                return;

        BannerResult result = banner_feed(&run->scanner, c);
        size_t len = banner_scanner_data_len(&run->scanner);

        assert(run->data_len + len <= sizeof(run->data));
        memcpy(run->data + run->data_len, banner_scanner_data(&run->scanner), len);
        run->data_len += len;
        run->fed++;
        run->matched = result == BANNER_MATCH;
}

static void run_input(Run *run, const void *input, size_t len) {
        const uint8_t *p = input;

        for (size_t i = 0; i < len; i++)
                run_feed(run, p[i]);
}

/* A plain reading of the two patterns, to compare the automaton
 * against: the first match in the input, or NULL.
 */
static const uint8_t *reference(const uint8_t *p, const uint8_t *end, bool in_session,
                                const uint8_t **ret_end) {
        for (; p + 4 <= end; p++) {
                const uint8_t *q;

                if (memcmp(p, "SSH-", 4) != 0)
                        continue;
                q = p + 4;
                if (q >= end || !(*q >= '0' && *q <= '9'))
                        continue;
                while (q < end && *q >= '0' && *q <= '9')
                        q++;
                if (q >= end || *q != '.')
                        continue;
                q++;
                if (q >= end || !(*q >= '0' && *q <= '9'))
                        continue;
                while (q < end && *q >= '0' && *q <= '9')
                        q++;

                if (in_session) {
                        if (q >= end || *q != '-')
                                continue;
                        q++;
                        while (q < end && *q != '\r' && *q != '\n')
                                q++;
                        if (q < end && *q == '\r')
                                q++;
                } else
                        while (q < end && *q != '\n')
                                q++;

                if (q < end && *q == '\n') {
                        if (q + 1 - p > BANNER_MAX)
                                /* Longer than sshd accepts, see BANNER_MAX. */
                                continue;
                        *ret_end = q + 1;
                        return p;
                }
        }

        return NULL;
}

static bool same(const void *a, size_t a_len, const void *b, size_t b_len) {
        return a_len == b_len && memcmp(a, b, a_len) == 0;
}

static void check_run(const char *name, bool in_session, const void *input, size_t len) {
        const uint8_t *end;
        const uint8_t *line = reference(input, (const uint8_t *) input + len, in_session, &end);
        Run run;

        run_init(&run, in_session);
        run_input(&run, input, len);

        checks++;
        if (run.matched != (line != NULL)) {
                failures++;
                fprintf(stderr, "%s: %s found a banner, the reference did not\n",
                        name, run.matched ? "scanner" : "reference");
                return;
        }
        if (line) {
                if (!same(banner_scanner_line(&run.scanner),
                          banner_scanner_line_len(&run.scanner),
                          line, (size_t) (end - line))) {
                        failures++;
                        fprintf(stderr, "%s: scanner line and reference line differ\n", name);
                        return;
                }
                if (!same(run.data, run.data_len, input,
                          (size_t) (line - (const uint8_t *) input))) {
                        failures++;
                        fprintf(stderr, "%s: data released before the banner differs\n", name);
                        return;
                }
        } else if (run.data_len + banner_scanner_pending(&run.scanner) != len) {
                failures++;
                fprintf(stderr, "%s: %zu bytes in, %zu out and %zu pending\n",
                        name, len, run.data_len, banner_scanner_pending(&run.scanner));
                return;
        }
}

static void check(const char *name, bool in_session, const char *input) {
        check_run(name, in_session, input, strlen(input));
}

/* xorshift64, so that a failure can be reproduced. */
static uint64_t random_state = 0x9e3779b97f4a7c15;

static uint8_t random_byte(void) {
        random_state ^= random_state << 13;
        random_state ^= random_state >> 7;
        random_state ^= random_state << 17;

        /* Half of the bytes come from what the patterns are made of, the
         * other half from anywhere: both the hits and the near misses
         * matter.
         */
        static const uint8_t alphabet[] =
                { 'S', 'S', 'S', 'H', '-', '.', '0', '1', '9', '\r', '\n', 'x' };

        if ((random_state >> 40) & 1)
                return alphabet[(random_state >> 48) % sizeof(alphabet)];
        return (uint8_t) (random_state >> 56);
}

static void fill(uint8_t *buffer, size_t len, uint8_t c) {
        memset(buffer, c, len);
}

int main(int argc, char *argv[]) {
        bool quick = argc > 1 && strcmp(argv[1], "--quick") == 0;

        /* While waiting for a client. */
        check("idle: junk before the banner", false, "junk\nSSH-2.0-OpenSSH_9.6\r\nkex");
        check("idle: old protocol version", false, "SSH-1.99-x\n");
        check("idle: several digits", false, "SSH-10.20.30\n");
        check("idle: no software version", false, "SSH-2.0\n");
        check("idle: no dash", false, "SSH-2.0x\n");
        check("idle: CR inside the line", false, "SSH-2.0-a\rb\n");
        check("idle: incomplete", false, "SSH-2.0");
        check("idle: candidate collapses", false, "SSH-2S");
        check("idle: extra S in front", false, "SSSSH-2.0-x\n");
        check("idle: candidate starts over", false, "SSHSSH-2.0-x\n");
        check("idle: lowercase", false, "ssh-2.0-x\n");
        check("idle: junk only", false, "junk\nnotssh\x01\n");

        /* While a session is running. */
        check("session: OpenSSH banner", true, "SSH-2.0-OpenSSH_9.6\r\n");
        check("session: LF only", true, "SSH-2.0-x\n");
        check("session: empty version", true, "SSH-2.0-\n");
        check("session: empty version and CR", true, "SSH-2.0-\r\n");
        check("session: no dash", true, "SSH-2.0\n");
        check("session: no dash, again", true, "SSH-2.0x\n");
        check("session: CR inside the line", true, "SSH-2.0-a\rb\n");
        check("session: CR CR LF", true, "SSH-2.0-x\r\r\n");
        check("session: second version number", true, "SSH-2.0.1-x\n");
        check("session: CR then another banner", true, "SSH-2.0-x\rSSH-2.0-y\n");
        check("session: CR then junk, then another banner", true, "SSH-2.0-\rX\nSSH-2.0-z\n");
        check("session: data before the banner", true, "abcSSH-2.0-y\n");
        check("session: first of two", true, "SSH-2.0-x\r\nSSH-2.0-y\r\n");
        check("session: several digits", true, "SSH-12.34-abc\n");
        check("session: incomplete", true, "SSH-2.0-x");
        check("session: candidate collapses", true, "SSH-2.0S");

        /* A pending candidate is dropped when the scanner starts over. */
        {
                Run run;

                run_init(&run, false);
                run_input(&run, "SSH-2.0", 7);
                CHECK(banner_scanner_pending(&run.scanner) == 7);
                banner_scanner_init(&run.scanner, false);
                CHECK(banner_scanner_pending(&run.scanner) == 0);
                run_input(&run, "SSH-2.0-y\n", 10);
                CHECK(run.matched);
                CHECK(same(banner_scanner_line(&run.scanner),
                           banner_scanner_line_len(&run.scanner), "SSH-2.0-y\n", 10));
        }

        /* A pending candidate handed over as data comes back once, whole, and
         * the scanner goes on from the first state; nothing pending, nothing
         * comes back.
         */
        {
                Run run;
                size_t len;

                run_init(&run, true);
                banner_scanner_flush(&run.scanner);
                CHECK(banner_scanner_data_len(&run.scanner) == 0);

                run_input(&run, "abSSH-2.0", 9);
                CHECK(banner_scanner_pending(&run.scanner) == 7);
                banner_scanner_flush(&run.scanner);
                len = banner_scanner_data_len(&run.scanner);
                CHECK(len == 7 && banner_scanner_pending(&run.scanner) == 0);
                memcpy(run.data + run.data_len, banner_scanner_data(&run.scanner), len);
                run.data_len += len;
                run_input(&run, "xSSH-2.0-y\n", 11);
                CHECK(run.matched);
                CHECK(same(run.data, run.data_len, "abSSH-2.0x", 10));
        }

        /* The grace: twice a longest banner at the line speed, within its bounds. */
        CHECK(banner_grace(0, false) == BANNER_GRACE_MAX_USEC);
        CHECK(banner_grace(4800, false) == BANNER_GRACE_MAX_USEC);
        CHECK(banner_grace(9600, false) == BANNER_GRACE_MAX_USEC);
        CHECK(banner_grace(19200, false) == UINT64_C(265625));
        CHECK(banner_grace(38400, false) == UINT64_C(132812));
        CHECK(banner_grace(57600, false) == UINT64_C(88541));
        CHECK(banner_grace(115200, false) == BANNER_GRACE_MIN_USEC);
        CHECK(banner_grace(4000000, false) == BANNER_GRACE_MIN_USEC);

        /* The same in a VirtualBox guest, cut short. */
        CHECK(banner_grace(0, true) == BANNER_GRACE_VBOX_MAX_USEC);
        CHECK(banner_grace(9600, true) == BANNER_GRACE_VBOX_MAX_USEC);
        CHECK(banner_grace(38400, true) == BANNER_GRACE_VBOX_MAX_USEC);
        CHECK(banner_grace(57600, true) == UINT64_C(88541));
        CHECK(banner_grace(115200, true) == BANNER_GRACE_MIN_USEC);

        /* The length cap: a line as long as sshd accepts is a banner, a
         * longer one is data.
         */
        {
                uint8_t buffer[BANNER_MAX + 32];
                const size_t prefix = 8, lf = 1;
                size_t fill_len = BANNER_MAX - prefix - lf;

                fill(buffer, sizeof(buffer), 'a');
                memcpy(buffer, "SSH-2.0-", prefix);
                buffer[prefix + fill_len] = '\n';
                buffer[prefix + fill_len + 1] = '\0';
                check_run("idle: longest line", false, buffer, BANNER_MAX);
                check_run("session: longest line", true, buffer, BANNER_MAX);

                fill_len++;
                buffer[prefix + fill_len] = '\n';
                check_run("idle: one byte too long", false, buffer, BANNER_MAX + 1);
                check_run("session: one byte too long", true, buffer, BANNER_MAX + 1);

                /* Too long, and a real banner after it: the rest of the long line
                 * is data.
                 */
                memcpy(buffer + BANNER_MAX + 1, "SSH-2.0-y\n", 10);
                check_run("idle: too long, then a banner", false, buffer, BANNER_MAX + 11);
                check_run("session: too long, then a banner", true, buffer, BANNER_MAX + 11);

                /* Too many digits. */
                uint8_t digits[9010];

                fill(digits, sizeof(digits), '7');
                memcpy(digits, "SSH-", 4);
                digits[4 + 9000] = '.';
                digits[4 + 9001] = '1';
                digits[4 + 9002] = '\n';
                check_run("idle: endless digits", false, digits, 4 + 9003);
        }

        /* Random streams against the reference. */
        for (unsigned iteration = 0; iteration < (quick ? 2000u : 200000u); iteration++) {
                uint8_t buffer[512];
                size_t len = random_byte() * 2 % sizeof(buffer);

                for (size_t i = 0; i < len; i++)
                        buffer[i] = random_byte();

                check_run("random", iteration & 1, buffer, len);
        }

        printf("%u checks, %u failed\n", checks, failures);
        return failures ? 1 : 0;
}
