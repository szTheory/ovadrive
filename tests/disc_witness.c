#define _POSIX_C_SOURCE 200809L

#include "ovadrive_media.h"
#include "pcfx_disc.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Path buffers hold a 4096-byte base directory plus a suffix, so the
 * derived buffers are larger than the base to keep GCC -Wformat-truncation
 * quiet without a truncating cast. */
#define DISC_PATH_SIZE 8192U

/* Build "<dir>/<name>" without a truncating snprintf: GCC's
 * -Wformat-truncation cannot prove two equal-sized buffers fit. */
static void join_path(char *out, size_t out_size, const char *dir,
                      const char *name)
{
    size_t d = strlen(dir);
    size_t n = strlen(name);
    if (d + 1U + n + 1U > out_size) {
        out[0] = '\0';
        return;
    }
    memcpy(out, dir, d);
    out[d] = '/';
    memcpy(out + d + 1U, name, n + 1U);
}

static unsigned test_number;
static unsigned failures;
static bool quiet;

static const char boot_magic[] = "PC-FX:Hu_CD-ROM ";

enum image_kind {
    IMAGE_NORMAL = 0,
    IMAGE_SHIFT,
    IMAGE_FORM2,
    IMAGE_MUTATE,
    IMAGE_SYNC_FIRST,
    IMAGE_SYNC_LATE
};

static void report_test(const char *name, bool passed, const char *detail)
{
    ++test_number;
    if (!quiet || !passed) {
        printf("%s %u - %s\n", passed ? "ok" : "not ok", test_number, name);
        if (!passed && detail != NULL) {
            printf("# %s\n", detail);
        }
    }
    if (!passed) {
        ++failures;
    }
}

static bool make_scratch(char path[DISC_PATH_SIZE])
{
    const char *tmp = getenv("TMPDIR");
    unsigned attempt;

    if (tmp == NULL || *tmp == '\0') {
        tmp = "/tmp";
    }
    for (attempt = 0U; attempt < 100U; ++attempt) {
        char suffix[64];
        int printed = snprintf(suffix, sizeof(suffix),
                               "ovadrive-disc-%ld-%u",
                               (long)getpid(), attempt);
        if (printed <= 0 || (size_t)printed >= sizeof(suffix)) {
            return false;
        }
        join_path(path, DISC_PATH_SIZE, tmp, suffix);
        if (path[0] == '\0') {
            return false;
        }
        if (printed <= 0 || (size_t)printed >= DISC_PATH_SIZE) {
            return false;
        }
        if (mkdir(path, 0700) == 0) {
            return true;
        }
    }
    return false;
}

static bool begin_case(const char *root, const char *name, char dir[DISC_PATH_SIZE])
{
    join_path(dir, DISC_PATH_SIZE, root, name);
    return dir[0] != '\0' && mkdir(dir, 0700) == 0;
}

static void case_paths(const char *dir, char cue[DISC_PATH_SIZE], char bin[DISC_PATH_SIZE])
{
    join_path(cue, DISC_PATH_SIZE, dir, "disc.cue");
    join_path(bin, DISC_PATH_SIZE, dir, "disc.bin");
}

static bool write_bytes(const char *path, const void *bytes, size_t size)
{
    FILE *file = fopen(path, "wb");
    bool ok;

    if (file == NULL) {
        return false;
    }
    ok = fwrite(bytes, 1U, size, file) == size;
    if (fclose(file) != 0) {
        ok = false;
    }
    return ok;
}

static bool write_text(const char *path, const char *text)
{
    return write_bytes(path, text, strlen(text));
}

static bool create_empty(const char *path)
{
    return write_bytes(path, "", 0U);
}

static bool create_sparse(const char *path, size_t size)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    bool ok;

    if (fd < 0) {
        return false;
    }
    ok = ftruncate(fd, (off_t)size) == 0;
    if (close(fd) != 0) {
        ok = false;
    }
    return ok;
}

static void bcd(uint8_t *out, unsigned value)
{
    *out = (uint8_t)(((value / 10U) << 4) | (value % 10U));
}

static void fill_user(uint8_t user[PCFX_DISC_USER_SIZE], uint32_t logical_lba)
{
    memset(user, 0, PCFX_DISC_USER_SIZE);
    if (logical_lba == 0U) {
        memcpy(user, boot_magic, sizeof(boot_magic) - 1U);
    }
    user[100] = (uint8_t)(0x10U + logical_lba);
}

static void build_sector(uint8_t raw[PCFX_DISC_SECTOR_SIZE],
                         uint32_t lba,
                         uint8_t mode,
                         const uint8_t user[PCFX_DISC_USER_SIZE])
{
    unsigned aba = lba + 150U;
    size_t user_offset = mode == 2U ? 24U : 16U;

    memset(raw, 0, PCFX_DISC_SECTOR_SIZE);
    raw[0] = 0x00U;
    memset(raw + 1, 0xFF, 10U);
    raw[11] = 0x00U;
    bcd(&raw[12], (aba / (60U * 75U)) % 100U);
    bcd(&raw[13], (aba / 75U) % 60U);
    bcd(&raw[14], aba % 75U);
    raw[15] = mode;
    memcpy(raw + user_offset, user, PCFX_DISC_USER_SIZE);
}

static bool write_image(const char *path,
                        uint32_t sectors,
                        uint32_t index01,
                        uint8_t mode,
                        enum image_kind kind)
{
    size_t size = (size_t)sectors * PCFX_DISC_SECTOR_SIZE;
    uint8_t *image = malloc(size);
    uint32_t index;
    bool ok;

