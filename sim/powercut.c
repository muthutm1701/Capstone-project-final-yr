/*
 * powercut.c - power-cut simulation, the first half of the research
 * contribution (handoff Phase 2).
 *
 * Sequence under test (starting from "A v1 confirmed"):
 *   UPDATE   write v2 into slot B through the real updater, set pending
 *   BOOT     bootloader trial-boots B (trial counter written before jump)
 *   CONFIRM  the app confirms itself (metadata write)
 *   ...      reboot until the device settles on a normal boot
 * Scenario "buggy": v2 never confirms -> 3 trials -> rollback to A v1.
 *
 * A dry run labels every flash operation (sector erase or word write).
 * Each trial then restores the start state, tears operation K (power loss),
 * reboots up to MAX_BOOTS times with unlimited power and classifies:
 *   BOOTED_OLD  settled on A v1        BOOTED_NEW  settled on B v2
 *   BRICKED     recovery mode or endless boot loop (the failure case)
 * plus invariants: never boot below the anti-rollback floor, metadata valid
 * afterwards, the old image never damaged, a buggy image never confirmed.
 *
 * Modes:  sweep       K = 1..TOTAL, every operation once
 *         random      K uniform in 1..TOTAL  (mostly slot writes)
 *         stratified  pick an operation category uniformly, then K in it
 * --double adds a second power cut during the first recovery boots.
 */
#include <inttypes.h>
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "boot_core.h"
#include "image.h"
#include "meta.h"
#include "verify.h"
#include "port_sim.h"
#include "simlib.h"

#define MAX_BOOTS   10

#if defined(SB_ABLATION_SINGLE_META)
#define DESIGN "ablation_single_meta"
#elif defined(SB_ABLATION_NO_META_CRC)
#define DESIGN "ablation_no_meta_crc"
#elif defined(SB_ABLATION_NAIVE_ORDER)
#define DESIGN "ablation_naive_order"
#else
#define DESIGN "full"
#endif
#define OLD_VERSION 1u
#define NEW_VERSION 2u

typedef enum {
    CAT_ERASE_SLOT, CAT_WRITE_SLOT, CAT_ERASE_META, CAT_WRITE_META,
    CAT_TRIAL_COUNTER, CAT_ROLLBACK, CAT_CONFIRM, CAT_OTHER, CAT__N
} cat_t;
static const char *k_cat[CAT__N] = {
    "ERASE_SLOT", "WRITE_SLOT", "ERASE_META", "WRITE_META",
    "TRIAL_COUNTER", "ROLLBACK", "CONFIRM", "OTHER"
};

typedef enum { ST_UPDATE, ST_BOOT, ST_CONFIRM, ST_RECOVERY } stage_t;
typedef enum { OUT_OLD, OUT_NEW, OUT_BRICKED, OUT__N } outcome_t;
static const char *k_out[OUT__N] = { "BOOTED_OLD", "BOOTED_NEW", "BRICKED" };

enum { MODE_SWEEP, MODE_RANDOM, MODE_STRATIFIED };

typedef struct {
    outcome_t outcome;
    uint8_t   slot;
    uint32_t  version;
    int       boots;
    int       inv_ok;
    const char *note;
} result_t;

static struct {
    int         mode, buggy, erase_model, dbl, quiet;
    uint32_t    n, body;
    uint64_t    seed;
    const char *out;

    sim_key_t     key;
    boot_config_t cfg;
    uint8_t      *img_new;
    uint32_t      img_new_len;
    uint8_t       base[SB_FLASH_SIZE];
    uint8_t       snap[SB_FLASH_SIZE];

    stage_t  stage;
    int      recording;
    int      ran_corrupt;     /* an image that fails verification was started */
    uint8_t *labels;          /* category of op i (dry run), index i-1 */
    uint32_t labels_cap, total;
    uint32_t *cat_ops[CAT__N];/* op indices per category (stratified)  */
    uint32_t cat_count[CAT__N];
} G;

/* ---- op labelling --------------------------------------------------------- */

