/* Deterministic generator for the authored mixed-mode disc matrix.
 *
 * The only argument is an output directory. The generator creates one
 * subdirectory per case, each holding a .cue and the raw 2352 images it names.
 * The images carry a valid 12-byte sync pattern, BCD MSF, mode byte, user data
 * and EDC; the EDC polynomial and shift loop are copied from
 * tools/make-ovaboot1.c so the two authored generators cannot drift. The matrix
 * is generated into scratch at gate time and is never committed.
 *
 * Every allocation and offset is bounded; each file is written through a
 * temporary name and renamed after a complete close. Nothing is written
 * outside the argument directory. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define SECTOR_BYTES 2352U
#define USER_BYTES 2048U
#define MODE1_USER_OFFSET 16U
#define MODE2_USER_OFFSET 24U
#define MODE1_EDC_OFFSET 2064U
#define MODE1_EDC_SPAN 2064U
#define MODE2_EDC_START 16U
#define MODE2_EDC_OFFSET 2072U
#define MODE2_EDC_SPAN 2056U
#define PATH_SIZE 4096U
#define NO_SECTOR UINT32_MAX

static const uint8_t boot_magic[16] = {
    'P', 'C', '-', 'F', 'X', ':', 'H', 'u', '_', 'C', 'D', '-', 'R', 'O', 'M',
    ' '
};

/* One image the generator writes. mode 0 is an audio filler: its bytes are
 * never read, so it only has to be a positive 2352 multiple. mode 1 and 2
 * write raw sectors; magic_sector and header_sector are file-sector indexes
 * (NO_SECTOR for none) and must be inside the image. When header_sector is
 * present, header_start and header_count are written to the header's +32 and
 * +36 fields; the standard positive header is start 2 and count 1. */
struct file_spec {
    const char *name;
    uint32_t sectors;
    uint8_t mode;
    uint32_t magic_sector;
    uint32_t header_sector;
    uint32_t header_start;
    uint32_t header_count;
};

/* One matrix case: its directory name, the cue text and the files it names. */
struct case_spec {
    const char *name;
    const char *cue;
    const struct file_spec *files;
    size_t file_count;
};

/* The same polynomial and shift loop as tools/make-ovaboot1.c. */
static uint32_t edc_compute(const uint8_t *bytes, size_t length)
{
    uint32_t edc = 0U;
    size_t index;

    for (index = 0U; index < length; ++index) {
        unsigned bit;
        edc ^= (uint32_t)bytes[index] << 24;
        for (bit = 0U; bit < 8U; ++bit) {
            edc = (edc & UINT32_C(0x80000000)) != 0U
                      ? (edc << 1) ^ UINT32_C(0x8001801b)
                      : edc << 1;
        }
    }
    return edc;
}

static void put_le32(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)(value & UINT32_C(0xff));
    out[1] = (uint8_t)((value >> 8) & UINT32_C(0xff));
    out[2] = (uint8_t)((value >> 16) & UINT32_C(0xff));
    out[3] = (uint8_t)((value >> 24) & UINT32_C(0xff));
}

static uint8_t bcd(uint32_t value)
{
    return (uint8_t)(((value / 10U) << 4) | (value % 10U));
}

/* Build one raw sector. The user fill is deterministic and its last byte is a
 * fixed non-sentinel value, so the witness can prove 2048 bytes were served
 * without depending on the fill formula. */