    if (image == NULL) {
        return false;
    }
    for (index = 0; index < sectors; ++index) {
        uint8_t user[PCFX_DISC_USER_SIZE];
        size_t base = (size_t)index * PCFX_DISC_SECTOR_SIZE;

        if (index >= index01) {
            uint32_t logical = index - index01;
            fill_user(user, kind == IMAGE_SHIFT ? logical + 1U : logical);
        } else {
            memset(user, 0xAA, sizeof(user));
        }
        build_sector(image + base, index, mode, user);
        if (kind == IMAGE_FORM2) {
            image[base + 18U] |= 0x20U;
        }
    }
    if (kind == IMAGE_MUTATE) {
        image[16U] ^= 0x01U; /* the first boot-header byte */
    }
    if (kind == IMAGE_SYNC_FIRST) {
        image[1U] = 0x00U; /* the first sector's second sync byte */
    } else if (kind == IMAGE_SYNC_LATE && sectors > 2U) {
        image[(size_t)2U * PCFX_DISC_SECTOR_SIZE + 1U] = 0x00U;
    }
    ok = write_bytes(path, image, size);
    free(image);
    return ok;
}

static bool write_cue_file(const char *path,
                           const char *file_token,
                           const char *track_mode,
                           const char *index)
{
    char text[1024];
    int printed = snprintf(text, sizeof(text),
                           "FILE %s BINARY\nTRACK 01 %s\nINDEX 01 %s\n",
                           file_token, track_mode, index);
    return printed > 0 && (size_t)printed < sizeof(text) &&
           write_text(path, text);
}

static bool expect_refusal(const char *cue_path,
                           enum pcfx_disc_refusal expected)
{
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool opened;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    opened = ovadrive_media_open(cue_path, &media, &reason);
    if (opened) {
        ovadrive_media_close(&media);
    }
    return !opened && reason == expected;
}

/* A checked read whose typed reason must equal expected: PCFX_DISC_OK for a
 * served sector, a refusal token for a byte-free refusal. */
static bool read_expect(const struct pcfx_disc_view *view,
                        uint32_t lba,
                        uint8_t out[PCFX_DISC_USER_SIZE],
                        enum pcfx_disc_refusal expected)
{
    enum pcfx_disc_refusal reason = PCFX_DISC_REFUSED_NULL;
    bool read = pcfx_disc_read_logical_sector_checked(view, lba, out, &reason);

    return reason == expected && read == (expected == PCFX_DISC_OK);
}

static void remove_tree(const char *path)
{
    DIR *directory = opendir(path);
    struct dirent *entry;

    if (directory == NULL) {
        return;
    }
    while ((entry = readdir(directory)) != NULL) {
        char child[DISC_PATH_SIZE];
        struct stat info;

        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        join_path(child, sizeof(child), path, entry->d_name);
        if (child[0] == '\0') {
            continue;
        }
        if (lstat(child, &info) == 0 && S_ISDIR(info.st_mode)) {
            remove_tree(child);
        } else {
            (void)unlink(child);
        }
    }
    (void)closedir(directory);
    (void)rmdir(path);
}

