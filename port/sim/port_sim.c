/*
 * port_sim.c - PC implementation of port.h.
 *
 * Flash is a 512 KB array with the STM32F446 sector table. It is deliberately
 * STRICTER than the real chip: writes must be word-aligned and may only go to
 * erased (0xFFFFFFFF) words. Any core bug that relies on overwriting data
 * fails here first.
 *
 * Power-cut model: every sector erase and every word write is one "op".
 * When the armed op is reached it is left half-done (torn), then we longjmp
 * back to the harness. RAM state is lost (the core keeps none), the flash
 * array survives - exactly like a real power loss.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "port_sim.h"
#include "sb_config.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

static uint8_t g_flash[SB_FLASH_SIZE];

static const struct { uint32_t addr, size; } k_sectors[SB_FLASH_SECTORS] = {
    { 0x08000000u, 16u * 1024u }, { 0x08004000u, 16u * 1024u },
    { 0x08008000u, 16u * 1024u }, { 0x0800C000u, 16u * 1024u },
    { 0x08010000u, 64u * 1024u }, { 0x08020000u, 128u * 1024u },
    { 0x08040000u, 128u * 1024u }, { 0x08060000u, 128u * 1024u },
};

/* power-cut state */
static uint32_t          g_ops;
static uint32_t          g_cut_at;
static jmp_buf          *g_cut_env;
static int               g_cut_happened;
static sim_cut_info_t    g_cut_info;
static sim_erase_model_t g_erase_model = SIM_ERASE_PREFIX;
static sim_op_hook_t     g_hook;
static void             *g_hook_ctx;

/* misc state */
static uint64_t g_rng = 0x9E3779B97F4A7C15ull;
static uint32_t g_reset_reason = PORT_RESET_POWER_ON;
static uint32_t g_last_jump;
static int      g_wdg;
static int      g_log_on;
static jmp_buf *g_reset_env;
static FILE    *g_attached;
static uint32_t g_erase_us_per_kb, g_write_us_per_word;

/* ------------------------------------------------------------------------ */

static uint32_t off_of(uint32_t addr) { return addr - SB_FLASH_BASE; }

static int in_flash(uint32_t addr, uint32_t len)
{
    return addr >= SB_FLASH_BASE && len <= SB_FLASH_SIZE &&
           off_of(addr) <= SB_FLASH_SIZE - len;
}

static void persist(uint32_t addr, uint32_t len)
{
    if (!g_attached)
        return;
    fseek(g_attached, (long)off_of(addr), SEEK_SET);
    fwrite(&g_flash[off_of(addr)], 1, len, g_attached);
    fflush(g_attached);
}

static void sleep_us(uint32_t us)
{
    if (us == 0)
        return;
#ifdef _WIN32
    if (us >= 2000) {
        Sleep(us / 1000u);
    } else {
        uint32_t t0 = port_time_us();
        while (port_time_us() - t0 < us) { }
    }
#else
    struct timespec ts = { (time_t)(us / 1000000u), (long)(us % 1000000u) * 1000L };
    nanosleep(&ts, NULL);
#endif
}

/* Count one op; if it is the armed one, return 1 (caller tears it). */
static int next_op_is_cut(sim_op_t type, uint32_t sector, uint32_t addr)
{
    g_ops++;
    if (g_hook)
        g_hook(type, sector, addr, g_hook_ctx);
    if (g_cut_at != 0 && g_ops == g_cut_at) {
        g_cut_info.type = type;
        g_cut_info.sector = sector;
        g_cut_info.addr = addr;
        g_cut_info.op_index = g_ops;
        return 1;
    }
    return 0;
}

static void power_lost(void)
{
    jmp_buf *env = g_cut_env;
    g_cut_happened = 1;
    g_cut_at = 0;
    g_cut_env = NULL;
    g_wdg = 0;
    longjmp(*env, 1);
}

/* ---- port.h -------------------------------------------------------------- */

