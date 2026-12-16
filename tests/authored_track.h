#ifndef AUTHORED_TRACK_H
#define AUTHORED_TRACK_H

#include <stdint.h>
#include <string.h>

#define AUTHORED_TRACK_SIZE 4096U
#define AUTHORED_SECTOR_SIZE 2048U
#define AUTHORED_TRACK_MAGIC_SIZE 8U

static const uint8_t authored_track_magic[AUTHORED_TRACK_MAGIC_SIZE] = {
    UINT8_C(0x4f), UINT8_C(0x56), UINT8_C(0x41), UINT8_C(0x44),
    UINT8_C(0x52), UINT8_C(0x49), UINT8_C(0x56), UINT8_C(0x45)
};

static inline void authored_track_build(uint8_t bytes[AUTHORED_TRACK_SIZE])
{
    memset(bytes, 0, AUTHORED_TRACK_SIZE);
    memcpy(bytes, authored_track_magic, AUTHORED_TRACK_MAGIC_SIZE);
    bytes[AUTHORED_SECTOR_SIZE + 73U] = UINT8_C(0x5a);
    bytes[AUTHORED_SECTOR_SIZE + 1025U] = UINT8_C(0xc3);
}

#endif
