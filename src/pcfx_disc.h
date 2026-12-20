#ifndef PCFX_DISC_H
#define PCFX_DISC_H

#include <stdbool.h>
#include <stdint.h>

/* One raw-2352 sector and the 2048 user bytes it carries. */
#define PCFX_DISC_SECTOR_SIZE 2352U
#define PCFX_DISC_USER_SIZE 2048U

/* A borrowed disc geometry and the host-owned descriptor it reads through. The
 * machine never opens a file; all zero, with fd -1, is "no disc". image_offset
 * is the byte offset of logical file sector 0 in the image (zero for a plain
 * single-track cue). index01_file_sector is the cue's INDEX 01 MSF converted to
 * a file sector, so a 00:02:00 index already holds the 150-sector pregap. */
struct pcfx_disc_view {
    int fd;
    uint64_t image_size;
    uint64_t image_offset;
    uint32_t sector_count;
    uint32_t index01_file_sector;
    uint8_t mode;
    bool present;
};

/* One enumerator per typed, path-free refusal. PCFX_DISC_OK is admission. */
enum pcfx_disc_refusal {
    PCFX_DISC_OK = 0,
    PCFX_DISC_REFUSED_MISSING,
    PCFX_DISC_REFUSED_UNREADABLE,
    PCFX_DISC_REFUSED_NOT_REGULAR,
    PCFX_DISC_REFUSED_OVERSIZED,
    PCFX_DISC_REFUSED_EMPTY,
    PCFX_DISC_REFUSED_MALFORMED,
    PCFX_DISC_REFUSED_LINE,
    PCFX_DISC_REFUSED_TOKEN,
    PCFX_DISC_REFUSED_MODE,
    PCFX_DISC_REFUSED_MODE_2048,
    PCFX_DISC_REFUSED_MODE_2336,
    PCFX_DISC_REFUSED_MODE_2324,
    PCFX_DISC_REFUSED_MODE_AUDIO,
    PCFX_DISC_REFUSED_MULTITRACK,
    PCFX_DISC_REFUSED_NO_INDEX,
    PCFX_DISC_REFUSED_FORM2,
    PCFX_DISC_REFUSED_MODE_MISMATCH,
    PCFX_DISC_REFUSED_PATH,
    PCFX_DISC_REFUSED_SYMLINK,
    PCFX_DISC_REFUSED_BIN_MISSING,
    PCFX_DISC_REFUSED_BIN_UNREADABLE,
    PCFX_DISC_REFUSED_BIN_NOT_REGULAR,
    PCFX_DISC_REFUSED_NOT_2352,
    PCFX_DISC_REFUSED_NOT_CUE,
    PCFX_DISC_REFUSED_NULL
};

/* The stable token for a refusal, never a path or a byte. */
const char *pcfx_disc_refusal_token(enum pcfx_disc_refusal reason);

/* Admit a .cue that names one MODE1/2352 or MODE2/2352 BINARY image in the cue's
 * own directory. On success every field of view is initialized and view->fd is
 * an open descriptor the caller must close. On failure view is left with fd -1
 * and present false. */
bool pcfx_disc_open_cue(const char *cue_path,
                        struct pcfx_disc_view *view,
                        enum pcfx_disc_refusal *reason);

/* Map a 0-based logical LBA to its 2048 user bytes. Applies the cue's INDEX 01
 * file offset once, checks the raw mode byte at offset 15 against the view
 * mode, refuses a Mode 2 Form 2 sector at raw offset 18 bit 5, and copies from
 * raw offset 16 (mode 1) or 24 (mode 2). Returns false without touching out for
 * a null view, a missing disc, or an LBA outside the image. */
bool pcfx_disc_read_logical_sector(const struct pcfx_disc_view *view,
                                   uint32_t lba,
                                   uint8_t out[PCFX_DISC_USER_SIZE]);

#endif
