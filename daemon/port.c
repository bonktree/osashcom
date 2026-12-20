/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>

#include "port.h"

#include "compiler.h"
#include "osashcom.h"

int port_open(const char *path, int signal_fd) {
        struct stat st;
        int fd, r;

        /* A tty that is being closed right now may answer EIO for a
         * moment.
         */
        for (unsigned tries = 0;; tries++) {
                fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
                if (fd >= 0)
                        break;
                if (errno != EIO || tries >= 20)
                        return log_error_errno(errno, "Failed to open %s: %m", path);
                (void) sleep_usec(50 * 1000);
        }

        if (fstat(fd, &st) < 0) {
                r = log_error_errno(errno, "Failed to stat %s: %m", path);
                goto fail;
        }

        if (!S_ISCHR(st.st_mode)) {
                r = log_error_errno(ENOTTY, "%s: not a character device", path);
                goto fail;
        }

        /* Try to refuse later opens by unprivileged processes;
         * see doc/osashcom.rst.
         * TIOCEXCL only keeps unprivileged processes
         * out, and it only lasts until the last close.
         */
        if (ioctl(fd, TIOCEXCL, 0) < 0)
                log_info("TIOCEXCL on %s failed, continuing: %m", path);

        /* Wait until no other process holds an advisory lock on the device.
         * Never blocked inside flock(): with SA_RESTART the kernel would
         * restart the call after a stop signal, and the wait would never
         * end.
         */
        for (bool reported = false;;) {
                if (flock(fd, LOCK_EX | LOCK_NB) == 0)
                        break;
                if (errno == EINTR)
                        goto signal;
                if (errno != EAGAIN) {
                        /* Without the lock the port is still served, just not guarded. */
                        log_info("Failed to lock %s, continuing: %m", path);
                        break;
                }
                if (!reported) {
                        log_info("%s is in use by another process, waiting for it", path);
                        reported = true;
                }

signal:
                if (poll_one_fd_readable(signal_fd, 100)) {
                        r = -EINTR;
                        goto fail;
                }
        }

        return fd;

fail:
        close(fd);
        return r;
}

int port_set_mode(int fd) {
        struct termios mode;

        if (intr_retry(tcgetattr(fd, &mode)) < 0)
                return -errno;

        /* Nothing of what the port had before can be trusted to be transparent
         * (doc/termios-mode.rst), so the software flags are cleared outright
         * and the character framing is fixed; the baud rate is untouched.
         */
        mode.c_iflag = mode.c_oflag = mode.c_lflag = 0;
        mode.c_cflag &= (tcflag_t) ~(PARENB | CSIZE);
        mode.c_cflag |= CS8;
        mode.c_cc[VMIN] = 1;
        mode.c_cc[VTIME] = 0;

        if (intr_retry(tcsetattr(fd, TCSAFLUSH, &mode)) < 0)
                return -errno;

        return 0;
}

/* What tcgetattr() reports as the line speed, in bits per second; 0 for a
 * port that hangs up (B0) or names a speed that is not one of these.
 */
static unsigned long bits_per_second(speed_t speed) {
        static const struct {
                speed_t code;
                unsigned long bits;
        } rates[] = {
                { B50, 50 },       { B75, 75 },       { B110, 110 },     { B134, 134 },
                { B150, 150 },     { B200, 200 },     { B300, 300 },     { B600, 600 },
                { B1200, 1200 },   { B1800, 1800 },   { B2400, 2400 },   { B4800, 4800 },
                { B9600, 9600 },   { B19200, 19200 }, { B38400, 38400 },
#ifdef B57600
                { B57600, 57600 },
#endif
#ifdef B115200
                { B115200, 115200 },
#endif
#ifdef B230400
                { B230400, 230400 },
#endif
#ifdef B460800
                { B460800, 460800 },
#endif
#ifdef B921600
                { B921600, 921600 },
#endif
        };

        for (size_t i = 0; i < ARRAY_SIZE(rates); i++)
                if (rates[i].code == speed)
                        return rates[i].bits;
        return 0;
}

unsigned long port_speed(int fd) {
        struct termios mode;

        if (intr_retry(tcgetattr(fd, &mode)) < 0)
                return 0;

        return bits_per_second(cfgetispeed(&mode));
}

void port_oflush(int fd) {
        (void) tcflush(fd, TCOFLUSH);
}

/* What the kernel has not sent yet; negative when the port does not tell. */
static int port_unsent(int fd) {
        int pending;

        return ioctl(fd, TIOCOUTQ, &pending) < 0 ? -1 : pending;
}

void port_close(int fd) {
        usec_t until = now_usec() + DRAIN_TOTAL_TIMEOUT_USEC;
        usec_t deadline = until;
        int pending, last = -1;

        while ((pending = port_unsent(fd)) > 0) {
                if (pending != last) {
                        /* Something went out: the port gets as long again. */
                        last = pending;
                        deadline = earliest(now_usec() + DRAIN_TIMEOUT_USEC, until);
                }
                if (now_usec() >= deadline) {
                        port_oflush(fd);
                        break;
                }
                (void) sleep_usec(10 * 1000);
        }

        close(fd);
}
