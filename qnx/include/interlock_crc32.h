#ifndef INTERLOCK_CRC32_H
#define INTERLOCK_CRC32_H

#include <stddef.h>
#include <stdint.h>

/* Standard CRC-32 (IEEE 802.3, reflected 0xEDB88320). Matches Python zlib.crc32. */
uint32_t interlock_crc32(const void *data, size_t len);

#endif
