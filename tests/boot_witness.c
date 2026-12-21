/* Machine witness for the authored OVABOOT1 disc.
 *
 * The container is generated into scratch by tools/make-ovaboot1.c and passed
 * with --container. The witness opens it through ovadrive_media_open_ovb,
 * resets a heap machine with the 1 MiB loader ROM, loads the disc view, and
 * steps until the loader's BG0 first scene is composed. The loader reaches the
 * drive only through the KING ports: TEST UNIT READY, READ HEADER, then one
 * READ(6) plus one 0x0B DMA start per sector for LBA 0, 1 and 2.
 *
 * The hard gate: two cold boots agree on the drive counters, the DMA'd KING
 * bytes and the composed frame; a drive-removal run differs; a MODE1/2048 cue
 * is refused; the existing no-disc behavior is unchanged. */

#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
/* Darwin declares mkdtemp in <unistd.h> only for the full Darwin namespace;
 * a strict -std=c11 build needs this before the headers. */
#define _DARWIN_C_SOURCE 1
#endif

#include "authored_seam_fixture.h"
#include "ovadrive_media.h"
#include "ovadrive_portability.h"
#include "pcfx_disc.h"
#include "pcfx_machine.h"

#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define STEP_BUDGET 800000U
#define KING_DISC_BASE UINT16_C(0x1000)
#define SECTORS_READ 3U
#define PROGRAM_SECTORS 2U

static unsigned test_number;
static unsigned failures;
static bool quiet;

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

static bool pread_exact(int fd, uint8_t *buffer, size_t size, uint64_t offset)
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

static uint32_t get_le32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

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

/* The 2048 user bytes of one sector of the raw image, read through the
 * container descriptor at the adapter's image offset. */
static bool read_raw_sector(const struct pcfx_disc_view *view,
                            unsigned lba,
                            uint8_t raw[PCFX_DISC_SECTOR_SIZE])
{
    uint64_t offset = view->image_offset +
                      (uint64_t)lba * PCFX_DISC_SECTOR_SIZE;
    return pread_exact(view->fd, raw, PCFX_DISC_SECTOR_SIZE, offset);
}

static uint16_t king_halfword(const uint8_t *raw, unsigned index)
{
    const uint8_t *user = raw + 16U;
    return (uint16_t)(user[index * 2U] |
                      ((uint16_t)user[index * 2U + 1U] << 8));
}

/* Runs one cold boot of the loader with the given disc view (NULL for no
 * disc), returning the composed frame. */
static bool run_boot(const struct ovadrive_media *media,
                     const struct pcfx_disc_view *view,
                     struct pcfx_machine *machine,
                     uint32_t *pixels,
                     struct pcfx_video_frame_view *frame_view)
{
    unsigned step;

    if (!pcfx_machine_reset(machine, media->loader, media->loader_size)) {
        return false;
    }
    machine->video_frame.enabled = true;
    if (!pcfx_machine_load_disc(machine, view)) {
        return false;
    }
    for (step = 0U; step < STEP_BUDGET; ++step) {
        if (pcfx_machine_step(machine) != PCFX_STEP_OK) {
            return false;
        }
        if (machine->video_frame.valid) {
            break;
        }
    }
    if (!machine->video_frame.valid) {
        return false;
    }
    return pcfx_machine_capture_frame(machine, pixels,
                                      PCFX_VIDEO_FRAME_MAX_PIXELS,
                                      frame_view);
}

static bool frames_equal(const uint32_t *left, const uint32_t *right,
                         size_t count)
{
    return memcmp(left, right, count * sizeof(uint32_t)) == 0;
}

/* Builds the direct authored seam frame: the same draw sequence without any
 * disc, so the boot frame can be compared to a known-good first scene. */
static bool build_seam_frame(uint32_t *pixels,
                             struct pcfx_video_frame_view *view)
{
    uint8_t *rom = (uint8_t *)calloc(AUTHORED_SEAM_ROM_SIZE, 1U);
    struct pcfx_machine *machine =
        (struct pcfx_machine *)calloc(1U, sizeof(struct pcfx_machine));
    bool ok = false;
    unsigned step;

