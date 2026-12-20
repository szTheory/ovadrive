#define _POSIX_C_SOURCE 200809L

#include "ovadrive_media.h"
#include "pcfx_disc.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static unsigned test_number;
static unsigned failures;
static bool quiet;

static const char boot_magic[] = "PC-FX:Hu_CD-ROM ";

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

static bool make_scratch(char path[4096])
{
    const char *tmp = getenv("TMPDIR");
    unsigned attempt;

    if (tmp == NULL || *tmp == '\0') {
        tmp = "/tmp";
    }
    for (attempt = 0U; attempt < 100U; ++attempt) {
        int printed = snprintf(path, 4096, "%s/ovadrive-disc-%ld-%u", tmp,
                               (long)getpid(), attempt);
        if (printed <= 0 || (size_t)printed >= 4096) {
            return false;
        }
        if (mkdir(path, 0700) == 0) {
            return true;
        }
    }
    return false;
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

static void bcd(uint8_t *out, unsigned value)
{
    *out = (uint8_t)(((value / 10U) << 4) | (value % 10U));
}

static void fill_user(uint8_t user[PCFX_DISC_USER_SIZE], uint32_t logical_lba)
{
    memset(user, 0, PCFX_DISC_USER_SIZE);
    if (logical_lba == 0U) {
        memcpy(user, boot_magic, sizeof(boot_magic));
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

static bool build_image(uint8_t *image,
                        uint32_t sectors,
                        uint32_t index01,
                        uint8_t mode)
{
    uint32_t index;

    for (index = 0; index < sectors; ++index) {
        uint8_t user[PCFX_DISC_USER_SIZE];
        uint32_t logical = index >= index01 ? index - index01 : 0U;

        fill_user(user, logical);
        build_sector(image + (size_t)index * PCFX_DISC_SECTOR_SIZE, index,
                     mode, user);
    }
    return true;
}

static void remove_tree(const char *path)
{
    DIR *directory = opendir(path);
    struct dirent *entry;

    if (directory == NULL) {
        return;
    }
    while ((entry = readdir(directory)) != NULL) {
        char child[4096];
        struct stat info;
        int printed;

        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        printed = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (printed < 0 || (size_t)printed >= sizeof(child)) {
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

static bool expect_read(const struct pcfx_disc_view *view,
                        uint32_t lba,
                        uint8_t out[PCFX_DISC_USER_SIZE])
{
    return pcfx_disc_read_logical_sector(view, lba, out);
}

static void test_mode1_end_to_end(const char *root)
{
    char cue[4096];
    char bin[4096];
    uint8_t image[3U * PCFX_DISC_SECTOR_SIZE];
    uint8_t out0[PCFX_DISC_USER_SIZE];
    uint8_t out1[PCFX_DISC_USER_SIZE];
    uint8_t out2[PCFX_DISC_USER_SIZE];
    uint8_t extra[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;

    media.view.fd = -1;
    bool passed;

    (void)snprintf(cue, sizeof(cue), "%s/disc.cue", root);
    (void)snprintf(bin, sizeof(bin), "%s/disc.bin", root);
    build_image(image, 3U, 0U, 1U);
    passed = write_bytes(bin, image, sizeof(image)) &&
             write_text(cue,
                        "FILE disc.bin BINARY\n"
                        "TRACK 01 MODE1/2352\n"
                        "INDEX 01 00:00:00\n");
    passed = passed && ovadrive_media_open(cue, &media, &reason) &&
             media.view.present && media.view.fd >= 0 &&
             media.view.sector_count == 3U && media.view.mode == 1U &&
             media.view.index01_file_sector == 0U &&
             expect_read(&media.view, 0U, out0) &&
             expect_read(&media.view, 1U, out1) &&
             expect_read(&media.view, 2U, out2) &&
             memcmp(out0, boot_magic, sizeof(boot_magic) - 1U) == 0 &&
             out0[100] == 0x10U && out1[100] == 0x11U && out2[100] == 0x12U &&
             out0[100] != out1[100] && out1[100] != out2[100] &&
             !expect_read(&media.view, 3U, extra);
    ovadrive_media_close(&media);
    report_test("MODE1/2352 admits and LBA 0/1/2 read distinct user data",
                passed, passed ? NULL : "cue admission or sector read failed");
}

static void test_quoted_file(const char *root)
{
    char cue[4096];
    char bin[4096];
    uint8_t image[PCFX_DISC_SECTOR_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;

    media.view.fd = -1;
    bool passed;

    (void)snprintf(cue, sizeof(cue), "%s/quoted.cue", root);
    (void)snprintf(bin, sizeof(bin), "%s/quoted.bin", root);
    build_image(image, 1U, 0U, 1U);
    passed = write_bytes(bin, image, sizeof(image)) &&
             write_text(cue,
                        "FILE \"quoted.bin\" BINARY\n"
                        "TRACK 01 MODE1/2352\n"
                        "INDEX 01 00:00:00\n") &&
             ovadrive_media_open(cue, &media, &reason) &&
             media.view.present && media.view.sector_count == 1U &&
             expect_read(&media.view, 0U, out) &&
             memcmp(out, boot_magic, sizeof(boot_magic) - 1U) == 0;
    ovadrive_media_close(&media);
    report_test("a quoted FILE token admits", passed,
                passed ? NULL : "quoted FILE cue did not admit");
}

static void test_mode1_user_bit5(const char *root)
{
    char cue[4096];
    char bin[4096];
    uint8_t image[PCFX_DISC_SECTOR_SIZE];
    uint8_t out[PCFX_DISC_USER_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;

    media.view.fd = -1;
    bool passed;

    (void)snprintf(cue, sizeof(cue), "%s/bit5.cue", root);
    (void)snprintf(bin, sizeof(bin), "%s/bit5.bin", root);
    build_image(image, 1U, 0U, 1U);
    image[16U + 2U] |= 0x20U; /* user byte 2, which is raw offset 18 */
    passed = write_bytes(bin, image, sizeof(image)) &&
             write_text(cue,
                        "FILE bit5.bin BINARY\n"
                        "TRACK 01 MODE1/2352\n"
                        "INDEX 01 00:00:00\n") &&
             ovadrive_media_open(cue, &media, &reason) &&
             expect_read(&media.view, 0U, out) &&
             (out[2] & 0x20U) != 0U &&
             memcmp(out, boot_magic, sizeof(boot_magic) - 1U) == 0;
    ovadrive_media_close(&media);
    report_test("a Mode 1 user byte 2 bit 5 is accepted", passed,
                passed ? NULL : "Mode 1 sector was wrongly refused");
}

static void test_mode_mismatch(const char *root)
{
    char cue[4096];
    char bin[4096];
    uint8_t image[PCFX_DISC_SECTOR_SIZE];
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;

    media.view.fd = -1;
    bool passed;

    (void)snprintf(cue, sizeof(cue), "%s/mismatch.cue", root);
    (void)snprintf(bin, sizeof(bin), "%s/mismatch.bin", root);
    build_image(image, 1U, 0U, 2U); /* image says mode 2, cue says mode 1 */
    passed = write_bytes(bin, image, sizeof(image)) &&
             write_text(cue,
                        "FILE mismatch.bin BINARY\n"
                        "TRACK 01 MODE1/2352\n"
                        "INDEX 01 00:00:00\n") &&
             !ovadrive_media_open(cue, &media, &reason) &&
             reason == PCFX_DISC_REFUSED_MODE_MISMATCH;
    ovadrive_media_close(&media);
    report_test("a cue and image mode mismatch is refused", passed,
                passed ? NULL : "mode mismatch was not refused");
}

int main(int argc, char **argv)
{
    char root[4096];

    if (argc == 2 && strcmp(argv[1], "--quiet") == 0) {
        quiet = true;
    }
    if (!make_scratch(root)) {
        report_test("scratch directory", false, "mkdtemp failed");
    } else {
        test_mode1_end_to_end(root);
        test_quoted_file(root);
        test_mode1_user_bit5(root);
        test_mode_mismatch(root);
        remove_tree(root);
    }
    if (!quiet || failures != 0U) {
        printf("1..%u\n", test_number);
    }
    return failures == 0U && test_number != 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
