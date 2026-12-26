#include "crc32.h"

/* Bit-by-bit version: no lookup table, so no RAM/flash cost. It only ever
 * runs over the 36-byte metadata record, so speed does not matter. */
uint32_t crc32_compute(const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;

    while (len--) {
        crc ^= *p++;
        for (int bit = 0; bit < 8; bit++) {
            /* if the low bit is 1, shift and XOR the polynomial; else just shift */
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}
