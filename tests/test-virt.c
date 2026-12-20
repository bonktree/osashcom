/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "virt.h"

static unsigned checks, failures;

#define CHECK(cond) do { \
        checks++; \
        if (!(cond)) { \
                failures++; \
                fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
} while (0)

/* The four bytes of a little-endian register, as CPUID gives a string. */
static uint32_t reg(const char *four) {
        return (uint32_t) (unsigned char) four[0] |
                (uint32_t) (unsigned char) four[1] << 8 |
                (uint32_t) (unsigned char) four[2] << 16 |
                (uint32_t) (unsigned char) four[3] << 24;
}

int main(void) {
        /* The DMI strings, in any of the three files and each on its own. */
        CHECK(virt_dmi_is_virtualbox("VirtualBox", "innotek GmbH", "Oracle Corporation"));
        CHECK(virt_dmi_is_virtualbox("VirtualBox", "", ""));
        CHECK(virt_dmi_is_virtualbox("", "innotek GmbH", ""));
        CHECK(virt_dmi_is_virtualbox("", "", "Oracle Corporation"));
        CHECK(virt_dmi_is_virtualbox("VirtualBox 7.2", NULL, NULL));
        CHECK(virt_dmi_is_virtualbox(NULL, "innotek GmbH", NULL));

        /* Other machines, among them Oracle's servers, which the board vendor
         * takes for VirtualBox guests, as systemd-detect-virt does.
         */
        CHECK(!virt_dmi_is_virtualbox("HONOR", "MRA-XXX", ""));
        CHECK(!virt_dmi_is_virtualbox("", "", ""));
        CHECK(!virt_dmi_is_virtualbox(NULL, NULL, NULL));
        CHECK(!virt_dmi_is_virtualbox("KVM", "QEMU", "Fedora"));
        CHECK(!virt_dmi_is_virtualbox("Oracle", "", ""));
        CHECK(virt_dmi_is_virtualbox("Oracle Server X5-2", "Oracle Corporation", ""));

        /* CPUID leaf 0x40000000: VirtualBox's name for itself, and others'. */
        CHECK(virt_cpuid_is_virtualbox(reg("VBox"), reg("VBox"), reg("VBox")));
        CHECK(!virt_cpuid_is_virtualbox(reg("VBox"), reg("VBox"), reg("KVM ")));
        CHECK(!virt_cpuid_is_virtualbox(reg("KVMK"), reg("VMKV"), reg("MKVM")));
        CHECK(!virt_cpuid_is_virtualbox(reg("Micr"), reg("osof"), reg("t Hv")));
        CHECK(!virt_cpuid_is_virtualbox(0, 0, 0));

        /* Whatever this machine is, the answer is the same twice. */
        CHECK(virt_in_virtualbox() == virt_in_virtualbox());

        printf("%u checks, %u failed\n", checks, failures);
        return failures ? 1 : 0;
}