static bool build_data_sector(uint8_t raw[SECTOR_BYTES],
                              uint32_t file_sector,
                              uint8_t mode,
                              uint32_t magic_sector,
                              uint32_t header_sector,
                              uint32_t header_start,
                              uint32_t header_count)
{
    uint8_t user[USER_BYTES];
    uint64_t aba = (uint64_t)file_sector + 150U;
    uint32_t value;
    uint32_t minute;
    uint32_t second;
    uint32_t frame;
    size_t index;
    size_t user_offset;
    uint32_t edc;

    if (mode != 1U && mode != 2U) {
        return false;
    }
    if (aba > UINT32_MAX) {
        return false;
    }
    value = (uint32_t)aba;
    minute = value / (75U * 60U);
    second = (value - minute * 75U * 60U) / 75U;
    frame = value - minute * 75U * 60U - second * 75U;
    memset(raw, 0, SECTOR_BYTES);
    raw[0] = 0x00U;
    memset(raw + 1U, 0xff, 10U);
    raw[11] = 0x00U;
    raw[12] = bcd(minute);
    raw[13] = bcd(second);
    raw[14] = bcd(frame);
    raw[15] = mode;
    for (index = 0U; index < USER_BYTES; ++index) {
        user[index] = (uint8_t)(((uint64_t)file_sector * 37U +
                                 (uint64_t)index * 7U + 3U) & 0xffU);
    }
    user[USER_BYTES - 1U] = 0x5aU;
    if (magic_sector != NO_SECTOR && file_sector == magic_sector) {
        memcpy(user, boot_magic, sizeof(boot_magic));
    }
    if (header_sector != NO_SECTOR && file_sector == header_sector) {
        put_le32(user + 32U, header_start);
        put_le32(user + 36U, header_count);
    }
    user_offset = mode == 2U ? MODE2_USER_OFFSET : MODE1_USER_OFFSET;
    memcpy(raw + user_offset, user, USER_BYTES);
    if (mode == 2U) {
        /* Mode 2 Form 1: the subheader at 16..23 is zero, so raw[18] bit 5 is
         * clear, and the EDC covers the subheader and user data. */
        edc = edc_compute(raw + MODE2_EDC_START, MODE2_EDC_SPAN);
        put_le32(raw + MODE2_EDC_OFFSET, edc);
    } else {
        edc = edc_compute(raw, MODE1_EDC_SPAN);
        put_le32(raw + MODE1_EDC_OFFSET, edc);
    }
    return true;
}

static bool write_file(const char *directory,
                       const char *name,
                       const uint8_t *bytes,
                       size_t length)
{
    char path[PATH_SIZE];
    char temp[PATH_SIZE];
    FILE *file;
    int printed;

    printed = snprintf(temp, sizeof(temp), "%s/%s.tmp", directory, name);
    if (printed < 0 || (size_t)printed >= sizeof(temp)) {
        return false;
    }
    printed = snprintf(path, sizeof(path), "%s/%s", directory, name);
    if (printed < 0 || (size_t)printed >= sizeof(path)) {
        return false;
    }
    file = fopen(temp, "wb");
    if (file == NULL) {
        return false;
    }
    if (fwrite(bytes, 1U, length, file) != length) {
        (void)fclose(file);
        (void)unlink(temp);
        return false;
    }
    if (fclose(file) != 0) {
        (void)unlink(temp);
        return false;
    }
    if (rename(temp, path) != 0) {
        (void)unlink(temp);
        return false;
    }
    return true;
}

static bool make_dir(const char *path)
{
    if (mkdir(path, 0700) == 0) {
        return true;
    }
    return errno == EEXIST;
}

static bool write_image(const char *directory, const struct file_spec *spec)
{
    size_t bytes;
    uint8_t *image;
    uint32_t sector;
    bool ok;

    if (spec->sectors == 0U) {
        return false;
    }
    if (spec->mode != 0U) {
        if (spec->mode != 1U && spec->mode != 2U) {
            return false;
        }
        if (spec->magic_sector != NO_SECTOR &&
            spec->magic_sector >= spec->sectors) {
            return false;
        }
        if (spec->header_sector != NO_SECTOR &&
            spec->header_sector >= spec->sectors) {
            return false;
        }
    }
    /* On a 64-bit host a uint32_t sector count can never overflow size_t;
     * the bound only matters where size_t is narrower than uint64_t. */
#if SIZE_MAX < UINT64_MAX
    if ((uint64_t)spec->sectors > (uint64_t)SIZE_MAX / SECTOR_BYTES) {
        return false;
    }
#endif
    bytes = (size_t)spec->sectors * SECTOR_BYTES;
    image = (uint8_t *)calloc(bytes, 1U);
    if (image == NULL) {
        return false;
    }
    if (spec->mode == 0U) {
        size_t index;
        for (index = 0U; index < bytes; ++index) {
            image[index] = (uint8_t)(((uint64_t)index * 31U + 7U) & 0xffU);
        }
        ok = true;
    } else {
        ok = true;
        for (sector = 0U; sector < spec->sectors && ok; ++sector) {
            ok = build_data_sector(image + (size_t)sector * SECTOR_BYTES,
                                   sector, spec->mode, spec->magic_sector,
                                   spec->header_sector, spec->header_start,
                                   spec->header_count);
        }
    }
    if (ok) {
        ok = write_file(directory, spec->name, image, bytes);
    }
    free(image);
    return ok;
}