int port_flash_erase_sector(uint32_t sector_id)
{
    uint32_t base, size, off;

    if (sector_id >= SB_FLASH_SECTORS || sector_id <= SB_BOOT_LAST_SECTOR)
        return -1;   /* bootloader sectors are never erased by our code */
    base = k_sectors[sector_id].addr;
    size = k_sectors[sector_id].size;
    off = off_of(base);

    if (next_op_is_cut(SIM_OP_ERASE, sector_id, base)) {
        if (g_erase_model == SIM_ERASE_PREFIX) {
            uint32_t words = sim_rng_range(0, size / 4u - 1u);
            memset(&g_flash[off], 0xFF, words * 4u);
        } else {
            /* erasing drives bits 0 -> 1; an interrupted erase leaves each
             * 0 bit randomly flipped or not */
            for (uint32_t i = 0; i < size; i += 4) {
                uint32_t w;
                memcpy(&w, &g_flash[off + i], 4);
                w |= (uint32_t)sim_rng_next();
                memcpy(&g_flash[off + i], &w, 4);
            }
        }
        persist(base, size);
        power_lost();
    }
    sleep_us(g_erase_us_per_kb * (size / 1024u));
    memset(&g_flash[off], 0xFF, size);
    persist(base, size);
    return 0;
}

int port_flash_write(uint32_t addr, const void *data, uint32_t len)
{
    const uint8_t *src = (const uint8_t *)data;

    if ((addr & 3u) || (len & 3u) || !in_flash(addr, len))
        return -1;
    if (addr < SB_BOOT_BASE + SB_BOOT_SIZE)
        return -1;   /* bootloader region is read-only for our code */
    for (uint32_t i = 0; i < len; i += 4) {
        uint32_t old;
        memcpy(&old, &g_flash[off_of(addr + i)], 4);
        if (old != 0xFFFFFFFFu)
            return -1;   /* flash must be erased before it is programmed */
    }

    for (uint32_t i = 0; i < len; i += 4) {
        uint32_t a = addr + i, val;
        memcpy(&val, src + i, 4);
        if (next_op_is_cut(SIM_OP_WRITE, (uint32_t)sim_sector_of(a), a)) {
            /* programming drives bits 1 -> 0; a torn word got only a random
             * subset of the 1->0 changes it needed */
            uint32_t old = 0xFFFFFFFFu;
            uint32_t to_clear = old & ~val;
            uint32_t torn = old & ~(to_clear & (uint32_t)sim_rng_next());
            memcpy(&g_flash[off_of(a)], &torn, 4);
            persist(a, 4);
            power_lost();
        }
        sleep_us(g_write_us_per_word);
        memcpy(&g_flash[off_of(a)], &val, 4);
        persist(a, 4);
    }
    return 0;
}

const uint8_t *port_flash_ptr(uint32_t addr)
{
    if (!in_flash(addr, 1)) {
        fprintf(stderr, "port_flash_ptr: address 0x%08lx outside flash\n", (unsigned long)addr);
        abort();
    }
    return &g_flash[off_of(addr)];
}

void port_wdg_start(void) { g_wdg = 1; }
void port_wdg_feed(void) { }

uint32_t port_time_us(void)
{
#ifdef _WIN32
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    if (freq.QuadPart == 0)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (uint32_t)((now.QuadPart * 1000000ull) / (uint64_t)freq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull);
#endif
}

void port_log(const char *fmt, ...)
{
    va_list ap;
    if (!g_log_on)
        return;
    va_start(ap, fmt);
    vfprintf(g_log_on == 2 ? stderr : stdout, fmt, ap);
    va_end(ap);
}

void port_reset(void)
{
    g_wdg = 0;
    if (g_reset_env)
        longjmp(*g_reset_env, 2);
    fprintf(stderr, "port_reset: no reset handler\n");
    abort();
}

void port_jump(uint32_t vtor_addr) { g_last_jump = vtor_addr; }

