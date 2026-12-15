/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

/* What the compilers are asked for beyond C99: gcc's and clang's ways to
 * run an expression again after a signal, to count an array and refuse a
 * pointer, and to fail a compilation. Nothing of it is used at run time,
 * TEMP_FAILURE_RETRY() aside.
 */

#include <errno.h>

/* glibc and musl have this in <unistd.h>; the BSDs do not. */
#ifndef TEMP_FAILURE_RETRY
#define TEMP_FAILURE_RETRY(expression) (__extension__ ({ \
        long int __result; \
        do __result = (long int) (expression); \
        while (__result == -1L && errno == EINTR); \
        __result; }))
#endif

/* TEMP_FAILURE_RETRY() under a shorter name;
 * a function cannot take an expression, so this is a macro too.
 */
#define intr_retry(expr) TEMP_FAILURE_RETRY(expr)

/* Fails to compile when expr is false: where a size is wanted, or where
 * a statement is (assert_cc).
 */
#define BUILD_BUG_ON_ZERO(expr) ((int) sizeof(char[1 - 2 * !!(expr)]) - 1)
#define assert_cc(expr) _Static_assert(expr, #expr)

/* The number of elements of an array; given a pointer, it does not
 * compile.
 */
#define MUST_BE_ARRAY(a_) \
        BUILD_BUG_ON_ZERO(__builtin_types_compatible_p(__typeof__(a_), __typeof__(&(a_)[0])))
#define ARRAY_SIZE(a_) (sizeof(a_) / sizeof((a_)[0]) + MUST_BE_ARRAY(a_))
