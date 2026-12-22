/* TAP witness for the authored mixed-mode disc matrix.
 *
 * The required argument is the matrix root the generator wrote. Each positive
 * case is admitted through pcfx_disc_open_cue, its absolute start, user-sector
 * count and mode are asserted, and its track start and the next LBA are read
 * through pcfx_disc_read_logical_sector_checked for the 16-byte boot magic and
 * the start=2/count=1 header.
 *
 * Each negative control is admitted, read at a pinned in-bounds LBA, and must
 * serve 2048 bytes while failing only the magic comparison: a refused read or
 * an out-of-track read is a test failure.
 *
 * No retail media or committed fixture is used. --quiet suppresses passing TAP
 * lines; failures always print. */

#define _POSIX_C_SOURCE 200809L

#include "pcfx_disc.h"

#include <stdbool.h>
#include <stdint.h>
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

/* One positive case: its directory name and the mapping it must expose. */
struct positive_case {
    const char *name;
    uint32_t start;
    uint32_t user_sectors;
    uint8_t mode;
};

/* One negative control: its directory name and the in-bounds LBA the witness
 * reads. The LBA maps to a valid sector without the magic. */
struct negative_case {
    const char *name;
    uint32_t read_lba;
};

static const struct positive_case positive_cases[] = {
    { "audio-first-infile-pregap", 50U, 4U, 1U },
    { "explicit-pregap", 0U, 4U, 1U },
    { "postgap", 200U, 4U, 1U },
    { "shared-file", 50U, 4U, 1U },
    { "spaced-quoted-file", 0U, 4U, 1U },
    { "catalog-before-file", 0U, 4U, 1U },
    { "higher-indexes", 0U, 4U, 1U },
    { "second-data-track", 0U, 4U, 1U },
    { "mode1", 0U, 4U, 1U },
    { "mode2-form1", 0U, 4U, 2U },
    { "many-files", 90U, 4U, 1U }
};

static const struct negative_case negative_cases[] = {
    { "shift", 50U },
    { "audio-omitted", 50U },
    { "audio-doubled", 150U },
    { "magic-at-zero", 0U }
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

static bool case_cue(const char *root, const char *name, char cue[PATH_SIZE])
{
    int printed = snprintf(cue, PATH_SIZE, "%s/%s/disc.cue", root, name);

    return printed > 0 && (size_t)printed < PATH_SIZE;
}

static bool run_positive(const char *root, const struct positive_case *test)
{
    char cue[PATH_SIZE];
    struct pcfx_disc_view view;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    uint8_t out[PCFX_DISC_USER_SIZE];
    uint8_t sentinel[PCFX_DISC_USER_SIZE];
    uint64_t past;
    bool passed;

    view.fd = -1;
    if (!case_cue(root, test->name, cue) ||
        !pcfx_disc_open_cue(cue, &view, &reason)) {
        return false;
    }
    passed = view.present && view.fd >= 0 &&
             view.track_start_lba == test->start &&
             view.track_user_sectors == test->user_sectors &&
             view.mode == test->mode &&
             read_expect(&view, test->start, out, PCFX_DISC_OK) &&
             memcmp(out, boot_magic, sizeof(boot_magic)) == 0 &&
             read_expect(&view, test->start + 1U, out, PCFX_DISC_OK) &&
             get_le32(out + 32U) == 2U &&
             get_le32(out + 36U) == 1U;
    past = (uint64_t)test->start + (uint64_t)test->user_sectors;
    if (passed && past <= UINT32_MAX) {
        memset(sentinel, 0xa5, sizeof(sentinel));
        memcpy(out, sentinel, sizeof(out));
        passed = read_expect(&view, (uint32_t)past, out,
                             PCFX_DISC_REFUSED_READ_PAST_TRACK) &&
                 memcmp(out, sentinel, sizeof(out)) == 0;
    } else {
        passed = false;
    }
    if (passed && test->start > 0U) {
        memset(sentinel, 0xa5, sizeof(sentinel));
        memcpy(out, sentinel, sizeof(out));
        passed = read_expect(&view, test->start - 1U, out,
                             PCFX_DISC_REFUSED_READ_BELOW_TRACK) &&
                 memcmp(out, sentinel, sizeof(out)) == 0;
    }
    if (view.fd >= 0) {
        (void)close(view.fd);
    }
    return passed;
}

static bool run_negative(const char *root, const struct negative_case *test)
{
    char cue[PATH_SIZE];
    struct pcfx_disc_view view;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    uint8_t out[PCFX_DISC_USER_SIZE];
    uint8_t sentinel[PCFX_DISC_USER_SIZE];
    bool passed;

    view.fd = -1;
    if (!case_cue(root, test->name, cue) ||
        !pcfx_disc_open_cue(cue, &view, &reason)) {
        return false;
    }
    memset(sentinel, 0xa5, sizeof(sentinel));
    memcpy(out, sentinel, sizeof(out));
    passed = view.present && view.fd >= 0 &&
             read_expect(&view, test->read_lba, out, PCFX_DISC_OK) &&
             out[PCFX_DISC_USER_SIZE - 1U] !=
                 sentinel[PCFX_DISC_USER_SIZE - 1U] &&
             memcmp(out, boot_magic, sizeof(boot_magic)) != 0;
    if (view.fd >= 0) {
        (void)close(view.fd);
    }
    return passed;
}

int main(int argc, char **argv)
{
    const char *root = NULL;
    size_t index;
    int argument;

    for (argument = 1; argument < argc; ++argument) {
        if (strcmp(argv[argument], "--quiet") == 0) {
            quiet = true;
        } else if (root == NULL) {
            root = argv[argument];
        } else {
            root = NULL;
            break;
        }
    }
    if (root == NULL) {
        fprintf(stderr, "usage: %s MATRIX-ROOT [--quiet]\n", argv[0]);
        return 2;
    }
    for (index = 0U;
         index < sizeof(positive_cases) / sizeof(positive_cases[0]);
         ++index) {
        char label[256];
        bool passed = run_positive(root, &positive_cases[index]);

        (void)snprintf(label, sizeof(label),
                       "matrix %s reads the magic at its absolute start",
                       positive_cases[index].name);
        report_test(label, passed,
                    passed ? NULL : "the positive case did not admit or read");
    }
    for (index = 0U;
         index < sizeof(negative_cases) / sizeof(negative_cases[0]);
         ++index) {
        char label[256];
        bool passed = run_negative(root, &negative_cases[index]);

        (void)snprintf(label, sizeof(label),
                       "matrix %s is in-bounds and fails only the magic",
                       negative_cases[index].name);
        report_test(label, passed,
                    passed ? NULL : "the control was refused, out of track, "
                                    "served nothing or found the magic");
    }
    if (!quiet || failures != 0U) {
        printf("1..%u\n", test_number);
    }
    return failures == 0U && test_number != 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
