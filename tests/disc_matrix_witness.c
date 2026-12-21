/* TAP witness for the authored mixed-mode disc matrix.
 *
 * The required argument is the matrix root the generator wrote. Each case is
 * admitted through pcfx_disc_open_cue and read through
 * pcfx_disc_read_logical_sector_checked at the case's absolute coordinate. A
 * positive case must serve the 16-byte boot magic at its track start and the
 * start/count header at the next LBA. A negative control must stay in bounds,
 * serve 2048 bytes at its pinned LBA, and fail only the magic comparison.
 *
 * No retail media or committed fixture is used. --quiet suppresses passing TAP
 * lines; failures always print. */

#define _POSIX_C_SOURCE 200809L

#include "pcfx_disc.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PATH_SIZE 4096U

static unsigned test_number;
static unsigned failures;
static bool quiet;

static const uint8_t boot_magic[16] = {
    'P', 'C', '-', 'F', 'X', ':', 'H', 'u', '_', 'C', 'D', '-', 'R', 'O', 'M',
    ' '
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

static uint32_t get_le32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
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

static void test_audio_first(const char *root)
{
    char cue[PATH_SIZE];
    struct pcfx_disc_view view;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    uint8_t out[PCFX_DISC_USER_SIZE];
    uint8_t sentinel[PCFX_DISC_USER_SIZE];
    int printed;
    bool passed;

    view.fd = -1;
    printed = snprintf(cue, sizeof(cue), "%s/audio-first-infile-pregap/disc.cue",
                       root);
    passed = printed > 0 && (size_t)printed < sizeof(cue) &&
             pcfx_disc_open_cue(cue, &view, &reason) &&
             view.present && view.fd >= 0 &&
             view.track_start_lba == 50U &&
             view.track_user_sectors >= 3U &&
             view.mode == 1U &&
             read_expect(&view, 50U, out, PCFX_DISC_OK) &&
             memcmp(out, boot_magic, sizeof(boot_magic)) == 0 &&
             read_expect(&view, 51U, out, PCFX_DISC_OK) &&
             get_le32(out + 32U) == 2U &&
             get_le32(out + 36U) == 1U;
    if (passed) {
        memset(sentinel, 0xa5, sizeof(sentinel));
        memcpy(out, sentinel, sizeof(out));
        passed = read_expect(&view, 49U, out,
                             PCFX_DISC_REFUSED_READ_BELOW_TRACK) &&
                 memcmp(out, sentinel, sizeof(out)) == 0;
    }
    if (passed) {
        memset(sentinel, 0xa5, sizeof(sentinel));
        memcpy(out, sentinel, sizeof(out));
        passed = read_expect(&view, 50U + view.track_user_sectors, out,
                             PCFX_DISC_REFUSED_READ_PAST_TRACK) &&
                 memcmp(out, sentinel, sizeof(out)) == 0;
    }
    if (view.fd >= 0) {
        (void)close(view.fd);
    }
    report_test("matrix audio-first-infile-pregap reads the magic at its "
                "absolute start",
                passed,
                passed ? NULL : "the positive case did not admit or read");
}

int main(int argc, char **argv)
{
    const char *root = NULL;
    int index;

    for (index = 1; index < argc; ++index) {
        if (strcmp(argv[index], "--quiet") == 0) {
            quiet = true;
        } else if (root == NULL) {
            root = argv[index];
        } else {
            root = NULL;
            break;
        }
    }
    if (root == NULL) {
        fprintf(stderr, "usage: %s MATRIX-ROOT [--quiet]\n", argv[0]);
        return 2;
    }
    test_audio_first(root);
    if (!quiet || failures != 0U) {
        printf("1..%u\n", test_number);
    }
    return failures == 0U && test_number != 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
