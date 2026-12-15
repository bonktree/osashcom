/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <sys/types.h>

/* read() and write() that start over when a signal gets in the
 * way.
 */
ssize_t read_retry(int fd, void *buf, size_t count);
ssize_t write_retry(int fd, const void *buf, size_t count);

/* The same, going on after a short transfer until the whole buffer is
 * done. On a non-blocking descriptor the result is that of read() or
 * write() itself: a short count, or -1 with EAGAIN when nothing was
 * transferred.
 */
ssize_t read_loop(int fd, char *buffer, size_t count);
ssize_t write_loop(int fd, const char *buffer, size_t count);