    if (rom == NULL || machine == NULL ||
        !authored_seam_fixture_build(rom, 0U) ||
        !pcfx_machine_reset(machine, rom, AUTHORED_SEAM_ROM_SIZE)) {
        free(machine);
        free(rom);
        return false;
    }
    machine->video_frame.enabled = true;
    for (step = 0U; step < STEP_BUDGET; ++step) {
        if (pcfx_machine_step(machine) != PCFX_STEP_OK) {
            break;
        }
        if (machine->video_frame.valid) {
            ok = pcfx_machine_capture_frame(machine, pixels,
                                            PCFX_VIDEO_FRAME_MAX_PIXELS, view);
            break;
        }
    }
    free(machine);
    free(rom);
    return ok;
}

static void test_container_split(const struct ovadrive_media *media)
{
    bool passed = media->loader != NULL &&
                  media->loader_size == PCFX_ROM_SIZE &&
                  media->view.present &&
                  media->view.mode == 1U &&
                  media->view.index01_file_sector == 0U &&
                  media->view.image_offset ==
                      (uint64_t)16U + PCFX_ROM_SIZE &&
                  media->view.sector_count == 4U &&
                  media->view.image_size ==
                      (uint64_t)4U * PCFX_DISC_SECTOR_SIZE;

    report_test("the OVABOOT1 container splits into a loader and a 2352 image",
                passed, "loader, offset, mode or sector count differs");
}

static void test_container_view_reads_program(const struct ovadrive_media *media)
{
    uint8_t out[PCFX_DISC_USER_SIZE];
    uint8_t raw[PCFX_DISC_SECTOR_SIZE];
    bool passed = read_raw_sector(&media->view, 2U, raw) &&
                  pcfx_disc_read_logical_sector(&media->view, 2U, out) &&
                  memcmp(out, raw + 16U, PCFX_DISC_USER_SIZE) == 0;

    report_test("the container view reads LBA 2 program bytes directly", passed,
                "the container view's offset or sector count is wrong");
}

static void test_generated_sector(const struct ovadrive_media *media)
{
    uint8_t raw0[PCFX_DISC_SECTOR_SIZE];
    uint8_t raw1[PCFX_DISC_SECTOR_SIZE];
    uint32_t edc0;
    uint32_t edc1;
    bool passed;

    passed = read_raw_sector(&media->view, 0U, raw0) &&
             read_raw_sector(&media->view, 1U, raw1);
    if (passed) {
        edc0 = edc_compute(raw0, 2064U);
        edc1 = edc_compute(raw1, 2064U);
        passed = raw0[0] == 0U && raw0[11] == 0U && raw0[15] == 1U &&
                 raw1[15] == 1U &&
                 edc0 != 0U && get_le32(raw0 + 2064U) == edc0 &&
                 edc1 != 0U && get_le32(raw1 + 2064U) == edc1 &&
                 memcmp(raw0 + 16U, "PC-FX:Hu_CD-ROM ", 16U) == 0 &&
                 get_le32(raw1 + 16U + 32U) == 2U &&
                 get_le32(raw1 + 16U + 36U) == PROGRAM_SECTORS &&
                 get_le32(raw1 + 16U + 40U) == UINT32_C(0x8000) &&
                 get_le32(raw1 + 16U + 44U) == UINT32_C(0x8000);
    }
    report_test("the generated sector has a valid EDC and the documented "
                "boot header", passed, "sync, mode, EDC or header differs");
}

static bool king_windows_match(const struct pcfx_machine *machine,
                               const struct pcfx_disc_view *view)
{
    unsigned lba;

    for (lba = 0U; lba < SECTORS_READ; ++lba) {
        uint8_t raw[PCFX_DISC_SECTOR_SIZE];
        unsigned index;
        if (!read_raw_sector(view, lba, raw)) {
            return false;
        }
        for (index = 0U; index < PCFX_DISC_USER_SIZE / 2U; ++index) {
            uint16_t expected = king_halfword(raw, index);
            if (machine->king_memory[0][KING_DISC_BASE +
                                       lba * (PCFX_DISC_USER_SIZE / 2U) +
                                       index] != expected) {
                return false;
            }
        }
    }
    return true;
}

