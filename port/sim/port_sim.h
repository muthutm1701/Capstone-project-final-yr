/*
 * port_sim.h - PC-only extras of the simulated port: fake flash access,
 * persistence, and power-cut injection (handoff 1.1 and 2.1).
 */
#ifndef PORT_SIM_H
#define PORT_SIM_H

#include <setjmp.h>
#include <stdint.h>
#include "port.h"

/* ---- fake flash ---------------------------------------------------------- */
void     sim_flash_reset(void);                 /* whole chip = 0xFF          */
uint8_t *sim_flash_raw(void);                   /* direct access (tests only) */
uint32_t sim_sector_addr(uint32_t sector);
uint32_t sim_sector_size(uint32_t sector);
int      sim_sector_of(uint32_t addr);          /* -1 if outside flash        */
int      sim_flash_load(const char *path);      /* 0 ok, -1 missing/bad size  */
int      sim_flash_save(const char *path);
/* Write-through: every erase/word write is also written to this file, so
 * killing the process at any moment leaves the file like a real chip. */
int      sim_flash_attach(const char *path);
void     sim_flash_detach(void);
/* Bypass the "erased words only" and bootloader-protection rules (used to
 * model an attacker or bit-flip corrupting flash). */
void     sim_flash_poke(uint32_t addr, const void *data, uint32_t len);

/* ---- power-cut injection ------------------------------------------------- */
typedef enum { SIM_OP_NONE = 0, SIM_OP_ERASE, SIM_OP_WRITE } sim_op_t;

typedef enum {
    SIM_ERASE_PREFIX = 0,   /* random-length prefix erased, rest = old data   */
    SIM_ERASE_RANDOM        /* every word: old, erased, or random bits        */
} sim_erase_model_t;

typedef struct {
    sim_op_t type;
    uint32_t sector;
    uint32_t addr;          /* word address for writes, sector base for erase */
    uint32_t op_index;      /* 1-based index of the torn operation            */
} sim_cut_info_t;

/* Arm a power cut: operation number 'op_index' (counted from the last
 * sim_ops_reset) is torn, then longjmp(*env, 1). 0 disarms. */
void     sim_cut_arm(uint32_t op_index, jmp_buf *env);
void     sim_cut_disarm(void);
int      sim_cut_happened(void);
const sim_cut_info_t *sim_cut_info(void);
void     sim_set_erase_model(sim_erase_model_t model);

void     sim_ops_reset(void);
uint32_t sim_ops_count(void);

/* Called before every counted flash op (used to classify ops per stage). */
typedef void (*sim_op_hook_t)(sim_op_t type, uint32_t sector, uint32_t addr, void *ctx);
void     sim_set_op_hook(sim_op_hook_t hook, void *ctx);

/* ---- misc ---------------------------------------------------------------- */
void     sim_rng_seed(uint64_t seed);
uint64_t sim_rng_next(void);
uint32_t sim_rng_range(uint32_t lo, uint32_t hi);   /* inclusive */
void     sim_set_reset_reason(uint32_t reason);
uint32_t sim_last_jump(void);
int      sim_wdg_running(void);
void     sim_log_enable(int on);
void     sim_set_reset_env(jmp_buf *env);           /* target of port_reset() */
/* Artificial delays to mimic real flash timing (0 = off). */
void     sim_set_flash_delays(uint32_t erase_us_per_kb, uint32_t write_us_per_word);

#endif
