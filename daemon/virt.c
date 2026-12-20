/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Whether this is a VirtualBox guest, for the banner grace (banner.c). The
 * serial port of a VirtualBox guest is as a rule a TCP socket or a pipe that
 * the emulation runs as fast as the guest takes, whatever line speed the
 * guest programs; only a host serial device is set to that speed, and the
 * guest cannot tell the two apart. So there the grace is cut short, and the
 * two ways systemd-detect-virt tells a VirtualBox guest are used: the DMI
 * strings, which the hypervisor's firmware writes, and, where there are
 * none, the name the hypervisor gives the CPU for itself.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#if defined(__i386__) || defined(__x86_64__)
#include <cpuid.h>
#endif

#include "compiler.h"
#include "virt.h"

bool virt_dmi_is_virtualbox(const char *product_name, const char *sys_vendor,
                            const char *board_vendor) {
        /* The names of VirtualBox in those files. The last is the board
         * vendor, which Oracle's servers have too: the price of taking one
         * of those for a VirtualBox guest is the shorter grace.
         */
        static const char *const names[] = {
                "VirtualBox", "innotek GmbH", "Oracle Corporation",
        };
        const char *const strings[] = { product_name, sys_vendor, board_vendor };

        for (size_t i = 0; i < ARRAY_SIZE(strings); i++)
                for (size_t j = 0; j < ARRAY_SIZE(names); j++)
                        if (strings[i] != NULL &&
                            strncmp(strings[i], names[j], strlen(names[j])) == 0)
                                return true;
        return false;
}

bool virt_cpuid_is_virtualbox(uint32_t ebx, uint32_t ecx, uint32_t edx) {
        const uint32_t vendor[3] = { ebx, ecx, edx };

        return memcmp(vendor, "VBoxVBoxVBox", 12) == 0;
}

/* One of /sys/class/dmi/id without its newline; negative when the firmware
 * gave none.
 */
static int read_dmi_string(const char *name, char *text, size_t size) {
        char path[64];
        ssize_t n;
        int fd, len;

        snprintf(path, sizeof(path), "/sys/class/dmi/id/%s", name);
        fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0)
                return -errno;
        n = intr_retry(read(fd, text, size - 1));
        len = n < 0 ? -errno : (int) n;
        close(fd);
        if (len > 0 && text[len - 1] == '\n')
                len--;
        text[len > 0 ? (size_t) len : 0] = '\0';
        return len;
}

#if defined(__i386__) || defined(__x86_64__)
/* The hypervisor's name for itself, CPUID leaf 0x40000000, which says
 * something only when leaf 1 says there is a hypervisor.
 */
static bool cpuid_is_virtualbox(void) {
        uint32_t eax, ebx, ecx, edx;

        if (__get_cpuid(1, &eax, &ebx, &ecx, &edx) == 0 || (ecx & UINT32_C(0x80000000)) == 0)
                return false;
        __cpuid_count(UINT32_C(0x40000000), 0, eax, ebx, ecx, edx);
        return virt_cpuid_is_virtualbox(ebx, ecx, edx);
}
#else
static bool cpuid_is_virtualbox(void) {
        return false;
}
#endif

bool virt_in_virtualbox(void) {
        char product_name[64], sys_vendor[64], board_vendor[64];

        if (read_dmi_string("product_name", product_name, sizeof(product_name)) < 0)
                /* No DMI: the CPU decides. */
                return cpuid_is_virtualbox();

        /* DMI is there and decides, as in systemd-detect-virt: the strings
         * are what the hypervisor's firmware put there, while the CPU's name
         * for the hypervisor can be kept from the guest.
         */
        if (read_dmi_string("sys_vendor", sys_vendor, sizeof(sys_vendor)) < 0)
                sys_vendor[0] = '\0';
        if (read_dmi_string("board_vendor", board_vendor, sizeof(board_vendor)) < 0)
                board_vendor[0] = '\0';
        return virt_dmi_is_virtualbox(product_name, sys_vendor, board_vendor);
}
