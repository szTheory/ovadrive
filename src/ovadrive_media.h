#ifndef OVADRIVE_MEDIA_H
#define OVADRIVE_MEDIA_H

#include "pcfx_disc.h"

#include <stddef.h>

/* The host-owned adapter around one disc. It owns the descriptor; the machine
 * borrows the view. A .cue is admitted through ovadrive_media_open; the
 * authored OVABOOT1 container is admitted through ovadrive_media_open_ovb,
 * which also owns the loader ROM bytes the machine borrows. A bare .bin is
 * refused so the image always resolves from a cue's own directory.
 *
 * Precondition: a caller must start from a cleared adapter with
 * view.fd == -1 (a zeroed struct must set view.fd = -1) before the first open.
 * ovadrive_media_close then closes only the descriptor an open produced; on a
 * zeroed struct without that assignment it would close descriptor 0. */
struct ovadrive_media {
    struct pcfx_disc_view view;
    /* Owned by the adapter for the container path, NULL for a cue. The machine
     * borrows these bytes, so they outlive it. */
    uint8_t *loader;
    size_t loader_size;
};

bool ovadrive_media_open(const char *path,
                         struct ovadrive_media *media,
                         enum pcfx_disc_refusal *reason);
/* Opens the authored OVABOOT1 container: an 8-byte magic, a 32-bit LE loader
 * size and a 32-bit LE image size, then the 1 MiB loader ROM and the raw 2352
 * image. Every length is checked before a byte is trusted. */
bool ovadrive_media_open_ovb(const char *path,
                             struct ovadrive_media *media,
                             enum pcfx_disc_refusal *reason);
void ovadrive_media_close(struct ovadrive_media *media);

#endif