static void test_first_boot(const struct ovadrive_media *media,
                            const uint32_t *seam_pixels,
                            const struct pcfx_video_frame_view *seam_view)
{
    struct pcfx_machine *machine =
        (struct pcfx_machine *)calloc(1U, sizeof(struct pcfx_machine));
    uint32_t *pixels =
        (uint32_t *)calloc(PCFX_VIDEO_FRAME_MAX_PIXELS, sizeof(uint32_t));
    struct pcfx_video_frame_view view;
    bool passed = false;

    memset(&view, 0, sizeof(view));
    if (machine != NULL && pixels != NULL &&
        run_boot(media, &media->view, machine, pixels, &view)) {
        passed = view.width == 512U && view.height == 480U &&
                 view.pixel_count == seam_view->pixel_count &&
                 frames_equal(pixels, seam_pixels, view.pixel_count) &&
                 machine->drive.sectors_served == SECTORS_READ &&
                 machine->drive.next_lba == SECTORS_READ &&
                 machine->drive.remaining_sectors == 0U &&
                 machine->drive.fifo_length == PCFX_DISC_USER_SIZE &&
                 machine->drive.fifo_position == PCFX_DISC_USER_SIZE &&
                 machine->king_dma_size == 0U &&
                 machine->king_dma_address ==
                     (uint32_t)KING_DISC_BASE +
                         SECTORS_READ * (PCFX_DISC_USER_SIZE / 2U) &&
                 !machine->king_dma_interrupt &&
                 king_windows_match(machine, &media->view);
    }
    report_test("one cold boot reaches the loader BG0 first scene at 512x480",
                passed, "frame, drive counters, DMA state or KING bytes differ");
    free(pixels);
    free(machine);
}

static void test_two_cold_boots(const struct ovadrive_media *media,
                                const struct pcfx_disc_view *view)
{
    struct pcfx_machine *first =
        (struct pcfx_machine *)calloc(1U, sizeof(struct pcfx_machine));
    struct pcfx_machine *second =
        (struct pcfx_machine *)calloc(1U, sizeof(struct pcfx_machine));
    uint32_t *first_pixels =
        (uint32_t *)calloc(PCFX_VIDEO_FRAME_MAX_PIXELS, sizeof(uint32_t));
    uint32_t *second_pixels =
        (uint32_t *)calloc(PCFX_VIDEO_FRAME_MAX_PIXELS, sizeof(uint32_t));
    struct pcfx_video_frame_view first_view;
    struct pcfx_video_frame_view second_view;
    bool passed = false;

    memset(&first_view, 0, sizeof(first_view));
    memset(&second_view, 0, sizeof(second_view));
    if (first != NULL && second != NULL && first_pixels != NULL &&
        second_pixels != NULL &&
        run_boot(media, view, first, first_pixels, &first_view) &&
        run_boot(media, view, second, second_pixels, &second_view)) {
        passed = first_view.width == second_view.width &&
                 first_view.height == second_view.height &&
                 first_view.pixel_count == second_view.pixel_count &&
                 frames_equal(first_pixels, second_pixels,
                              first_view.pixel_count) &&
                 first->drive.next_lba == second->drive.next_lba &&
                 first->drive.remaining_sectors ==
                     second->drive.remaining_sectors &&
                 first->drive.fifo_position == second->drive.fifo_position &&
                 first->drive.fifo_length == second->drive.fifo_length &&
                 first->drive.sectors_served == second->drive.sectors_served &&
                 first->king_dma_address == second->king_dma_address &&
                 first->king_dma_size == second->king_dma_size &&
                 memcmp(first->king_memory, second->king_memory,
                        sizeof(first->king_memory)) == 0;
    }
    report_test("two cold boots agree on sectors, KING bytes and frame", passed,
                "the two runs differ");
    free(second_pixels);
    free(first_pixels);
    free(second);
    free(first);
}

