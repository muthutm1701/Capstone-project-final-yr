/*
 * sb_config.h - flash memory map and fixed parameters (handoff Section 6).
 *
 * STM32F446RE flash (RM0390, "Embedded Flash memory"): 512 KB starting at
 * 0x0800_0000, split into 8 sectors: S0-S3 = 16 KB, S4 = 64 KB, S5-S7 = 128 KB.
 * Flash can only be erased one whole sector at a time, which is why every
 * region below starts on a sector boundary.
 *
 * Names use an SB_ prefix so they never clash with CMSIS (e.g. FLASH_BASE).
 */
#ifndef SB_CONFIG_H
#define SB_CONFIG_H

#include <stdint.h>

#define SB_FLASH_BASE        0x08000000u
#define SB_FLASH_SIZE        (512u * 1024u)
#define SB_FLASH_SECTORS     8u

/* S0..S2: bootloader + public key. Never erased by our code. */
#define SB_BOOT_BASE         0x08000000u
#define SB_BOOT_SIZE         0x0000C000u      /* 48 KB */
#define SB_BOOT_LAST_SECTOR  2u

/* Two metadata copies in different sectors (power-safe state record). */
#define SB_META_A_ADDR       0x0800C000u      /* S3, 16 KB */
#define SB_META_A_SECTOR     3u
#define SB_META_B_ADDR       0x08010000u      /* S4, 64 KB */
#define SB_META_B_SECTOR     4u

/* Two firmware slots, one 128 KB sector each. */
#define SB_SLOT_A_BASE       0x08020000u      /* S5 */
#define SB_SLOT_A_SECTOR     5u
#define SB_SLOT_B_BASE       0x08040000u      /* S6 */
#define SB_SLOT_B_SECTOR     6u
#define SB_SLOT_SIZE         0x00020000u      /* 128 KB */

/* S7: reserved (future use, MCUboot scratch, logs). */
#define SB_RESERVED_BASE     0x08060000u
#define SB_RESERVED_SECTOR   7u

/* A pending image must confirm itself within this many boots (R5). */
#define SB_MAX_TRIALS        3u

/* Research ablations: each one deliberately removes a safety mechanism so the
 * power-cut simulator can show what that mechanism prevents. PC only. */
#if (defined(SB_ABLATION_SINGLE_META) || defined(SB_ABLATION_NO_META_CRC) || \
     defined(SB_ABLATION_NAIVE_ORDER)) && !defined(SB_SIM)
#error "SB_ABLATION_* weakens the bootloader and is only allowed in the PC simulator"
#endif

#endif /* SB_CONFIG_H */