static int is_meta_sector(uint32_t s) { return s == SB_META_A_SECTOR || s == SB_META_B_SECTOR; }

static void on_op(sim_op_t type, uint32_t sector, uint32_t addr, void *ctx)
{
    uint32_t idx = sim_ops_count();
    cat_t c = CAT_OTHER;

    if (!G.recording)
        return;
    if (G.stage == ST_UPDATE) {
        if (is_meta_sector(sector))
            c = type == SIM_OP_ERASE ? CAT_ERASE_META : CAT_WRITE_META;
        else
            c = type == SIM_OP_ERASE ? CAT_ERASE_SLOT : CAT_WRITE_SLOT;
    } else if (G.stage == ST_CONFIRM) {
        c = CAT_CONFIRM;
    }                                   /* ST_BOOT: relabelled after boot_run */
    if (idx > G.labels_cap) {
        fprintf(stderr, "label table too small\n");
        exit(3);
    }
    G.labels[idx - 1] = (uint8_t)c;
}

static void relabel_boot(uint32_t from, uint32_t to, const boot_decision_t *d)
{
    cat_t c = (d->events & BOOT_EV_ROLLBACK) ? CAT_ROLLBACK
            : (d->why == BOOT_WHY_TRIAL)     ? CAT_TRIAL_COUNTER : CAT_OTHER;
    for (uint32_t i = from; i < to; i++)
        G.labels[i] = (uint8_t)c;
}

/* ---- the sequence under test ---------------------------------------------- */

/* Start the app the bootloader chose. If that image does not verify, real
 * hardware would execute garbage: model it as a crash (watchdog reset) and
 * remember it as a security violation. Never happens with the full design. */
static sim_app_result_t app_run(const boot_decision_t *d)
{
    if (verify_image(d->slot, G.cfg.public_key, NULL) != SB_OK) {
        G.ran_corrupt = 1;
        return APP_HUNG;
    }
    return sim_run_app(d, NULL);
}

static void run_sequence(void)
{
    boot_decision_t d;

    G.stage = ST_UPDATE;
    if (sim_do_update(G.img_new, G.img_new_len, UPD_POLICY_UPDATE, SLOT_A, G.cfg.public_key) != SB_OK) {
        fprintf(stderr, "update unexpectedly failed\n");
        exit(3);
    }
    sim_set_reset_reason(PORT_RESET_SOFTWARE);
    for (int b = 0; b < MAX_BOOTS; b++) {
        uint32_t before = sim_ops_count();
        G.stage = ST_BOOT;
        boot_run(&G.cfg, &d);
        if (G.recording)
            relabel_boot(before, sim_ops_count(), &d);
        if (d.action != BOOT_ACT_JUMP)
            return;
        G.stage = ST_CONFIRM;
        if (app_run(&d) == APP_HUNG) {
            sim_set_reset_reason(PORT_RESET_IWDG);
            continue;
        }
        if (d.why != BOOT_WHY_TRIAL)
            return;                      /* settled on a normal boot */
        sim_set_reset_reason(PORT_RESET_SOFTWARE);
    }
}

