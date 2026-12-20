#define _POSIX_C_SOURCE 200809L

#include "ovadrive_media.h"

#include <stddef.h>
#include <string.h>
#include <unistd.h>

static bool has_cue_extension(const char *path)
{
    size_t length = strlen(path);
    const char *extension;

    if (length < 4U) {
        return false;
    }
    extension = path + length - 4U;
    return extension[0] == '.' &&
           (extension[1] == 'c' || extension[1] == 'C') &&
           (extension[2] == 'u' || extension[2] == 'U') &&
           (extension[3] == 'e' || extension[3] == 'E');
}

bool ovadrive_media_open(const char *path,
                         struct ovadrive_media *media,
                         enum pcfx_disc_refusal *reason)
{
    enum pcfx_disc_refusal local_reason;

    if (reason == NULL) {
        reason = &local_reason;
    }
    *reason = PCFX_DISC_OK;
    if (media == NULL) {
        *reason = PCFX_DISC_REFUSED_NULL;
        return false;
    }
    media->view.fd = -1;
    media->view.image_size = 0;
    media->view.image_offset = 0;
    media->view.sector_count = 0;
    media->view.index01_file_sector = 0;
    media->view.mode = 0;
    media->view.present = false;
    if (path == NULL) {
        *reason = PCFX_DISC_REFUSED_NULL;
        return false;
    }
    if (!has_cue_extension(path)) {
        *reason = PCFX_DISC_REFUSED_NOT_CUE;
        return false;
    }
    return pcfx_disc_open_cue(path, &media->view, reason);
}

void ovadrive_media_close(struct ovadrive_media *media)
{
    if (media == NULL) {
        return;
    }
    if (media->view.fd >= 0) {
        (void)close(media->view.fd);
    }
    media->view.fd = -1;
    media->view.image_size = 0;
    media->view.image_offset = 0;
    media->view.sector_count = 0;
    media->view.index01_file_sector = 0;
    media->view.mode = 0;
    media->view.present = false;
}