static const struct file_spec audio_first_files[] = {
    { "audio.bin", 200U, 0U, NO_SECTOR, NO_SECTOR, 0U, 0U },
    { "data.bin", 4U, 1U, 0U, 1U, 2U, 1U }
};

static const struct file_spec explicit_pregap_files[] = {
    { "data.bin", 4U, 1U, 0U, 1U, 2U, 1U }
};

static const struct file_spec postgap_files[] = {
    { "audio.bin", 50U, 0U, NO_SECTOR, NO_SECTOR, 0U, 0U },
    { "data.bin", 4U, 1U, 0U, 1U, 2U, 1U }
};

static const struct file_spec shared_file_files[] = {
    { "disc.bin", 54U, 1U, 50U, 51U, 2U, 1U }
};

static const struct file_spec spaced_quoted_files[] = {
    { "data disc.bin", 4U, 1U, 0U, 1U, 2U, 1U }
};

static const struct file_spec catalog_files[] = {
    { "data.bin", 4U, 1U, 0U, 1U, 2U, 1U }
};

static const struct file_spec higher_indexes_files[] = {
    { "data.bin", 4U, 1U, 0U, 1U, 2U, 1U }
};

static const struct file_spec second_data_files[] = {
    { "first.bin", 4U, 1U, 0U, 1U, 2U, 1U },
    { "second.bin", 4U, 2U, NO_SECTOR, NO_SECTOR, 0U, 0U }
};

static const struct file_spec mode1_files[] = {
    { "data.bin", 4U, 1U, 0U, 1U, 2U, 1U }
};

static const struct file_spec mode2_files[] = {
    { "data.bin", 4U, 2U, 0U, 1U, 2U, 1U }
};

/* A cue with one FILE per track and more than eight FILE entries. The old
 * eight-file bound refused this valid multi-FILE cue as malformed; the parser
 * now bounds FILEs by the track bound. Nine ten-sector audio tracks place the
 * data track at LBA 90. */
static const struct file_spec many_files_files[] = {
    { "a1.bin", 10U, 0U, NO_SECTOR, NO_SECTOR, 0U, 0U },
    { "a2.bin", 10U, 0U, NO_SECTOR, NO_SECTOR, 0U, 0U },
    { "a3.bin", 10U, 0U, NO_SECTOR, NO_SECTOR, 0U, 0U },
    { "a4.bin", 10U, 0U, NO_SECTOR, NO_SECTOR, 0U, 0U },
    { "a5.bin", 10U, 0U, NO_SECTOR, NO_SECTOR, 0U, 0U },
    { "a6.bin", 10U, 0U, NO_SECTOR, NO_SECTOR, 0U, 0U },
    { "a7.bin", 10U, 0U, NO_SECTOR, NO_SECTOR, 0U, 0U },
    { "a8.bin", 10U, 0U, NO_SECTOR, NO_SECTOR, 0U, 0U },
    { "a9.bin", 10U, 0U, NO_SECTOR, NO_SECTOR, 0U, 0U },
    { "data.bin", 4U, 1U, 0U, 1U, 2U, 1U }
};

/* Negative controls. Each pins its INDEX 01 and magic file sector so the
 * witness's pinned LBA maps to a valid in-bounds sector without the magic. */
static const struct file_spec shift_files[] = {
    { "audio.bin", 50U, 0U, NO_SECTOR, NO_SECTOR, 0U, 0U },
    { "data.bin", 4U, 1U, 1U, NO_SECTOR, 0U, 0U }
};

static const struct file_spec audio_omitted_files[] = {
    { "data.bin", 128U, 1U, 50U, NO_SECTOR, 0U, 0U }
};

static const struct file_spec audio_doubled_files[] = {
    { "audio.bin", 100U, 0U, NO_SECTOR, NO_SECTOR, 0U, 0U },
    { "data.bin", 160U, 1U, 50U, NO_SECTOR, 0U, 0U }
};

