#define _POSIX_C_SOURCE 200809L

#include "ovadrive_media.h"

#include "ovadrive_portability.h"
#include "pcfx_machine.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The OVABOOT1 container: an 8-byte magic, a 32-bit LE loader size and a
 * 32-bit LE image size, then the loader ROM and the raw 2352 image. */
#define OVB_MAGIC "OVABOOT1"
#define OVB_HEADER_SIZE 16U

static void media_clear(struct ovadrive_media *media)
{
    media->view.fd = -1;
    media->view.image_size = 0;
    media->view.image_offset = 0;
    media->view.sector_count = 0;
    media->view.index01_file_sector = 0;
    media->view.track_start_lba = 0;
    media->view.track_user_sectors = 0;
    media->view.mode = 0;
    media->view.present = false;
    media->loader = NULL;
    media->loader_size = 0;
}

static uint32_t get_le32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static bool read_exact(int fd, uint8_t *buffer, size_t size, uint64_t offset)
{
    size_t got = 0;

    while (got < size) {
        ssize_t count = ovadrive_pread(fd, buffer + got, size - got,
                              (off_t)(offset + (uint64_t)got));
        if (count <= 0) {
            return false;
        }
        got += (size_t)count;
    }
    return true;
}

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
    media_clear(media);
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

bool ovadrive_media_open_ovb(const char *path,
                             struct ovadrive_media *media,
                             enum pcfx_disc_refusal *reason)
{
    enum pcfx_disc_refusal local_reason;
    struct stat info;
    uint8_t header[OVB_HEADER_SIZE];
    uint32_t loader_size;
    uint32_t image_size;
    uint64_t expected;
    int fd;

    if (reason == NULL) {
        reason = &local_reason;
    }
    *reason = PCFX_DISC_OK;
    if (media == NULL) {
        *reason = PCFX_DISC_REFUSED_NULL;
        return false;
    }
    media_clear(media);
    if (path == NULL) {
        *reason = PCFX_DISC_REFUSED_NULL;
        return false;
    }
    fd = open(path, OVADRIVE_OPEN_READ);
    if (fd < 0) {
        *reason = errno == ENOENT ? PCFX_DISC_REFUSED_MISSING
                                  : PCFX_DISC_REFUSED_UNREADABLE;
        return false;
    }
    if (fstat(fd, &info) != 0) {
        (void)close(fd);
        *reason = PCFX_DISC_REFUSED_UNREADABLE;
        return false;
    }
    if (!S_ISREG(info.st_mode)) {
        (void)close(fd);
        *reason = PCFX_DISC_REFUSED_NOT_REGULAR;
        return false;
    }
    if (info.st_size <= 0) {
        (void)close(fd);
        *reason = PCFX_DISC_REFUSED_EMPTY;
        return false;
    }
    if (!read_exact(fd, header, sizeof(header), 0U)) {
        (void)close(fd);
        *reason = PCFX_DISC_REFUSED_UNREADABLE;
        return false;
    }
    if (memcmp(header, OVB_MAGIC, 8U) != 0) {
        (void)close(fd);
        *reason = PCFX_DISC_REFUSED_MALFORMED;
        return false;
    }
    loader_size = get_le32(header + 8U);
    image_size = get_le32(header + 12U);
    /* The machine resets only from exactly one MiB of loader ROM, and the
     * image must hold whole 2352-byte sectors. */
    if (loader_size != PCFX_ROM_SIZE || image_size == 0U ||
        image_size % PCFX_DISC_SECTOR_SIZE != 0U) {
        (void)close(fd);
        *reason = PCFX_DISC_REFUSED_MALFORMED;
        return false;
    }
    expected = (uint64_t)OVB_HEADER_SIZE + (uint64_t)loader_size +
               (uint64_t)image_size;
    if ((uint64_t)info.st_size != expected) {
        (void)close(fd);
        *reason = PCFX_DISC_REFUSED_MALFORMED;
        return false;
    }
    media->loader = (uint8_t *)malloc(loader_size);
    if (media->loader == NULL) {
        (void)close(fd);
        *reason = PCFX_DISC_REFUSED_UNREADABLE;
        return false;
    }
    if (!read_exact(fd, media->loader, loader_size, OVB_HEADER_SIZE)) {
        free(media->loader);
        media_clear(media);
        (void)close(fd);
        *reason = PCFX_DISC_REFUSED_UNREADABLE;
        return false;
    }
    media->loader_size = loader_size;
    media->view.fd = fd;
    media->view.image_size = image_size;
    media->view.image_offset = (uint64_t)OVB_HEADER_SIZE + loader_size;
    media->view.sector_count = image_size / PCFX_DISC_SECTOR_SIZE;
    media->view.index01_file_sector = 0;
    media->view.track_start_lba = 0;
    media->view.track_user_sectors = media->view.sector_count;
    media->view.mode = 1;
    media->view.present = true;
    *reason = PCFX_DISC_OK;
    return true;
}

/* Releases the descriptor an open produced. The adapter must have started with
 * view.fd == -1 (see ovadrive_media.h); a zeroed struct without that
 * assignment would make fd 0 look open and close stdin. */
void ovadrive_media_close(struct ovadrive_media *media)
{
    if (media == NULL) {
        return;
    }
    if (media->view.fd >= 0) {
        (void)close(media->view.fd);
    }
    free(media->loader);
    media_clear(media);
}