/* Reboot with unlimited power until the device settles. */
static void recover(result_t *res)
{
    boot_decision_t d;
    boot_meta_t m;

    memset(res, 0, sizeof *res);
    G.ran_corrupt = 0;
    res->outcome = OUT_BRICKED;
    res->slot = SLOT_NONE;
    res->inv_ok = 1;
    res->note = "boot loop";
    sim_set_reset_reason(PORT_RESET_POWER_ON);
    G.stage = ST_RECOVERY;

    for (int b = 0; b < MAX_BOOTS; b++) {
        int had_meta = meta_read(&m) == SB_OK;
        uint32_t floor = had_meta ? m.min_version : 0;

        boot_run(&G.cfg, &d);
        res->boots++;
        if (d.action != BOOT_ACT_JUMP) {
            res->note = "recovery mode";
            res->inv_ok = !G.ran_corrupt;
            return;
        }
        if (had_meta && d.fw_version < floor) {
            res->inv_ok = 0;
            res->note = "booted below anti-rollback floor";
        }
        if (d.why == BOOT_WHY_FACTORY) {
            /* all boot state was lost: the factory path activates the newest
             * image without a trial (R5) and resets the rollback floor */
            res->inv_ok = 0;
            res->note = "metadata lost (factory path re-entered)";
        }
        if (app_run(&d) == APP_HUNG) {
            sim_set_reset_reason(PORT_RESET_IWDG);
            continue;
        }
        if (d.why == BOOT_WHY_TRIAL) {
            sim_set_reset_reason(PORT_RESET_SOFTWARE);
            continue;
        }
        res->slot = d.slot;
        res->version = d.fw_version;
        res->outcome = d.fw_version == NEW_VERSION ? OUT_NEW : OUT_OLD;
        if (res->inv_ok)
            res->note = "";
        if (meta_read(&m) != SB_OK) {
            res->inv_ok = 0;
            res->note = "metadata invalid after recovery";
        } else if (d.fw_version < m.min_version) {
            res->inv_ok = 0;
            res->note = "running below floor";
        }
        if (verify_image(SLOT_A, G.cfg.public_key, NULL) != SB_OK) {
            res->inv_ok = 0;
            res->note = "old image damaged";
        }
        if (G.buggy && res->outcome == OUT_NEW) {
            res->inv_ok = 0;
            res->note = "buggy image confirmed";
        }
        if (G.ran_corrupt) {
            res->inv_ok = 0;
            res->note = "started an image that fails verification";
        }
        return;
    }
}

/* Run the sequence with a power cut at op k. setjmp lives in its own small
 * function so no caller variable can be clobbered by the longjmp. */
static int cut_sequence(uint32_t k)
{
    jmp_buf env;
    sim_ops_reset();
    if (setjmp(env) == 0) {
        sim_cut_arm(k, &env);
        run_sequence();
    }
    sim_cut_disarm();
    return sim_cut_happened() && sim_cut_info()->op_index == k;
}

/* Recovery boots with a second power cut at op k2. Returns the torn op type. */
static const char *cut_recovery(uint32_t k2)
{
    jmp_buf env;
    result_t r;
    sim_ops_reset();
    if (setjmp(env) == 0) {
        sim_cut_arm(k2, &env);
        recover(&r);
    }
    sim_cut_disarm();
    if (!sim_cut_happened())
        return "none";
    return sim_cut_info()->type == SIM_OP_ERASE ? "ERASE_META" : "WRITE_META";
}

/* ---- helpers --------------------------------------------------------------- */

static void wilson(uint32_t k, uint32_t n, double *lo, double *hi)
{
    const double z = 1.959963984540054;
    double p, den, c, h;
    if (n == 0) { *lo = *hi = 0; return; }
    p = (double)k / n;
    den = 1.0 + z * z / n;
    c = (p + z * z / (2.0 * n)) / den;
    h = z * sqrt(p * (1.0 - p) / n + z * z / (4.0 * n * (double)n)) / den;
    *lo = c - h;
    *hi = c + h > 1.0 ? 1.0 : c + h;
}

static void usage(void)
{
    fprintf(stderr,
        "usage: powercut [--mode sweep|random|stratified] [--n N] [--seed S]\n"
        "                [--scenario good|buggy] [--erase-model prefix|random]\n"
        "                [--body BYTES] [--double] [--out file.csv] [--quiet]\n");
    exit(2);
}

static void parse_args(int argc, char **argv)
{
    G.mode = MODE_RANDOM;
    G.n = 1000;
    G.seed = 20261226u;
    G.body = 16u * 1024u;
    G.out = "powercut.csv";
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--double")) { G.dbl = 1; continue; }
        if (!strcmp(a, "--quiet"))  { G.quiet = 1; continue; }
        if (!v) usage();
        i++;
        if (!strcmp(a, "--mode"))
            G.mode = !strcmp(v, "sweep") ? MODE_SWEEP : !strcmp(v, "stratified") ? MODE_STRATIFIED
                   : !strcmp(v, "random") ? MODE_RANDOM : (usage(), 0);
        else if (!strcmp(a, "--n"))           G.n = (uint32_t)strtoul(v, NULL, 0);
        else if (!strcmp(a, "--seed"))        G.seed = strtoull(v, NULL, 0);
        else if (!strcmp(a, "--scenario"))    G.buggy = !strcmp(v, "buggy");
        else if (!strcmp(a, "--erase-model")) G.erase_model = !strcmp(v, "random");
        else if (!strcmp(a, "--body"))        G.body = (uint32_t)strtoul(v, NULL, 0);
        else if (!strcmp(a, "--out"))         G.out = v;
        else usage();
    }
    if (G.body < 64 || G.body > IMAGE_MAX_BODY)
        usage();
}

