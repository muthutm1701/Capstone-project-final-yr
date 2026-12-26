/*
 * sim_tool.c - small command-line helper around the core:
 *
 *   sim_tool verify <image.img> <public.key>     C/Monocypher verification
 *   sim_tool make   <out.img> <version> <A|B> [body_bytes] [good|buggy]
 *                                                image signed with the TEST key
 *   sim_tool testkey <out_public.key>            write the TEST public key
 *   sim_tool info   <flash.bin>                  dump metadata + slots
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "image.h"
#include "meta.h"
#include "verify.h"
#include "port_sim.h"
#include "simlib.h"

static uint8_t *read_file(const char *path, uint32_t *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long n;
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc((size_t)n + 1);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(buf);
        return NULL;
    }
    fclose(f);
    *len = (uint32_t)n;
    return buf;
}

static int write_file(const char *path, const void *data, uint32_t len)
{
    FILE *f = fopen(path, "wb");
    int ok = f && fwrite(data, 1, len, f) == len;
    if (f)
        fclose(f);
    return ok ? 0 : -1;
}

static int cmd_verify(const char *img_path, const char *pub_path)
{
    uint32_t len, klen;
    uint8_t *img = read_file(img_path, &len);
    uint8_t *pub = read_file(pub_path, &klen);
    verify_info_t vi;
    uint8_t slot = SLOT_A;
    int err;

    if (!img || !pub || klen != 32 || len < sizeof(image_header_t) || len > SB_SLOT_SIZE) {
        fprintf(stderr, "cannot read image or 32-byte public key\n");
        return 2;
    }
    /* put the image in the slot its header claims; anything else -> slot A
     * so the bootloader's own load_addr check reports it */
    if (get_le32(&img[12]) == SB_SLOT_B_BASE + IMAGE_HEADER_AREA)
        slot = SLOT_B;
    sim_flash_reset();
    sim_provision(slot, img, len);
    err = verify_image(slot, pub, &vi);
    if (err == SB_OK)
        printf("PASS slot=%c v=%" PRIu32 " sig_us=%" PRIu32 " hash_us=%" PRIu32 "\n",
               slot_name(slot), vi.fw_version, vi.sig_us, vi.hash_us);
    else
        printf("FAIL %s\n", sb_err_str(err));
    free(img);
    free(pub);
    return err == SB_OK ? 0 : 1;
}

static int cmd_make(int argc, char **argv)
{
    sim_key_t k;
    uint32_t version, body = 16u * 1024u, behaviour = SIM_APP_GOOD, len;
    uint8_t slot, *img;
    int rc;

    if (argc < 3)
        return 2;
    version = (uint32_t)strtoul(argv[1], NULL, 0);
    slot = (argv[2][0] == 'B' || argv[2][0] == 'b') ? SLOT_B : SLOT_A;
    if (argc > 3)
        body = (uint32_t)strtoul(argv[3], NULL, 0);
    if (argc > 4 && strcmp(argv[4], "buggy") == 0)
        behaviour = SIM_APP_BUGGY;
    if (body < IMAGE_MIN_BODY || body > IMAGE_MAX_BODY)
        return 2;
    sim_key_from_seed(&k, 0x42);
    img = sim_new_image(&len, body, version, slot, behaviour, &k);
    rc = write_file(argv[0], img, len);
    free(img);
    return rc == 0 ? 0 : 1;
}

static int cmd_info(const char *path)
{
    boot_meta_t m;
    if (sim_flash_load(path) != 0) {
        fprintf(stderr, "cannot load %s\n", path);
        return 2;
    }
    for (uint8_t c = 0; c < 2; c++) {
        int ok = meta_read_copy(c, &m) == SB_OK;
        printf("meta %c: %s", c ? 'B' : 'A', ok ? "valid" : "invalid");
        if (ok)
            printf(" seq=%" PRIu32 " active=%c pending=%c trials=%u flags=0x%02x active_v=%" PRIu32
                   " min_v=%" PRIu32, m.seq, slot_name(m.active_slot), slot_name(m.pending_slot),
                   (unsigned)m.trial_count, (unsigned)m.flags, m.active_version, m.min_version);
        printf("\n");
    }
    for (uint8_t s = SLOT_A; s <= SLOT_B; s++) {
        const image_header_t *h = image_header(s);
        int err = image_check_header(h, s);
        printf("slot %c: ", slot_name(s));
        if (err == SB_OK)
            printf("v=%" PRIu32 " body=%" PRIu32 " B\n", h->fw_version, h->body_size);
        else
            printf("%s\n", sb_err_str(err));
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 4 && strcmp(argv[1], "verify") == 0)
        return cmd_verify(argv[2], argv[3]);
    if (argc >= 5 && strcmp(argv[1], "make") == 0)
        return cmd_make(argc - 2, argv + 2);
    if (argc >= 3 && strcmp(argv[1], "testkey") == 0) {
        sim_key_t k;
        sim_key_from_seed(&k, 0x42);
        return write_file(argv[2], k.pk, 32) == 0 ? 0 : 1;
    }
    if (argc >= 3 && strcmp(argv[1], "info") == 0)
        return cmd_info(argv[2]);
    fprintf(stderr,
            "usage: sim_tool verify <image> <public.key>\n"
            "       sim_tool make <out.img> <version> <A|B> [body_bytes] [good|buggy]\n"
            "       sim_tool testkey <out_public.key>\n"
            "       sim_tool info <flash.bin>\n");
    return 2;
}