static void test_mode1_end_to_end(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out0[PCFX_DISC_USER_SIZE];
    uint8_t out1[PCFX_DISC_USER_SIZE];
    uint8_t out2[PCFX_DISC_USER_SIZE];
    uint8_t extra[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    passed = begin_case(root, "mode1", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 3U, 0U, 1U, IMAGE_NORMAL) &&
             write_cue_file(cue, "disc.bin", "MODE1/2352", "00:00:00") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.present && media.view.fd >= 0 &&
             media.view.sector_count == 3U && media.view.mode == 1U &&
             media.view.index01_file_sector == 0U &&
             pcfx_disc_read_logical_sector(&media.view, 0U, out0) &&
             pcfx_disc_read_logical_sector(&media.view, 1U, out1) &&
             pcfx_disc_read_logical_sector(&media.view, 2U, out2) &&
             memcmp(out0, boot_magic, sizeof(boot_magic) - 1U) == 0 &&
             out0[100] == 0x10U && out1[100] == 0x11U && out2[100] == 0x12U &&
             out0[100] != out1[100] && out1[100] != out2[100] &&
             !pcfx_disc_read_logical_sector(&media.view, 3U, extra);
    ovadrive_media_close(&media);
    report_test("MODE1/2352 admits and LBA 0/1/2 read distinct user data",
                passed, passed ? NULL : "cue admission or sector read failed");
}

static void test_quoted_file(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    passed = begin_case(root, "quoted", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 1U, 0U, 1U, IMAGE_NORMAL) &&
             write_cue_file(cue, "\"disc.bin\"", "MODE1/2352", "00:00:00") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.present && media.view.sector_count == 1U &&
             pcfx_disc_read_logical_sector(&media.view, 0U, out) &&
             memcmp(out, boot_magic, sizeof(boot_magic) - 1U) == 0;
    ovadrive_media_close(&media);
    report_test("a quoted FILE token admits", passed,
                passed ? NULL : "quoted FILE cue did not admit");
}

static void test_mode2_form1(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out0[PCFX_DISC_USER_SIZE];
    uint8_t out1[PCFX_DISC_USER_SIZE];
    uint8_t out2[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    passed = begin_case(root, "mode2", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 3U, 0U, 2U, IMAGE_NORMAL) &&
             write_cue_file(cue, "disc.bin", "MODE2/2352", "00:00:00") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.mode == 2U &&
             pcfx_disc_read_logical_sector(&media.view, 0U, out0) &&
             pcfx_disc_read_logical_sector(&media.view, 1U, out1) &&
             pcfx_disc_read_logical_sector(&media.view, 2U, out2) &&
             memcmp(out0, boot_magic, sizeof(boot_magic) - 1U) == 0 &&
             out0[100] == 0x10U && out1[100] == 0x11U && out2[100] == 0x12U;
    ovadrive_media_close(&media);
    report_test("MODE2/2352 Form 1 reads user data at raw offset 24", passed,
                passed ? NULL : "Mode 2 user data was not at raw offset 24");
}

static void test_pregap_index(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out0[PCFX_DISC_USER_SIZE];
    uint8_t out1[PCFX_DISC_USER_SIZE];
    uint8_t out2[PCFX_DISC_USER_SIZE];
    uint8_t extra[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    passed = begin_case(root, "pregap", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 153U, 150U, 1U, IMAGE_NORMAL) &&
             write_cue_file(cue, "disc.bin", "MODE1/2352", "00:02:00") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.sector_count == 153U &&
             media.view.index01_file_sector == 150U &&
             media.view.track_start_lba == 0U &&
             media.view.track_user_sectors == 3U &&
             pcfx_disc_read_logical_sector(&media.view, 0U, out0) &&
             pcfx_disc_read_logical_sector(&media.view, 1U, out1) &&
             pcfx_disc_read_logical_sector(&media.view, 2U, out2) &&
             memcmp(out0, boot_magic, sizeof(boot_magic) - 1U) == 0 &&
             out0[100] == 0x10U && out1[100] == 0x11U && out2[100] == 0x12U &&
             !pcfx_disc_read_logical_sector(&media.view, 3U, extra);
    ovadrive_media_close(&media);
    report_test("INDEX 01 00:02:00 applies the 150-sector pregap once", passed,
                passed ? NULL : "pregap mapping was applied zero or twice");
}

static void test_mixed_mode(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char audio[DISC_PATH_SIZE];
    char data[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    uint8_t last[PCFX_DISC_USER_SIZE];
    uint8_t below[PCFX_DISC_USER_SIZE];
    uint8_t past[PCFX_DISC_USER_SIZE];
    uint8_t sentinel[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    memset(below, 0xa5, sizeof(below));
    memset(past, 0xa5, sizeof(past));
    memset(sentinel, 0xa5, sizeof(sentinel));
    passed = begin_case(root, "mixed", dir);
    join_path(cue, sizeof(cue), dir, "disc.cue");
    join_path(audio, sizeof(audio), dir, "audio.bin");
    join_path(data, sizeof(data), dir, "data.bin");
    passed = passed && write_image(audio, 200U, 0U, 0U, IMAGE_NORMAL) &&
             write_image(data, 3U, 0U, 1U, IMAGE_NORMAL) &&
             write_text(cue,
                        "FILE audio.bin BINARY\n"
                        "TRACK 01 AUDIO\n"
                        "INDEX 00 00:00:00\n"
                        "INDEX 01 00:02:00\n"
                        "FILE data.bin BINARY\n"
                        "TRACK 02 MODE1/2352\n"
                        "INDEX 01 00:00:00\n") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.present && media.view.fd >= 0 &&
             media.view.track_start_lba == 50U &&
             media.view.track_user_sectors == 3U &&
             media.view.mode == 1U &&
             read_expect(&media.view, 50U, out, PCFX_DISC_OK) &&
             memcmp(out, boot_magic, sizeof(boot_magic) - 1U) == 0 &&
             read_expect(&media.view, 52U, last, PCFX_DISC_OK) &&
             last[100] == 0x12U &&
             read_expect(&media.view, 49U, below,
                         PCFX_DISC_REFUSED_READ_BELOW_TRACK) &&
             memcmp(below, sentinel, sizeof(below)) == 0 &&
             read_expect(&media.view, 53U, past,
                         PCFX_DISC_REFUSED_READ_PAST_TRACK) &&
             memcmp(past, sentinel, sizeof(past)) == 0;
    ovadrive_media_close(&media);
    report_test("an audio-then-data two-FILE cue reads its data track at LBA 50",
                passed,
                passed ? NULL : "mixed-mode start, read or typed refusal was "
                                "wrong");
}

static void test_quoted_spaced_file(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    passed = begin_case(root, "quoted-spaced", dir);
    join_path(cue, sizeof(cue), dir, "disc.cue");
    join_path(bin, sizeof(bin), dir, "data disc.bin");
    passed = passed && write_image(bin, 1U, 0U, 1U, IMAGE_NORMAL) &&
             write_text(cue,
                        "FILE \"data disc.bin\" BINARY\n"
                        "TRACK 01 MODE1/2352\n"
                        "INDEX 01 00:00:00\n") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.present &&
             pcfx_disc_read_logical_sector(&media.view, 0U, out) &&
             memcmp(out, boot_magic, sizeof(boot_magic) - 1U) == 0;
    ovadrive_media_close(&media);
    report_test("a quoted FILE name with a space admits", passed,
                passed ? NULL : "the spaced quoted FILE was not admitted");
}

static void test_metadata(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    passed = begin_case(root, "metadata", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 1U, 0U, 1U, IMAGE_NORMAL) &&
             write_text(cue,
                        "CATALOG 1234567890123\n"
                        "REM a comment with spaces\n"
                        "TITLE \"Some Title\"\n"
                        "PERFORMER \"An Artist\"\n"
                        "SONGWRITER \"A Writer\"\n"
                        "ISRC ABCDE1234567\n"
                        "CDTEXTFILE \"disc.cdt\"\n"
                        "FLAGS DCP\n"
                        "FILE \"disc.bin\" BINARY\n"
                        "TRACK 01 MODE1/2352\n"
                        "TITLE \"Track Title\"\n"
                        "INDEX 01 00:00:00\n") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.present &&
             pcfx_disc_read_logical_sector(&media.view, 0U, out) &&
             memcmp(out, boot_magic, sizeof(boot_magic) - 1U) == 0;
    ovadrive_media_close(&media);
    report_test("the metadata allowlist is ignored before FILE and inside a track",
                passed, passed ? NULL : "a metadata line blocked admission");
}

static void test_indented_metadata(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    passed = begin_case(root, "indented-metadata", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 1U, 0U, 1U, IMAGE_NORMAL) &&
             write_text(cue,
                        "  REM an indented comment\n"
                        "\tCATALOG 1234567890123\n"
                        "FILE \"disc.bin\" BINARY\n"
                        "TRACK 01 MODE1/2352\n"
                        "INDEX 01 00:00:00\n") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.present &&
             pcfx_disc_read_logical_sector(&media.view, 0U, out) &&
             memcmp(out, boot_magic, sizeof(boot_magic) - 1U) == 0;
    ovadrive_media_close(&media);
    report_test("an indented REM and CATALOG before FILE are ignored", passed,
                passed ? NULL : "leading whitespace broke a metadata line");
}

static void test_explicit_pregap(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    passed = begin_case(root, "explicit-pregap", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 3U, 0U, 1U, IMAGE_NORMAL) &&
             write_text(cue,
                        "FILE disc.bin BINARY\n"
                        "TRACK 01 MODE1/2352\n"
                        "PREGAP 00:02:00\n"
                        "INDEX 01 00:00:00\n") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.present &&
             media.view.track_start_lba == 0U &&
             media.view.track_user_sectors == 3U &&
             pcfx_disc_read_logical_sector(&media.view, 0U, out) &&
             memcmp(out, boot_magic, sizeof(boot_magic) - 1U) == 0;
    ovadrive_media_close(&media);
    report_test("an explicit PREGAP with INDEX 01 00:00:00 admits at LBA 0",
                passed, passed ? NULL : "the explicit pregap case failed");
}

static void test_postgap(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char audio[DISC_PATH_SIZE];
    char data[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    passed = begin_case(root, "postgap", dir);
    join_path(cue, sizeof(cue), dir, "disc.cue");
    join_path(audio, sizeof(audio), dir, "audio.bin");
    join_path(data, sizeof(data), dir, "data.bin");
    passed = passed && write_image(audio, 50U, 0U, 0U, IMAGE_NORMAL) &&
             write_image(data, 3U, 0U, 1U, IMAGE_NORMAL) &&
             write_text(cue,
                        "FILE audio.bin BINARY\n"
                        "TRACK 01 AUDIO\n"
                        "INDEX 01 00:00:00\n"
                        "POSTGAP 00:02:00\n"
                        "FILE data.bin BINARY\n"
                        "TRACK 02 MODE1/2352\n"
                        "INDEX 01 00:00:00\n") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.present &&
             media.view.track_start_lba == 200U &&
             media.view.track_user_sectors == 3U &&
             pcfx_disc_read_logical_sector(&media.view, 200U, out) &&
             memcmp(out, boot_magic, sizeof(boot_magic) - 1U) == 0;
    ovadrive_media_close(&media);
    report_test("a POSTGAP advances the next data track's absolute start",
                passed, passed ? NULL : "the postgap start was wrong");
}

static void test_shared_file(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    uint8_t below[PCFX_DISC_USER_SIZE];
    uint8_t past[PCFX_DISC_USER_SIZE];
    uint8_t sentinel[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    memset(below, 0xa5, sizeof(below));
    memset(past, 0xa5, sizeof(past));
    memset(sentinel, 0xa5, sizeof(sentinel));
    passed = begin_case(root, "shared-file", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 53U, 50U, 1U, IMAGE_NORMAL) &&
             write_text(cue,
                        "FILE disc.bin BINARY\n"
                        "TRACK 01 AUDIO\n"
                        "INDEX 01 00:00:00\n"
                        "TRACK 02 MODE1/2352\n"
                        "INDEX 01 00:00:50\n") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.present &&
             media.view.track_start_lba == 50U &&
             media.view.track_user_sectors == 3U &&
             read_expect(&media.view, 50U, out, PCFX_DISC_OK) &&
             memcmp(out, boot_magic, sizeof(boot_magic) - 1U) == 0 &&
             read_expect(&media.view, 49U, below,
                         PCFX_DISC_REFUSED_READ_BELOW_TRACK) &&
             memcmp(below, sentinel, sizeof(below)) == 0 &&
             read_expect(&media.view, 53U, past,
                         PCFX_DISC_REFUSED_READ_PAST_TRACK) &&
             memcmp(past, sentinel, sizeof(past)) == 0;
    ovadrive_media_close(&media);
    report_test("a shared FILE maps the data track past the audio sectors",
                passed, passed ? NULL : "the shared-FILE mapping was wrong");
}

/* The mirror image: a data track followed by audio in the same FILE. The next
 * audio sector is inside the file, so only the user-sector bound can refuse it. */
static void test_data_then_audio(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    uint8_t past[PCFX_DISC_USER_SIZE];
    uint8_t sentinel[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    memset(past, 0xa5, sizeof(past));
    memset(sentinel, 0xa5, sizeof(sentinel));
    passed = begin_case(root, "data-then-audio", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 6U, 0U, 1U, IMAGE_NORMAL) &&
             write_text(cue,
                        "FILE disc.bin BINARY\n"
                        "TRACK 01 MODE1/2352\n"
                        "INDEX 01 00:00:00\n"
                        "TRACK 02 AUDIO\n"
                        "INDEX 01 00:00:03\n") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.present &&
             media.view.track_start_lba == 0U &&
             media.view.track_user_sectors == 3U &&
             read_expect(&media.view, 2U, out, PCFX_DISC_OK) &&
             out[100] == 0x12U &&
             read_expect(&media.view, 3U, past,
                         PCFX_DISC_REFUSED_READ_PAST_TRACK) &&
             memcmp(past, sentinel, sizeof(past)) == 0;
    ovadrive_media_close(&media);
    report_test("a data-then-audio shared FILE never serves the audio sector",
                passed, passed ? NULL : "a neighbouring audio sector was served");
}

static void test_higher_indexes(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    passed = begin_case(root, "higher-indexes", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 3U, 0U, 1U, IMAGE_NORMAL) &&
             write_text(cue,
                        "FILE disc.bin BINARY\n"
                        "TRACK 01 MODE1/2352\n"
                        "INDEX 01 00:00:00\n"
                        "INDEX 02 00:00:01\n"
                        "INDEX 03 00:00:02\n") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.present &&
             pcfx_disc_read_logical_sector(&media.view, 0U, out) &&
             memcmp(out, boot_magic, sizeof(boot_magic) - 1U) == 0;
    ovadrive_media_close(&media);
    report_test("INDEX 02 and INDEX 03 are accepted and ignored", passed,
                passed ? NULL : "a higher index blocked admission");
}

static void test_two_data(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char first[DISC_PATH_SIZE];
    char second[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    uint8_t past[PCFX_DISC_USER_SIZE];
    uint8_t sentinel[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    memset(past, 0xa5, sizeof(past));
    memset(sentinel, 0xa5, sizeof(sentinel));
    passed = begin_case(root, "two-data", dir);
    join_path(cue, sizeof(cue), dir, "disc.cue");
    join_path(first, sizeof(first), dir, "a.bin");
    join_path(second, sizeof(second), dir, "b.bin");
    passed = passed && write_image(first, 3U, 0U, 1U, IMAGE_NORMAL) &&
             write_image(second, 3U, 0U, 1U, IMAGE_NORMAL) &&
             write_text(cue,
                        "FILE a.bin BINARY\n"
                        "TRACK 01 MODE1/2352\n"
                        "INDEX 01 00:00:00\n"
                        "FILE b.bin BINARY\n"
                        "TRACK 02 MODE1/2352\n"
                        "INDEX 01 00:00:00\n") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.present &&
             media.view.track_start_lba == 0U &&
             media.view.track_user_sectors == 3U &&
             read_expect(&media.view, 0U, out, PCFX_DISC_OK) &&
             memcmp(out, boot_magic, sizeof(boot_magic) - 1U) == 0 &&
             read_expect(&media.view, 3U, past,
                         PCFX_DISC_REFUSED_READ_PAST_TRACK) &&
             memcmp(past, sentinel, sizeof(past)) == 0;
    ovadrive_media_close(&media);
    report_test("a two-data-track cue selects the first and refuses the second",
                passed, passed ? NULL : "the second data track was served");
}

/* The first two sectors admit, so a corrupted sync in sector 2 reaches the
 * read path: the checked read refuses it and leaves the output untouched. */
static void test_read_sync_mismatch(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    uint8_t refused[PCFX_DISC_USER_SIZE];
    uint8_t sentinel[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    memset(refused, 0xa5, sizeof(refused));
    memcpy(sentinel, refused, sizeof(sentinel));
    passed = begin_case(root, "read-sync", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 3U, 0U, 1U, IMAGE_SYNC_LATE) &&
             write_cue_file(cue, "disc.bin", "MODE1/2352", "00:00:00") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.present &&
             read_expect(&media.view, 0U, out, PCFX_DISC_OK) &&
             read_expect(&media.view, 2U, refused,
                         PCFX_DISC_REFUSED_SYNC_MISMATCH) &&
             memcmp(refused, sentinel, sizeof(refused)) == 0;
    ovadrive_media_close(&media);
    report_test("a read sync mismatch is refused and leaves the output unchanged",
                passed, passed ? NULL : "the corrupted sync was served or mapped");
}

/* The same corruption in the first sector must fail admission, so no cue with
 * a bad sync ever reaches a read. */
static void test_admission_sync_mismatch(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    bool passed;

    passed = begin_case(root, "admission-sync", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 1U, 0U, 1U, IMAGE_SYNC_FIRST) &&
             write_cue_file(cue, "disc.bin", "MODE1/2352", "00:00:00") &&
             expect_refusal(cue, PCFX_DISC_REFUSED_SYNC_MISMATCH);
    report_test("an admission sync mismatch is refused with disc-sync-mismatch",
                passed, passed ? NULL : "the corrupted sync was admitted");
}

/* A view built without an absolute coordinate (zero user sectors) is refused
 * rather than silently mapped by a file-relative fallback. */
static void test_zero_user_sectors(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    uint8_t sentinel[PCFX_DISC_USER_SIZE];
    struct pcfx_disc_view view;
    int fd;
    bool passed;

    memset(out, 0xa5, sizeof(out));
    memcpy(sentinel, out, sizeof(sentinel));
    passed = begin_case(root, "zero-user", dir);
    join_path(bin, sizeof(bin), dir, "disc.bin");
    passed = passed && write_image(bin, 1U, 0U, 1U, IMAGE_NORMAL);
    fd = passed ? open(bin, O_RDONLY) : -1;
    memset(&view, 0, sizeof(view));
    view.fd = fd;
    view.image_size = (uint64_t)PCFX_DISC_SECTOR_SIZE;
    view.image_offset = 0U;
    view.sector_count = 1U;
    view.index01_file_sector = 0U;
    view.track_start_lba = 0U;
    view.track_user_sectors = 0U;
    view.mode = 1U;
    view.present = true;
    passed = passed && fd >= 0 &&
             read_expect(&view, 0U, out,
                         PCFX_DISC_REFUSED_READ_PAST_TRACK) &&
             memcmp(out, sentinel, sizeof(out)) == 0;
    if (fd >= 0) {
        (void)close(fd);
    }
    report_test("a zero user-sector view refuses the read instead of mapping",
                passed, passed ? NULL : "a zero-count view served a sector");
}

static void test_zero_data(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    bool passed;

    passed = begin_case(root, "zero-data", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 1U, 0U, 0U, IMAGE_NORMAL) &&
             write_cue_file(cue, "disc.bin", "AUDIO", "00:00:00") &&
             expect_refusal(cue, PCFX_DISC_REFUSED_MODE_AUDIO);
    report_test("an audio-only cue is refused with disc-mode-audio", passed,
                passed ? NULL : "the audio-only cue was not refused");
}

static void test_stat_only_audio(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char audio[DISC_PATH_SIZE];
    char data[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    passed = begin_case(root, "stat-only-audio", dir);
    join_path(cue, sizeof(cue), dir, "disc.cue");
    join_path(audio, sizeof(audio), dir, "audio.bin");
    join_path(data, sizeof(data), dir, "data.bin");
    passed = passed && write_image(audio, 1U, 0U, 0U, IMAGE_NORMAL) &&
             write_image(data, 3U, 0U, 1U, IMAGE_NORMAL) &&
             chmod(audio, 0) == 0 &&
             write_text(cue,
                        "FILE audio.bin BINARY\n"
                        "TRACK 01 AUDIO\n"
                        "INDEX 01 00:00:00\n"
                        "FILE data.bin BINARY\n"
                        "TRACK 02 MODE1/2352\n"
                        "INDEX 01 00:00:00\n") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.present &&
             media.view.track_start_lba == 1U &&
             pcfx_disc_read_logical_sector(&media.view, 1U, out) &&
             memcmp(out, boot_magic, sizeof(boot_magic) - 1U) == 0;
    (void)chmod(audio, 0600);
    ovadrive_media_close(&media);
    report_test("an unreadable stat-only audio file still admits", passed,
                passed ? NULL : "the stat-only audio file blocked admission");
}

static void test_malformed_shape(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    bool passed;

    passed = begin_case(root, "malformed-shape", dir);
    case_paths(dir, cue, bin);
    passed = passed &&
             write_text(cue,
                        "TRACK 01 MODE1/2352\n"
                        "INDEX 01 00:00:00\n") &&
             expect_refusal(cue, PCFX_DISC_REFUSED_MALFORMED);
    report_test("a TRACK before any FILE is malformed", passed,
                passed ? NULL : "a TRACK before FILE was admitted");
}

static void test_mode1_user_bit5(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    passed = begin_case(root, "bit5", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 1U, 0U, 1U, IMAGE_NORMAL) &&
             write_cue_file(cue, "disc.bin", "MODE1/2352", "00:00:00") &&
             ovadrive_media_open(cue, &media, &reason) &&
             pcfx_disc_read_logical_sector(&media.view, 0U, out) &&
             (out[2] & 0x20U) != 0U &&
             memcmp(out, boot_magic, sizeof(boot_magic) - 1U) == 0;
    ovadrive_media_close(&media);
    report_test("a Mode 1 user byte 2 bit 5 is accepted", passed,
                passed ? NULL : "Mode 1 sector was wrongly refused");
}

static void test_mode_mismatch(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    bool passed;

    passed = begin_case(root, "mismatch", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 1U, 0U, 2U, IMAGE_NORMAL) &&
             write_cue_file(cue, "disc.bin", "MODE1/2352", "00:00:00") &&
             expect_refusal(cue, PCFX_DISC_REFUSED_MODE_MISMATCH);
    report_test("a cue and image mode mismatch is refused", passed,
                passed ? NULL : "mode mismatch was not refused");
}

static void test_form2(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    bool passed;

    passed = begin_case(root, "form2", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 1U, 0U, 2U, IMAGE_FORM2) &&
             write_cue_file(cue, "disc.bin", "MODE2/2352", "00:00:00") &&
             expect_refusal(cue, PCFX_DISC_REFUSED_FORM2);
    report_test("a Mode 2 Form 2 sector is refused", passed,
                passed ? NULL : "Form 2 was not refused");
}

static void test_mode_refusals(const char *root)
{
    static const struct {
        const char *mode;
        enum pcfx_disc_refusal expected;
    } cases[] = {
        { "MODE1/2048", PCFX_DISC_REFUSED_MODE_2048 },
        { "MODE2/2048", PCFX_DISC_REFUSED_MODE_2048 },
        { "MODE2/2336", PCFX_DISC_REFUSED_MODE_2336 },
        { "MODE2/2324", PCFX_DISC_REFUSED_MODE_2324 },
        { "AUDIO", PCFX_DISC_REFUSED_MODE_AUDIO }
    };
    bool passed = true;
    size_t index;

    for (index = 0; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        char name[32];
        char dir[DISC_PATH_SIZE];
        char cue[DISC_PATH_SIZE];
        char bin[DISC_PATH_SIZE];

        (void)snprintf(name, sizeof(name), "mode-%zu", index);
        passed = passed && begin_case(root, name, dir);
        case_paths(dir, cue, bin);
        passed = passed &&
                 write_cue_file(cue, "disc.bin", cases[index].mode,
                                "00:00:00") &&
                 expect_refusal(cue, cases[index].expected);
    }
    report_test("unsupported track modes are refused with typed tokens",
                passed, passed ? NULL : "a refused mode was admitted");
}

static void test_malformed(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    bool passed;

    passed = begin_case(root, "malformed", dir);
    case_paths(dir, cue, bin);
    passed = passed &&
             write_text(cue,
                        "FILE disc.bin BINARY\n"
                        "TRACK 01 MODE1/2352\n"
                        "INDEX 01 00:00:00\n"
                        "GARBAGE\n") &&
             expect_refusal(cue, PCFX_DISC_REFUSED_UNKNOWN_DIRECTIVE);
    report_test("an unknown directive is refused with disc-unknown-directive",
                passed, passed ? NULL : "an unknown directive was admitted");
}

static void test_empty_cue(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    bool passed;

    passed = begin_case(root, "empty-cue", dir);
    case_paths(dir, cue, bin);
    passed = passed && create_empty(cue) &&
             expect_refusal(cue, PCFX_DISC_REFUSED_EMPTY);
    report_test("an empty cue is refused", passed,
                passed ? NULL : "an empty cue was admitted");
}

static void test_oversized_cue(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    bool passed;

    passed = begin_case(root, "huge-cue", dir);
    case_paths(dir, cue, bin);
    passed = passed && create_sparse(cue, 100U * 1024U * 1024U) &&
             expect_refusal(cue, PCFX_DISC_REFUSED_OVERSIZED);
    report_test("a 100 MiB cue is refused as oversized", passed,
                passed ? NULL : "an oversized cue was admitted");
}

static void test_long_line(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    char text[640];
    bool passed;

    passed = begin_case(root, "long-line", dir);
    case_paths(dir, cue, bin);
    memset(text, 'a', 600U);
    text[600] = '\n';
    text[601] = '\0';
    passed = passed && write_text(cue, text) &&
             expect_refusal(cue, PCFX_DISC_REFUSED_LINE);
    report_test("an over-long line is refused", passed,
                passed ? NULL : "an over-long line was admitted");
}

static void test_long_token(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    char text[512];
    int length;
    bool passed;

    passed = begin_case(root, "long-token", dir);
    case_paths(dir, cue, bin);
    length = snprintf(text, sizeof(text), "FILE ");
    memset(text + length, 'a', 300U);
    length += 300;
    memcpy(text + length, ".bin BINARY\n", 12U);
    length += 12;
    text[length] = '\0';
    passed = passed && write_text(cue, text) &&
             expect_refusal(cue, PCFX_DISC_REFUSED_TOKEN);
    report_test("an over-long FILE token is refused", passed,
                passed ? NULL : "an over-long token was admitted");
}

static void test_path_refusals(const char *root)
{
    static const char *const tokens[] = {
        "/etc/passwd",
        "../disc.bin",
        "sub/disc.bin",
        "disc*.bin",
        "disc?.bin",
        "disc[0].bin",
        "C:disc.bin"
    };
    bool passed = true;
    size_t index;

    for (index = 0; index < sizeof(tokens) / sizeof(tokens[0]); ++index) {
        char name[32];
        char dir[DISC_PATH_SIZE];
        char cue[DISC_PATH_SIZE];
        char bin[DISC_PATH_SIZE];

        (void)snprintf(name, sizeof(name), "path-%zu", index);
        passed = passed && begin_case(root, name, dir);
        case_paths(dir, cue, bin);
        passed = passed &&
                 write_cue_file(cue, tokens[index], "MODE1/2352",
                                "00:00:00") &&
                 expect_refusal(cue, PCFX_DISC_REFUSED_PATH);
    }
    report_test("an absolute, parent, separator or wildcard .bin token is refused",
                passed, passed ? NULL : "an unsafe .bin token was admitted");
}

static void test_symlink(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    char real[sizeof(dir) + sizeof("/real.bin")];
    bool passed;

    passed = begin_case(root, "symlink", dir);
    case_paths(dir, cue, bin);
    join_path(real, sizeof(real), dir, "real.bin");
    passed = passed && write_image(real, 1U, 0U, 1U, IMAGE_NORMAL) &&
             symlink("real.bin", bin) == 0 &&
             write_cue_file(cue, "disc.bin", "MODE1/2352", "00:00:00") &&
             expect_refusal(cue, PCFX_DISC_REFUSED_SYMLINK);
    report_test("a symlink .bin is refused", passed,
                passed ? NULL : "a symlink .bin was admitted");
}

static void test_non_regular(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    bool passed;

    passed = begin_case(root, "non-regular", dir);
    case_paths(dir, cue, bin);
    passed = passed && mkdir(bin, 0700) == 0 &&
             write_cue_file(cue, "disc.bin", "MODE1/2352", "00:00:00") &&
             expect_refusal(cue, PCFX_DISC_REFUSED_BIN_NOT_REGULAR);
    report_test("a non-regular .bin is refused", passed,
                passed ? NULL : "a non-regular .bin was admitted");
}

static void test_not_2352(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    bool passed;

    passed = begin_case(root, "not-2352", dir);
    case_paths(dir, cue, bin);
    passed = passed &&
             create_sparse(bin, 3U * PCFX_DISC_SECTOR_SIZE + 1U) &&
             write_cue_file(cue, "disc.bin", "MODE1/2352", "00:00:00") &&
             expect_refusal(cue, PCFX_DISC_REFUSED_NOT_2352);
    report_test("a non-2352-multiple image is refused", passed,
                passed ? NULL : "a non-2352-multiple image was admitted");
}

static void test_empty_image(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    bool passed;

    passed = begin_case(root, "empty-image", dir);
    case_paths(dir, cue, bin);
    passed = passed && create_empty(bin) &&
             write_cue_file(cue, "disc.bin", "MODE1/2352", "00:00:00") &&
             expect_refusal(cue, PCFX_DISC_REFUSED_EMPTY);
    report_test("an empty image is refused", passed,
                passed ? NULL : "an empty image was admitted");
}

static void test_bare_bin(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    passed = begin_case(root, "bare-bin", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 1U, 0U, 1U, IMAGE_NORMAL) &&
             !ovadrive_media_open(bin, &media, &reason) &&
             reason == PCFX_DISC_REFUSED_NOT_CUE;
    ovadrive_media_close(&media);
    report_test("a bare .bin path is refused", passed,
                passed ? NULL : "a bare .bin path was admitted");
}

static void test_one_sector_image(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    passed = begin_case(root, "one-sector", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 1U, 0U, 1U, IMAGE_NORMAL) &&
             write_cue_file(cue, "disc.bin", "MODE1/2352", "00:00:00") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.sector_count == 1U &&
             media.view.track_start_lba == 0U &&
             media.view.track_user_sectors == 1U &&
             pcfx_disc_read_logical_sector(&media.view, 0U, out) &&
             !pcfx_disc_read_logical_sector(&media.view, 1U, out);
    ovadrive_media_close(&media);
    report_test("a one-sector image reads LBA 0 and refuses LBA 1", passed,
                passed ? NULL : "the one-sector boundary was wrong");
}

static void test_shift_control(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    passed = begin_case(root, "shift", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 3U, 0U, 1U, IMAGE_SHIFT) &&
             write_cue_file(cue, "disc.bin", "MODE1/2352", "00:00:00") &&
             ovadrive_media_open(cue, &media, &reason) &&
             pcfx_disc_read_logical_sector(&media.view, 0U, out) &&
             memcmp(out, boot_magic, sizeof(boot_magic) - 1U) != 0;
    ovadrive_media_close(&media);
    report_test("a one-sector-shift image fails the boot magic", passed,
                passed ? NULL : "the shift control still found the magic");
}

static void test_mutation_control(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    passed = begin_case(root, "mutate", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 3U, 0U, 1U, IMAGE_MUTATE) &&
             write_cue_file(cue, "disc.bin", "MODE1/2352", "00:00:00") &&
             ovadrive_media_open(cue, &media, &reason) &&
             pcfx_disc_read_logical_sector(&media.view, 0U, out) &&
             memcmp(out, boot_magic, sizeof(boot_magic) - 1U) != 0;
    ovadrive_media_close(&media);
    report_test("a single mutated boot-header byte fails the boot magic",
                passed, passed ? NULL : "the mutation control still passed");
}

static void test_null_view(const char *root)
{
    char dir[DISC_PATH_SIZE];
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    struct pcfx_disc_view view;
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed;

    media.view.fd = -1;
    media.loader = NULL;
    media.loader_size = 0U;
    view.fd = -1;
    passed = begin_case(root, "null", dir);
    case_paths(dir, cue, bin);
    passed = passed && write_image(bin, 1U, 0U, 1U, IMAGE_NORMAL) &&
             write_cue_file(cue, "disc.bin", "MODE1/2352", "00:00:00") &&
             !pcfx_disc_read_logical_sector(NULL, 0U, out) &&
             !pcfx_disc_open_cue(NULL, &view, &reason) &&
             reason == PCFX_DISC_REFUSED_NULL &&
             !pcfx_disc_open_cue(cue, NULL, &reason) &&
             reason == PCFX_DISC_REFUSED_NULL &&
             !ovadrive_media_open(NULL, &media, &reason) &&
             reason == PCFX_DISC_REFUSED_NULL;
    report_test("a null view reads no sector", passed,
                passed ? NULL : "a null argument was not refused");
}

static void test_tokens_path_free(void)
{
    bool passed = true;
    int value;

    for (value = (int)PCFX_DISC_REFUSED_MISSING;
         value <= (int)PCFX_DISC_REFUSED_NULL; ++value) {
        const char *token =
            pcfx_disc_refusal_token((enum pcfx_disc_refusal)value);
        if (token == NULL || token[0] == '\0' || strchr(token, '/') != NULL) {
            passed = false;
        }
    }
    report_test("every refusal token is typed and path-free", passed,
                passed ? NULL : "a refusal token was empty or held a slash");
}

/* The checked-in token list is the parser's public contract: one token per
 * line, in enum order, no blank line and no slash. */
static void test_token_list(void)
{
    FILE *file = fopen("tests/disc-refusal-tokens.txt", "r");
    char line[128];
    int value = (int)PCFX_DISC_OK;
    bool passed = true;
    const char *detail = NULL;

    if (file == NULL) {
        report_test("the checked-in refusal token list matches the enum",
                    false, "tests/disc-refusal-tokens.txt could not be read");
        return;
    }
    while (fgets(line, sizeof(line), file) != NULL) {
        size_t length = strlen(line);

        if (length > 0U && line[length - 1U] == '\n') {
            line[--length] = '\0';
        }
        if (value > (int)PCFX_DISC_REFUSED_NULL) {
            passed = false;
            detail = "the list has more lines than the enum";
            break;
        }
        if (length == 0U || strchr(line, '/') != NULL) {
            passed = false;
            detail = "a token line is blank or holds a slash";
        }
        if (strcmp(line,
                   pcfx_disc_refusal_token(
                       (enum pcfx_disc_refusal)value)) != 0) {
            passed = false;
            detail = "a token line differs from the enum token";
        }
        ++value;
    }
    (void)fclose(file);
    if (value != (int)PCFX_DISC_REFUSED_NULL + 1) {
        passed = false;
        detail = "the list's line count differs from the enum";
    }
    report_test("the checked-in refusal token list matches the enum", passed,
                detail);
}

int main(int argc, char **argv)
{
    char root[DISC_PATH_SIZE];

    if (argc == 2 && strcmp(argv[1], "--quiet") == 0) {
        quiet = true;
    }
    if (!make_scratch(root)) {
        report_test("scratch directory", false, "mkdir failed");
    } else {
        test_mode1_end_to_end(root);
        test_quoted_file(root);
        test_mode2_form1(root);
        test_pregap_index(root);
        test_mixed_mode(root);
        test_quoted_spaced_file(root);
        test_metadata(root);
        test_indented_metadata(root);
        test_explicit_pregap(root);
        test_postgap(root);
        test_shared_file(root);
        test_data_then_audio(root);
        test_higher_indexes(root);
        test_two_data(root);
        test_read_sync_mismatch(root);
        test_admission_sync_mismatch(root);
        test_zero_user_sectors(root);
        test_zero_data(root);
        test_stat_only_audio(root);
        test_malformed_shape(root);
        test_mode1_user_bit5(root);
        test_mode_mismatch(root);
        test_form2(root);
        test_mode_refusals(root);
        test_malformed(root);
        test_empty_cue(root);
        test_oversized_cue(root);
        test_long_line(root);
        test_long_token(root);
        test_path_refusals(root);
        test_symlink(root);
        test_non_regular(root);
        test_not_2352(root);
        test_empty_image(root);
        test_bare_bin(root);
        test_one_sector_image(root);
        test_shift_control(root);
        test_mutation_control(root);
        test_null_view(root);
        test_tokens_path_free();
        test_token_list();
        remove_tree(root);
    }
    if (!quiet || failures != 0U) {
        printf("1..%u\n", test_number);
    }
    return failures == 0U && test_number != 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
