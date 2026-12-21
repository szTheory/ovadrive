#ifndef PCFX_DISC_H
#define PCFX_DISC_H

#include <stdbool.h>
#include <stdint.h>

/* One raw-2352 sector and the 2048 user bytes it carries. */
#define PCFX_DISC_SECTOR_SIZE 2352U
#define PCFX_DISC_USER_SIZE 2048U

/* A borrowed disc geometry and the host-owned descriptor it reads through. The
 * machine never opens a file; all zero, with fd -1, is "no disc". image_offset
 * is the byte offset of logical file sector 0 in the image (zero for a cue).
 * index01_file_sector is the selected data track's INDEX 01 MSF converted to a
 * file sector, so a 00:02:00 index already holds the 150-sector pregap.
 * track_start_lba is the selected data track's absolute start LBA and
 * track_user_sectors its user-sector count, so a read maps
 * file_sector = index01_file_sector + (lba - track_start_lba). */
struct pcfx_disc_view {
    int fd;
    uint64_t image_size;
    uint64_t image_offset;
    uint32_t sector_count;
    uint32_t index01_file_sector;
    uint32_t track_start_lba;
    uint32_t track_user_sectors;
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
    PCFX_DISC_REFUSED_UNKNOWN_DIRECTIVE,
    PCFX_DISC_REFUSED_READ_BELOW_TRACK,
    PCFX_DISC_REFUSED_READ_PAST_TRACK,
    PCFX_DISC_REFUSED_SYNC_MISMATCH,
    PCFX_DISC_REFUSED_NULL
};

/* The stable token for a refusal, never a path or a byte. */
const char *pcfx_disc_refusal_token(enum pcfx_disc_refusal reason);

/* Admit a .cue that names BINARY images in the cue's own directory, selects the
 * first MODE1/2352 or MODE2/2352 track by number, and records that track's
 * absolute start and user-sector count in the view. On success every field of
 * view is initialized and view->fd is an open descriptor the caller must close.
 * On failure view is left with fd -1 and present false. */
bool pcfx_disc_open_cue(const char *cue_path,
                        struct pcfx_disc_view *view,
                        enum pcfx_disc_refusal *reason);

/* Map an absolute LBA to its 2048 user bytes. A read below track_start_lba or
 * at/past track_start_lba + track_user_sectors is refused without touching out.
 * Applies the cue's INDEX 01 file offset once, checks the 12-byte raw sync
 * pattern, checks the raw mode byte at offset 15 against the view mode, refuses
 * a Mode 2 Form 2 sector at raw offset 18 bit 5, and copies from raw offset 16
 * (mode 1) or 24 (mode 2). Returns false without touching out for a null view,
 * a missing disc, or an LBA outside the selected data track. */
bool pcfx_disc_read_logical_sector(const struct pcfx_disc_view *view,
                                   uint32_t lba,
                                   uint8_t out[PCFX_DISC_USER_SIZE]);

/* The same read with a typed refusal. Sets reason to PCFX_DISC_OK on success,
 * or to the first refusal: disc-null for a null view or out, missing for an
 * absent disc, disc-read-below-track below the absolute start,
 * disc-read-past-track at or past the user-sector count (or a file sector past
 * the image), disc-bin-unreadable for a failed pread, disc-sync-mismatch for a
 * raw sync-pattern mismatch, disc-mode-mismatch for a raw mode byte mismatch,
 * and disc-form2 for a Mode 2 Form 2 sector. On failure out is not touched.
 * reason may be NULL. */
bool pcfx_disc_read_logical_sector_checked(const struct pcfx_disc_view *view,
                                           uint32_t lba,
                                           uint8_t out[PCFX_DISC_USER_SIZE],
                                           enum pcfx_disc_refusal *reason);

#endif