static const struct file_spec magic_at_zero_files[] = {
    { "data.bin", 4U, 1U, 0U, NO_SECTOR, 0U, 0U }
};

/* Record fixtures. record-one-sector has a single user sector and no header
 * sector, so an admitted track can match the magic and still fail the read.
 * record-count-out-of-range has a header whose count exceeds the track's
 * remaining user sectors. record-audio-only has no data track. */
static const struct file_spec record_one_sector_files[] = {
    { "data.bin", 1U, 1U, 0U, NO_SECTOR, 0U, 0U }
};

static const struct file_spec record_count_out_of_range_files[] = {
    { "data.bin", 4U, 1U, 0U, 1U, 2U, 4U }
};

static const struct file_spec record_audio_only_files[] = {
    { "audio.bin", 50U, 0U, NO_SECTOR, NO_SECTOR, 0U, 0U }
};

#define CASE(name_, cue_, files_) \
    { name_, cue_, files_, sizeof(files_) / sizeof(files_[0]) }

static const struct case_spec cases[] = {
    CASE("audio-first-infile-pregap",
         "FILE audio.bin BINARY\n"
         "TRACK 01 AUDIO\n"
         "INDEX 00 00:00:00\n"
         "INDEX 01 00:02:00\n"
         "FILE data.bin BINARY\n"
         "TRACK 02 MODE1/2352\n"
         "INDEX 01 00:00:00\n",
         audio_first_files),
    CASE("explicit-pregap",
         "FILE data.bin BINARY\n"
         "TRACK 01 MODE1/2352\n"
         "PREGAP 00:02:00\n"
         "INDEX 01 00:00:00\n",
         explicit_pregap_files),
    CASE("postgap",
         "FILE audio.bin BINARY\n"
         "TRACK 01 AUDIO\n"
         "INDEX 01 00:00:00\n"
         "POSTGAP 00:02:00\n"
         "FILE data.bin BINARY\n"
         "TRACK 02 MODE1/2352\n"
         "INDEX 01 00:00:00\n",
         postgap_files),
    CASE("shared-file",
         "FILE disc.bin BINARY\n"
         "TRACK 01 AUDIO\n"
         "INDEX 01 00:00:00\n"
         "TRACK 02 MODE1/2352\n"
         "INDEX 01 00:00:50\n",
         shared_file_files),
    CASE("spaced-quoted-file",
         "FILE \"data disc.bin\" BINARY\n"
         "TRACK 01 MODE1/2352\n"
         "INDEX 01 00:00:00\n",
         spaced_quoted_files),
    CASE("catalog-before-file",
         "CATALOG 0000000000000\n"
         "FILE data.bin BINARY\n"
         "TRACK 01 MODE1/2352\n"
         "INDEX 01 00:00:00\n",
         catalog_files),
    CASE("higher-indexes",
         "FILE data.bin BINARY\n"
         "TRACK 01 MODE1/2352\n"
         "INDEX 01 00:00:00\n"
         "INDEX 02 00:00:01\n"
         "INDEX 03 00:00:02\n",
         higher_indexes_files),
    CASE("second-data-track",
         "FILE first.bin BINARY\n"
         "TRACK 01 MODE1/2352\n"
         "INDEX 01 00:00:00\n"
         "FILE second.bin BINARY\n"
         "TRACK 02 MODE2/2352\n"
         "INDEX 01 00:00:00\n",
         second_data_files),
    CASE("mode1",
         "FILE data.bin BINARY\n"
         "TRACK 01 MODE1/2352\n"
         "INDEX 01 00:00:00\n",
         mode1_files),
    CASE("mode2-form1",
         "FILE data.bin BINARY\n"
         "TRACK 01 MODE2/2352\n"
         "INDEX 01 00:00:00\n",
         mode2_files),
    CASE("many-files",
         "FILE a1.bin BINARY\n"
         "TRACK 01 AUDIO\n"
         "INDEX 01 00:00:00\n"
         "FILE a2.bin BINARY\n"
         "TRACK 02 AUDIO\n"
         "INDEX 01 00:00:00\n"
         "FILE a3.bin BINARY\n"
         "TRACK 03 AUDIO\n"
         "INDEX 01 00:00:00\n"
         "FILE a4.bin BINARY\n"
         "TRACK 04 AUDIO\n"
         "INDEX 01 00:00:00\n"
         "FILE a5.bin BINARY\n"
         "TRACK 05 AUDIO\n"
         "INDEX 01 00:00:00\n"
         "FILE a6.bin BINARY\n"
         "TRACK 06 AUDIO\n"
         "INDEX 01 00:00:00\n"
         "FILE a7.bin BINARY\n"
         "TRACK 07 AUDIO\n"
         "INDEX 01 00:00:00\n"
         "FILE a8.bin BINARY\n"
         "TRACK 08 AUDIO\n"
         "INDEX 01 00:00:00\n"
         "FILE a9.bin BINARY\n"
         "TRACK 09 AUDIO\n"
         "INDEX 01 00:00:00\n"
         "FILE data.bin BINARY\n"
         "TRACK 10 MODE1/2352\n"
         "INDEX 01 00:00:00\n",
         many_files_files),
    CASE("shift",
         "FILE audio.bin BINARY\n"
         "TRACK 01 AUDIO\n"
         "INDEX 01 00:00:00\n"
         "FILE data.bin BINARY\n"
         "TRACK 02 MODE1/2352\n"
         "INDEX 01 00:00:00\n",
         shift_files),
    CASE("audio-omitted",
         "FILE data.bin BINARY\n"
         "TRACK 01 MODE1/2352\n"
         "INDEX 01 00:00:50\n",
         audio_omitted_files),
    CASE("audio-doubled",
         "FILE audio.bin BINARY\n"
         "TRACK 01 AUDIO\n"
         "INDEX 01 00:00:00\n"
         "FILE data.bin BINARY\n"
         "TRACK 02 MODE1/2352\n"
         "INDEX 01 00:00:50\n",
         audio_doubled_files),
    CASE("magic-at-zero",
         "FILE data.bin BINARY\n"
         "TRACK 01 MODE1/2352\n"
         "INDEX 01 00:00:01\n",
         magic_at_zero_files),
    CASE("record-one-sector",
         "FILE data.bin BINARY\n"
         "TRACK 01 MODE1/2352\n"
         "INDEX 01 00:00:00\n",
         record_one_sector_files),
    CASE("record-count-out-of-range",
         "FILE data.bin BINARY\n"
         "TRACK 01 MODE1/2352\n"
         "INDEX 01 00:00:00\n",
         record_count_out_of_range_files),
    CASE("record-audio-only",
         "FILE audio.bin BINARY\n"
         "TRACK 01 AUDIO\n"
         "INDEX 01 00:00:00\n",
         record_audio_only_files)
};

