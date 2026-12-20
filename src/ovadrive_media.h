#ifndef OVADRIVE_MEDIA_H
#define OVADRIVE_MEDIA_H

#include "pcfx_disc.h"

/* The host-owned adapter around one disc. It owns the descriptor; the machine
 * borrows the view. A .cue is the only admitted path today; a bare .bin is
 * refused so the image always resolves from a cue's own directory. */
struct ovadrive_media {
    struct pcfx_disc_view view;
};

bool ovadrive_media_open(const char *path,
                         struct ovadrive_media *media,
                         enum pcfx_disc_refusal *reason);
void ovadrive_media_close(struct ovadrive_media *media);

#endif