uint32_t port_reset_reason(void) { return g_reset_reason; }

/* ---- sim extras ---------------------------------------------------------- */

void sim_flash_reset(void)
{
    memset(g_flash, 0xFF, sizeof g_flash);
    persist(SB_FLASH_BASE, SB_FLASH_SIZE);
}

uint8_t *sim_flash_raw(void) { return g_flash; }

uint32_t sim_sector_addr(uint32_t s) { return s < SB_FLASH_SECTORS ? k_sectors[s].addr : 0; }
uint32_t sim_sector_size(uint32_t s) { return s < SB_FLASH_SECTORS ? k_sectors[s].size : 0; }

int sim_sector_of(uint32_t addr)
{
    for (int s = SB_FLASH_SECTORS - 1; s >= 0; s--)
        if (addr >= k_sectors[s].addr)
            return addr < k_sectors[s].addr + k_sectors[s].size ? s : -1;
    return -1;
}

int sim_flash_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    size_t n;
    if (!f)
        return -1;
    n = fread(g_flash, 1, sizeof g_flash, f);
    fclose(f);
    return n == sizeof g_flash ? 0 : -1;
}

int sim_flash_save(const char *path)
{
    FILE *f = fopen(path, "wb");
    size_t n;
    if (!f)
        return -1;
    n = fwrite(g_flash, 1, sizeof g_flash, f);
    fclose(f);
    return n == sizeof g_flash ? 0 : -1;
}

int sim_flash_attach(const char *path)
{
    sim_flash_detach();
    if (sim_flash_load(path) != 0) {
        memset(g_flash, 0xFF, sizeof g_flash);
        if (sim_flash_save(path) != 0)
            return -1;
    }
    g_attached = fopen(path, "r+b");
    return g_attached ? 0 : -1;
}

void sim_flash_detach(void)
{
    if (g_attached)
        fclose(g_attached);
    g_attached = NULL;
}

void sim_flash_poke(uint32_t addr, const void *data, uint32_t len)
{
    if (!in_flash(addr, len))
        abort();
    memcpy(&g_flash[off_of(addr)], data, len);
    persist(addr, len);
}

void sim_cut_arm(uint32_t op_index, jmp_buf *env)
{
    g_cut_at = op_index;
    g_cut_env = env;
    g_cut_happened = 0;
    memset(&g_cut_info, 0, sizeof g_cut_info);
}

void sim_cut_disarm(void) { g_cut_at = 0; g_cut_env = NULL; }
int sim_cut_happened(void) { return g_cut_happened; }
const sim_cut_info_t *sim_cut_info(void) { return &g_cut_info; }
void sim_set_erase_model(sim_erase_model_t m) { g_erase_model = m; }
void sim_ops_reset(void) { g_ops = 0; }
uint32_t sim_ops_count(void) { return g_ops; }
void sim_set_op_hook(sim_op_hook_t hook, void *ctx) { g_hook = hook; g_hook_ctx = ctx; }

/* splitmix64: small, fast, good enough for test randomness, reproducible. */
void sim_rng_seed(uint64_t seed) { g_rng = seed; }

uint64_t sim_rng_next(void)
{
    uint64_t z = (g_rng += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

uint32_t sim_rng_range(uint32_t lo, uint32_t hi)
{
    uint64_t span = (uint64_t)hi - lo + 1u;
    return lo + (uint32_t)(sim_rng_next() % span);
}

void sim_set_reset_reason(uint32_t r) { g_reset_reason = r; }
uint32_t sim_last_jump(void) { return g_last_jump; }
int sim_wdg_running(void) { return g_wdg; }
void sim_log_enable(int on) { g_log_on = on; }
void sim_set_reset_env(jmp_buf *env) { g_reset_env = env; }

void sim_set_flash_delays(uint32_t erase_us_per_kb, uint32_t write_us_per_word)
{
    g_erase_us_per_kb = erase_us_per_kb;
    g_write_us_per_word = write_us_per_word;
}