int main(int argc, char **argv)
{
    size_t case_index;

    if (argc != 2 || argv[1] == NULL || argv[1][0] == '\0') {
        fprintf(stderr, "usage: %s OUTPUT-DIRECTORY\n", argv[0]);
        return 2;
    }
    if (!make_dir(argv[1])) {
        fprintf(stderr, "make-disc-matrix-error=directory\n");
        return 1;
    }
    for (case_index = 0U; case_index < sizeof(cases) / sizeof(cases[0]);
         ++case_index) {
        const struct case_spec *matrix_case = &cases[case_index];
        char directory[PATH_SIZE];
        size_t file_index;
        int printed = snprintf(directory, sizeof(directory), "%s/%s", argv[1],
                               matrix_case->name);

        if (printed < 0 || (size_t)printed >= sizeof(directory) ||
            !make_dir(directory)) {
            fprintf(stderr, "make-disc-matrix-error=directory\n");
            return 1;
        }
        for (file_index = 0U; file_index < matrix_case->file_count;
             ++file_index) {
            if (!write_image(directory, &matrix_case->files[file_index])) {
                fprintf(stderr, "make-disc-matrix-error=write\n");
                return 1;
            }
        }
        if (!write_file(directory, "disc.cue",
                        (const uint8_t *)matrix_case->cue,
                        strlen(matrix_case->cue))) {
            fprintf(stderr, "make-disc-matrix-error=write\n");
            return 1;
        }
    }
    return 0;
}
