/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Whether the DMI strings say VirtualBox, as systemd-detect-virt reads them
 * (/sys/class/dmi/id): the product name, the system vendor or the board
 * vendor begins with one of its names. NULL for a string the firmware did
 * not give.
 */
bool virt_dmi_is_virtualbox(const char *product_name, const char *sys_vendor,
                            const char *board_vendor);

/* Whether the hypervisor vendor string of CPUID leaf 0x40000000, in EBX,
 * ECX and EDX in this order, is VirtualBox's.
 */
bool virt_cpuid_is_virtualbox(uint32_t ebx, uint32_t ecx, uint32_t edx);

/* Whether this runs in a VirtualBox guest: the DMI strings say so where
 * the firmware gives any, elsewhere on x86 the name the hypervisor gives
 * the CPU for itself.
 */
bool virt_in_virtualbox(void);