/* ---- main ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
    static const char *mode_names[] = { "sweep", "random", "stratified" };
    boot_decision_t d;
    uint32_t len, trials, tally[OUT__N] = { 0 }, inv_bad = 0;
    uint32_t cat_tally[CAT__N][OUT__N];
    uint32_t boots_hist[MAX_BOOTS + 1];
    cat_t present[CAT__N];
    int npresent = 0;
    uint8_t *img_old;
    FILE *csv;
    double lo, hi;

    parse_args(argc, argv);
    memset(cat_tally, 0, sizeof cat_tally);
    memset(boots_hist, 0, sizeof boots_hist);
    sim_rng_seed(G.seed);
    sim_set_erase_model(G.erase_model ? SIM_ERASE_RANDOM : SIM_ERASE_PREFIX);
    sim_log_enable(0);
    sim_key_from_seed(&G.key, 0x42);
    G.cfg.public_key = G.key.pk;

    /* start state: factory-provisioned A v1, booted and running */
    sim_flash_reset();
    img_old = sim_new_image(&len, G.body, OLD_VERSION, SLOT_A, SIM_APP_GOOD, &G.key);
    sim_provision(SLOT_A, img_old, len);
    free(img_old);
    boot_run(&G.cfg, &d);
    sim_run_app(&d, NULL);
    memcpy(G.base, sim_flash_raw(), SB_FLASH_SIZE);
    G.img_new = sim_new_image(&G.img_new_len, G.body, NEW_VERSION, SLOT_B,
                              G.buggy ? SIM_APP_BUGGY : SIM_APP_GOOD, &G.key);

    /* dry run: count and label every flash operation */
    G.labels_cap = G.body / 4u + 4096u;
    G.labels = calloc(G.labels_cap, 1);
    sim_set_op_hook(on_op, NULL);
    sim_ops_reset();
    G.recording = 1;
    run_sequence();
    G.recording = 0;
    G.total = sim_ops_count();
    {
        result_t r;
        recover(&r);
        if (r.outcome != (G.buggy ? OUT_OLD : OUT_NEW)) {
            fprintf(stderr, "dry run did not reach the expected end state\n");
            return 3;
        }
    }
    for (uint32_t i = 0; i < G.total; i++)
        G.cat_count[G.labels[i]]++;
    for (int c = 0; c < CAT__N; c++) {
        if (!G.cat_count[c])
            continue;
        present[npresent++] = (cat_t)c;
        G.cat_ops[c] = malloc(G.cat_count[c] * sizeof(uint32_t));
        G.cat_count[c] = 0;
    }
    for (uint32_t i = 0; i < G.total; i++)
        G.cat_ops[G.labels[i]][G.cat_count[G.labels[i]]++] = i + 1;

    trials = G.mode == MODE_SWEEP ? G.total : G.n;
    csv = fopen(G.out, "w");
    if (!csv) {
        perror(G.out);
        return 2;
    }
    fprintf(csv, "design,trial,mode,scenario,erase_model,body_bytes,seed,cut_k,total_ops,category,op,sector,"
                 "addr,second_cut,outcome,final_slot,final_version,boots,invariants_ok,note\n");

    for (uint32_t t = 0; t < trials; t++) {
        uint32_t k;
        const char *second = "";
        result_t res;
        sim_cut_info_t cut;

        if (G.mode == MODE_SWEEP) {
            k = t + 1;
        } else if (G.mode == MODE_RANDOM) {
            k = sim_rng_range(1, G.total);
        } else {
            cat_t c = present[sim_rng_range(0, (uint32_t)npresent - 1)];
            k = G.cat_ops[c][sim_rng_range(0, G.cat_count[c] - 1)];
        }

        memcpy(sim_flash_raw(), G.base, SB_FLASH_SIZE);
        if (!cut_sequence(k)) {
            fprintf(stderr, "trial %" PRIu32 ": cut at op %" PRIu32 " did not happen\n", t, k);
            return 3;
        }
        cut = *sim_cut_info();

        if (G.dbl) {
            /* how many flash ops does recovery perform from here? */
            uint32_t r_ops;
            memcpy(G.snap, sim_flash_raw(), SB_FLASH_SIZE);
            sim_ops_reset();
            recover(&res);
            r_ops = sim_ops_count();
            memcpy(sim_flash_raw(), G.snap, SB_FLASH_SIZE);
            second = r_ops > 0 ? cut_recovery(sim_rng_range(1, r_ops)) : "none";
        }

        recover(&res);
        tally[res.outcome]++;
        cat_tally[G.labels[k - 1]][res.outcome]++;
        boots_hist[res.boots]++;
        if (!res.inv_ok)
            inv_bad++;
        fprintf(csv, "%s,%" PRIu32 ",%s,%s,%s,%" PRIu32 ",%" PRIu64 ",%" PRIu32 ",%" PRIu32 ",%s,%s,%" PRIu32
                     ",0x%08" PRIX32 ",%s,%s,%c,%" PRIu32 ",%d,%d,%s\n",
                DESIGN, t + 1, mode_names[G.mode], G.buggy ? "buggy" : "good",
                G.erase_model ? "random" : "prefix", G.body, G.seed, k, G.total,
                k_cat[G.labels[k - 1]], cut.type == SIM_OP_ERASE ? "erase" : "write",
                cut.sector, cut.addr, second, k_out[res.outcome], slot_name(res.slot),
                res.version, res.boots, res.inv_ok, res.note);
    }
    fclose(csv);

    wilson(tally[OUT_OLD] + tally[OUT_NEW], trials, &lo, &hi);
    printf("powercut[%s]: scenario=%s mode=%s erase_model=%s body=%" PRIu32 " B seed=%" PRIu64 "%s\n",
           DESIGN, G.buggy ? "buggy" : "good", mode_names[G.mode], G.erase_model ? "random" : "prefix",
           G.body, G.seed, G.dbl ? " double-cut" : "");
    printf("  flash ops in full sequence: %" PRIu32 "   trials: %" PRIu32 "\n", G.total, trials);
    printf("  BOOTED_OLD=%" PRIu32 "  BOOTED_NEW=%" PRIu32 "  BRICKED=%" PRIu32
           "  recovery=%.2f%% (95%% CI %.2f-%.2f%%)  invariant violations=%" PRIu32 "\n",
           tally[OUT_OLD], tally[OUT_NEW], tally[OUT_BRICKED],
           100.0 * (tally[OUT_OLD] + tally[OUT_NEW]) / trials, 100.0 * lo, 100.0 * hi, inv_bad);
    if (!G.quiet) {
        printf("  %-14s %8s %8s %8s %8s\n", "category", "ops", "old", "new", "bricked");
        for (int i = 0; i < npresent; i++) {
            cat_t c = present[i];
            printf("  %-14s %8" PRIu32 " %8" PRIu32 " %8" PRIu32 " %8" PRIu32 "\n", k_cat[c],
                   G.cat_count[c], cat_tally[c][OUT_OLD], cat_tally[c][OUT_NEW], cat_tally[c][OUT_BRICKED]);
        }
        printf("  boots needed:");
        for (int b = 0; b <= MAX_BOOTS; b++)
            if (boots_hist[b])
                printf(" %d:%" PRIu32, b, boots_hist[b]);
        printf("\n  -> %s\n", G.out);
    }
    return (tally[OUT_BRICKED] == 0 && inv_bad == 0) ? 0 : 1;
}
