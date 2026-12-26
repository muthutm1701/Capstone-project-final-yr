/*
 * handoff.h - 16-byte mailbox at the very top of SRAM, written by the
 * bootloader just before it jumps, read by the app at start-up.
 * Jumping is not a reset, so SRAM keeps its contents; both linker scripts set
 * _estack to 0x2001FFF0 so neither stack ever overwrites these bytes.
 */
#ifndef HANDOFF_H
#define HANDOFF_H

#include <stdint.h>

#define BOOT_HANDOFF_ADDR   0x2001FFF0u
#define BOOT_HANDOFF_MAGIC  0xB007CAFEu

typedef struct {
    uint32_t magic;
    uint8_t  why;           /* boot_why_t */
    uint8_t  trial;         /* trial number when why == TRIAL */
    uint8_t  slot;
    uint8_t  reserved;
    uint32_t reset_reason;  /* PORT_RESET_* mask seen by the bootloader */
    uint32_t verify_us;
} boot_handoff_t;

_Static_assert(sizeof(boot_handoff_t) == 16, "handoff mailbox is 16 bytes");

#define BOOT_HANDOFF ((volatile boot_handoff_t *)BOOT_HANDOFF_ADDR)

#endif
