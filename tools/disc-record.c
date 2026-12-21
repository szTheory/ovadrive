/* A private-run record of one cue's admission and its first data-track read.
 *
 * The only argument is a cue path supplied at run time. The tool admits the
 * cue through the shared media adapter, reads the boot-magic sector at the
 * track's absolute start and the header sector at the next LBA, and prints
 * exactly one JSON line with six fields: admitted, data_read, magic_match,
 * start_nonzero, count_in_range and a bucketed user-sector count.
 *
 * It never prints the argument, a path, a title, a digest, an exact sector
 * count or a guest value, and it creates no machine, runs no guest code and
 * claims no boot or screen. An admitted cue whose data read fails reports
 * data_read false: data_read requires both the magic sector and the header
 * sector to read successfully, so a one-sector data track never reports it.
 *
 * Exit status: 0 when admitted and read, 1 when admitted but the read failed,
 * 2 when refused. The typed read reasons are used only for the internal
 * decision and never printed. */

#define _POSIX_C_SOURCE 200809L

#include "ovadrive_media.h"
#include "pcfx_disc.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define HEADER_START_OFFSET 32U
#define HEADER_COUNT_OFFSET 36U

/* The authored boot header's 16-byte magic, trailing space included. */
static const uint8_t boot_magic[16] = {
    'P', 'C', '-', 'F', 'X', ':', 'H', 'u', '_', 'C', 'D', '-', 'R', 'O', 'M',
    ' '
};

static uint32_t get_le32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* The one bucketed sector count in the record: no exact count is printed. */
static const char *sector_bucket(uint32_t sectors)
{
    if (sectors == 0U) {
        return "0";
    }
    if (sectors < 100U) {
        return "1-99";
    }
    if (sectors < 1000U) {
        return "100-999";
    }
    if (sectors < 10000U) {
        return "1000-9999";
    }
    return "10000+";
}

static void print_record(bool admitted, bool data_read, bool magic_match,
                         bool start_nonzero, bool count_in_range,
                         const char *bucket)
{
    printf("{\"admitted\":%s,\"data_read\":%s,\"magic_match\":%s,"
           "\"start_nonzero\":%s,\"count_in_range\":%s,"
           "\"sectors_bucket\":\"%s\"}\n",
           admitted ? "true" : "false", data_read ? "true" : "false",
           magic_match ? "true" : "false", start_nonzero ? "true" : "false",
           count_in_range ? "true" : "false", bucket);
}

int main(int argc, char **argv)
{
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    uint8_t magic_sector[PCFX_DISC_USER_SIZE];
    uint8_t header_sector[PCFX_DISC_USER_SIZE];
    bool admitted;
    bool magic_read;
    bool header_read = false;
    bool magic_match = false;
    bool data_read;
    bool start_nonzero = false;
    bool count_in_range = false;
    uint32_t start_field = 0U;
    uint32_t count_field = 0U;
    const char *bucket = "none";
    int status;

    if (argc != 2 || argv[1] == NULL || argv[1][0] == '\0') {
        fprintf(stderr, "usage: %s CUE-PATH\n", argv[0]);
        return 2;
    }

    /* A zeroed adapter must set view.fd = -1 before the first open. */
    memset(&media, 0, sizeof(media));
    media.view.fd = -1;
    admitted = ovadrive_media_open(argv[1], &media, &reason);
    if (!admitted) {
        print_record(false, false, false, false, false, "none");
        ovadrive_media_close(&media);
        return 2;
    }

    start_nonzero = media.view.track_start_lba > 0U;
    bucket = sector_bucket(media.view.track_user_sectors);

    magic_read = pcfx_disc_read_logical_sector_checked(
        &media.view, media.view.track_start_lba, magic_sector, &reason);
    if (magic_read && reason == PCFX_DISC_OK) {
        magic_match = memcmp(magic_sector, boot_magic, sizeof(boot_magic)) == 0;
    } else {
        magic_read = false;
    }

    if (media.view.track_user_sectors >= 2U) {
        uint64_t header_lba = (uint64_t)media.view.track_start_lba + 1U;

        if (header_lba <= (uint64_t)UINT32_MAX) {
            header_read = pcfx_disc_read_logical_sector_checked(
                &media.view, (uint32_t)header_lba, header_sector, &reason);
            if (!header_read || reason != PCFX_DISC_OK) {
                header_read = false;
            }
        }
    }

    if (header_read) {
        start_field = get_le32(header_sector + HEADER_START_OFFSET);
        count_field = get_le32(header_sector + HEADER_COUNT_OFFSET);
    }
    /* The start/count bound is decided in uint64_t, so the subtraction cannot
     * underflow and the sum cannot wrap. */
    if (header_read && count_field > 0U &&
        (uint64_t)start_field <= (uint64_t)media.view.track_user_sectors) {
        uint64_t remaining = (uint64_t)media.view.track_user_sectors -
                             (uint64_t)start_field;

        count_in_range = (uint64_t)count_field <= remaining;
    }

    data_read = magic_read && header_read;

    print_record(true, data_read, magic_match, start_nonzero, count_in_range,
                 bucket);
    ovadrive_media_close(&media);
    status = data_read ? 0 : 1;
    return status;
}