static void test_drive_removal(const struct ovadrive_media *media,
                               const uint32_t *seam_pixels,
                               const struct pcfx_video_frame_view *seam_view)
{
    struct pcfx_machine *machine =
        (struct pcfx_machine *)calloc(1U, sizeof(struct pcfx_machine));
    uint32_t *pixels =
        (uint32_t *)calloc(PCFX_VIDEO_FRAME_MAX_PIXELS, sizeof(uint32_t));
    struct pcfx_video_frame_view view;
    bool passed = false;

    memset(&view, 0, sizeof(view));
    if (machine != NULL && pixels != NULL &&
        run_boot(media, NULL, machine, pixels, &view)) {
        passed = view.pixel_count == seam_view->pixel_count &&
                 !frames_equal(pixels, seam_pixels, view.pixel_count) &&
                 machine->drive.sectors_served == 0U &&
                 machine->drive.next_lba == 0U &&
                 machine->drive.sense_key == 0x02U &&
                 machine->drive.sense_code == 0x0bU;
    }
    report_test("a drive-removal cold boot differs and keeps the no-disc sense",
                passed, "the removal run matched the disc run or lost the sense");
    free(pixels);
    free(machine);
}

static void test_mode_2048_refused(void)
{
    char dir[] = "/tmp/ovaboot1-cue-XXXXXX";
    char cue_path[sizeof(dir) + sizeof("/disc.cue")];
    FILE *cue;
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    bool passed = false;

    if (mkdtemp(dir) == NULL) {
        report_test("a MODE1/2048 cue is refused with a typed token", false,
                    "mkdtemp");
        return;
    }
    (void)snprintf(cue_path, sizeof(cue_path), "%s/disc.cue", dir);
    cue = fopen(cue_path, "wb");
    if (cue != NULL) {
        static const char text[] =
            "FILE \"disc.bin\" BINARY\n"
            "  TRACK 01 MODE1/2048\n"
            "    INDEX 01 00:00:00\n";
        bool wrote = fwrite(text, 1U, sizeof(text) - 1U, cue) ==
                     sizeof(text) - 1U;
        if (fclose(cue) != 0) {
            wrote = false;
        }
        if (wrote) {
            passed = !ovadrive_media_open(cue_path, &media, &reason) &&
                     reason == PCFX_DISC_REFUSED_MODE_2048 &&
                     strcmp(pcfx_disc_refusal_token(reason),
                            "disc-mode-2048") == 0;
        }
    }
    (void)unlink(cue_path);
    (void)rmdir(dir);
    report_test("a MODE1/2048 cue is refused with a typed token", passed,
                "the cue was admitted or the token differs");
}

int main(int argc, char **argv)
{
    const char *container = NULL;
    struct ovadrive_media media;
    uint32_t *seam_pixels;
    struct pcfx_video_frame_view seam_view;
    int index;

    for (index = 1; index < argc; ++index) {
        if (strcmp(argv[index], "--quiet") == 0) {
            quiet = true;
        } else if (strcmp(argv[index], "--container") == 0 &&
                   index + 1 < argc) {
            ++index;
            container = argv[index];
        } else {
            fprintf(stderr, "usage: %s --container PATH [--quiet]\n",
                    argv[0]);
            return 2;
        }
    }
    if (container == NULL) {
        fprintf(stderr, "boot_witness: --container is required\n");
        return 2;
    }
    memset(&media, 0, sizeof(media));
    media.view.fd = -1;
    if (!ovadrive_media_open_ovb(container, &media, NULL)) {
        report_test("the OVABOOT1 container opens", false, "open failed");
        printf("1..%u\n", test_number);
        return 1;
    }
    seam_pixels = (uint32_t *)calloc(PCFX_VIDEO_FRAME_MAX_PIXELS,
                                     sizeof(uint32_t));
    memset(&seam_view, 0, sizeof(seam_view));
    if (seam_pixels == NULL || !build_seam_frame(seam_pixels, &seam_view)) {
        report_test("the direct authored seam frame composes", false,
                    "seam frame");
    } else {
        test_container_split(&media);
        test_container_view_reads_program(&media);
        test_generated_sector(&media);
        test_first_boot(&media, seam_pixels, &seam_view);
        test_two_cold_boots(&media, &media.view);
        test_drive_removal(&media, seam_pixels, &seam_view);
    }
    test_mode_2048_refused();
    ovadrive_media_close(&media);
    free(seam_pixels);
    printf("1..%u\n", test_number);
    return failures == 0U ? 0 : 1;
}
