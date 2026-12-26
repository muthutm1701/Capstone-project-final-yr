#ifndef CRC32_H
#define CRC32_H

#include <stdint.h>

/* Standard CRC-32 (IEEE 802.3, reflected, poly 0xEDB88320, init/xorout 0xFFFFFFFF).
 * Check value: crc32_compute("123456789", 9) == 0xCBF43926. */
uint32_t crc32_compute(const void *data, uint32_t len);

#endif
