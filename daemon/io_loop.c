/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <unistd.h>

#include "io_loop.h"

#include "compiler.h"

ssize_t read_retry(int fd, void *buf, size_t count) {
        return TEMP_FAILURE_RETRY(read(fd, buf, count));
}

ssize_t write_retry(int fd, const void *buf, size_t count) {
        return TEMP_FAILURE_RETRY(write(fd, buf, count));
}

ssize_t read_loop(int fd, char *buffer, size_t count) {
        ssize_t offset = 0;

        while (count > 0) {
                ssize_t block = read_retry(fd, &buffer[offset], count);

                if (block <= 0)
                        return offset > 0 ? offset : block;
                offset += block;
                count -= (size_t) block;
        }

        return offset;
}

ssize_t write_loop(int fd, const char *buffer, size_t count) {
        ssize_t offset = 0;

        while (count > 0) {
                ssize_t block = write_retry(fd, &buffer[offset], count);

                if (block <= 0)
                        return offset > 0 ? offset : block;
                offset += block;
                count -= (size_t) block;
        }

        return offset;
}
