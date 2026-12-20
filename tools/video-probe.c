/* A bounded, derived-only video probe: the same machine the shipped core uses,
 * with the observation block enabled after a cold reset. It reports the first
 * video-enable event and the first non-uniform frame with guest attempt and PC,
 * or the budget outcome. It never prints a register word, a halfword, a pixel
 * or a hash. */
#define _POSIX_C_SOURCE 200809L

#include "ovadrive_media.h"
#include "ovadrive_sha256.h"
#include "pcfx_machine.h"
#include "pcfx_video.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef OVADRIVE_TEST_FIRMWARE_SHA256
/* Mednafen PC-FX documentation, Firmware/BIOS, version 1.00. */
#define FIRMWARE_SHA256 "4b44ccf5d84cc83daa2e6a2bee00fdafa14eb58bdf5859e96d8861a891675417"
#else
#define FIRMWARE_SHA256 OVADRIVE_TEST_FIRMWARE_SHA256
#endif

#define MAX_ATTEMPTS UINT32_C(200000000)
#define MAX_RUN_MS UINT32_C(120000)
#define WATCHDOG_SECONDS 130U

/* The frame-sampled layer modes take their samples at these completed-frame
 * counters and stop once the last sample is taken, so the record's attempt
 * count is host-independent. */
#define LAYER_SAMPLE_COUNT 4U
#define LAYER_STOP_FRAME UINT64_C(300)
/* Distinct pixel values are counted up to this cap; the cap itself means "at
 * least this many". */
#define LAYER_DISTINCT_CAP 64U

enum exit_status {
    EXIT_REACHED = 0,
    EXIT_REFUSED = 1,
    EXIT_WRONG_RESULT = 2,
    EXIT_GUEST_STOP = 3,
    EXIT_BUDGET = 4,
    EXIT_HOST_ERROR = 5
};

struct run_spec {
    uint32_t attempts;
    uint32_t milliseconds;
};

/* The one FIPS 180-4 implementation lives in src/ovadrive_sha256.c. */
static bool firmware_identity_matches(const uint8_t bytes[PCFX_ROM_SIZE])
{
    char digest[65];

    ovadrive_sha256(bytes, (size_t)PCFX_ROM_SIZE, digest);
    return ovadrive_sha256_hex_equals(digest, FIRMWARE_SHA256);
}

/* Read at most one ROM plus one byte. Hash the owned snapshot even when the
 * file changes after open. The machine borrows only the verified snapshot. */
static const char *read_firmware(const char *path, uint8_t bytes[PCFX_ROM_SIZE])
{
    struct stat info;
    size_t offset = 0;
    uint8_t extra_byte;
    const char *refusal = NULL;
    int fd = open(path, O_RDONLY | O_NONBLOCK);

    if (fd < 0) {
        return errno == ENOENT ? "missing" : "unreadable";
    }
    if (fstat(fd, &info) != 0) {
        refusal = "unreadable";
    } else if (!S_ISREG(info.st_mode)) {
        refusal = "not-regular";
    } else if (info.st_size > (off_t)PCFX_ROM_SIZE) {
        refusal = "oversized";
    } else if (info.st_size < (off_t)PCFX_ROM_SIZE) {
        refusal = "short";
    } else {
        while (offset < PCFX_ROM_SIZE) {
            ssize_t count = read(fd, bytes + offset, PCFX_ROM_SIZE - offset);
            if (count <= 0) {
                refusal = count == 0 ? "short" : "unreadable";
                break;
            }
            offset += (size_t)count;
        }
        if (refusal == NULL) {
            ssize_t count = read(fd, &extra_byte, 1U);
            if (count != 0) {
                refusal = count > 0 ? "oversized" : "unreadable";
            }
        }
    }
    (void)close(fd);
    return refusal;
}

static bool parse_u32(const char *input, uint32_t *value)
{
    char *end;
    uintmax_t parsed;
    int base = 10;
    if (input[0] < '0' || input[0] > '9') {
        return false;
    }
    if (input[0] == '0' && (input[1] == 'x' || input[1] == 'X')) {
        base = 16;
    }
    errno = 0;
    parsed = strtoumax(input, &end, base);
    if (errno != 0 || *end != '\0' || parsed > UINT32_MAX) {
        return false;
    }
    *value = (uint32_t)parsed;
    return true;
}

static bool parse_run(char *const args[], struct run_spec *spec)
{
    return parse_u32(args[0], &spec->attempts) &&
           spec->attempts > 0 && spec->attempts <= MAX_ATTEMPTS &&
           parse_u32(args[1], &spec->milliseconds) &&
           spec->milliseconds > 0 && spec->milliseconds <= MAX_RUN_MS;
}

static const char *fault_name(enum pcfx_fault_cause cause)
{
    switch (cause) {
    case PCFX_FAULT_UNALIGNED_FETCH: return "unaligned-fetch";
    case PCFX_FAULT_UNMAPPED_FETCH: return "unmapped-fetch";
    case PCFX_FAULT_UNSUPPORTED_OPCODE: return "unsupported-opcode";
    case PCFX_FAULT_UNMAPPED_STORE: return "unmapped-store";
    case PCFX_FAULT_ZERO_DIVIDE: return "zero-divide";
    case PCFX_FAULT_UNMAPPED_LOAD: return "unmapped-load";
    case PCFX_FAULT_UNMAPPED_IO: return "unmapped-io";
    case PCFX_FAULT_HALT_WITHOUT_WAKE: return "halt-no-wake";
    case PCFX_FAULT_NONE: return "none";
    }
    return "unknown";
}

/* One typed, path-free stop line. Every cause past a successful fetch has an
 * opcode; the KING register and drive command are the only extra guest values
 * the standing approval lets a stop name. */
static void print_guest_stop(const struct pcfx_stop *stop, uint32_t attempts)
{
    if (stop->cause != PCFX_FAULT_UNALIGNED_FETCH &&
        stop->cause != PCFX_FAULT_UNMAPPED_FETCH) {
        printf("outcome=guest-stop fault=%s pc=0x%08" PRIx32
               " address=0x%08" PRIx32 " opcode=0x%02x",
               fault_name(stop->cause), stop->pc, stop->address,
               (unsigned)stop->opcode);
        if (stop->has_king_register) {
            printf(" register=0x%02x", (unsigned)stop->king_register);
        }
        if (stop->has_drive_refusal) {
            printf(" drive-command=0x%02x atn=%d",
                   (unsigned)stop->drive_command,
                   (int)stop->drive_atn);
        }
        printf(" attempts=%" PRIu32 "\n", attempts);
    } else if (stop->has_address) {
        printf("outcome=guest-stop fault=%s pc=0x%08" PRIx32
               " address=0x%08" PRIx32 " attempts=%" PRIu32 "\n",
               fault_name(stop->cause), stop->pc, stop->address,
               attempts);
    } else {
        printf("outcome=guest-stop fault=%s pc=0x%08" PRIx32
               " attempts=%" PRIu32 "\n",
               fault_name(stop->cause), stop->pc, attempts);
    }
}

/* The first set layer in the fixed reporting order. */
static const char *layer_name(uint32_t layers)
{
    static const char *const names[7] = {
        "vdc-a", "vdc-b", "bg0", "bg1", "bg2", "bg3", "rainbow"
    };
    for (unsigned i = 0U; i < 7U; ++i) {
        if ((layers & (UINT32_C(1) << i)) != 0U) {
            return names[i];
        }
    }
    return "none";
}

static void print_counts(const struct pcfx_video_observation *observation)
{
    printf("counts=vdc-a=%" PRIu32 "/%" PRIu32
           " vdc-b=%" PRIu32 "/%" PRIu32,
           observation->vdc_nonzero[0], observation->vdc_distinct[0],
           observation->vdc_nonzero[1], observation->vdc_distinct[1]);
    for (unsigned n = 0U; n < 4U; ++n) {
        printf(" bg%u=%" PRIu32 "/%" PRIu32, n, observation->bg_nonzero[n],
               observation->bg_distinct[n]);
    }
    printf(" rainbow=%" PRIu32 "/%" PRIu32 "\n",
           observation->rainbow_nonzero, observation->rainbow_distinct);
}

static void print_layers(const struct pcfx_video_observation *observation)
{
    printf("layers=vdc-a=%u vdc-b=%u", observation->vdc_enabled[0] ? 1U : 0U,
           observation->vdc_enabled[1] ? 1U : 0U);
    for (unsigned n = 0U; n < 4U; ++n) {
        printf(" bg%u=%u", n, observation->bg_enabled[n] ? 1U : 0U);
    }
    printf(" rainbow=%u\n", observation->rainbow_layer_enable ? 1U : 0U);
}

static void print_vce(const struct pcfx_video_observation *observation)
{
    printf("vce=vdc-bg=%u vdc-spr=%u\n",
           observation->vce_vdc_bg_enable ? 1U : 0U,
           observation->vce_vdc_spr_enable ? 1U : 0U);
}

/* ---- Frame-sampled layer modes --------------------------------------- */

struct layer_sample {
    uint64_t frame;
    uint32_t nonblack;
    uint32_t distinct_capped;
    bool differs_from_masked;
    bool stable;
};

struct layer_record {
    const char *media;
    bool visible_seen;
    uint64_t first_visible_frame;
    bool masked_uniform;
    const char *vram_layer;
    struct layer_sample samples[LAYER_SAMPLE_COUNT];
    uint32_t attempts;
    bool bram_written;
    bool bram_applicable;
};

static bool backup_blank(const struct pcfx_machine *machine)
{
    for (uint32_t index = 0U; index < PCFX_BACKUP_SIZE; ++index) {
        if (machine->backup_internal[index] != 0U ||
            machine->backup_external[index] != 0U) {
            return false;
        }
    }
    return true;
}

static bool frame_uniform(const uint32_t *pixels, size_t count)
{
    for (size_t index = 1U; index < count; ++index) {
        if (pixels[index] != pixels[0]) {
            return false;
        }
    }
    return true;
}

static uint32_t frame_nonblack(const uint32_t *pixels, size_t count)
{
    uint32_t nonblack = 0U;

    for (size_t index = 0U; index < count; ++index) {
        if (pixels[index] != 0U) {
            ++nonblack;
        }
    }
    return nonblack;
}

/* Counts distinct XRGB8888 words up to the cap. The values are compared, never
 * printed, so no pixel enters the record. */
static uint32_t frame_distinct_capped(const uint32_t *pixels, size_t count)
{
    uint32_t seen[LAYER_DISTINCT_CAP];
    uint32_t distinct = 0U;

    for (size_t index = 0U; index < count; ++index) {
        uint32_t value = pixels[index];
        uint32_t slot = 0U;
        while (slot < distinct && seen[slot] != value) {
            ++slot;
        }
        if (slot == distinct) {
            if (distinct == LAYER_DISTINCT_CAP) {
                return LAYER_DISTINCT_CAP;
            }
            seen[distinct] = value;
            ++distinct;
        }
    }
    return distinct;
}

/* The stable predicate over the rolling previous frame. The planted control
 * forces pixel 0 to differ from the current frame immediately before the
 * comparison, so every sample must report stable=0 regardless of the fixture;
 * it exists only in a test build. */
static bool layer_frames_stable(uint32_t *previous,
                                const uint32_t *current,
                                size_t count)
{
#ifdef OVADRIVE_TEST_MUTATE_FRAME
    if (count != 0U) {
        previous[0] = current[0] ^ UINT32_C(1);
    }
#endif
    return pcfx_video_frame_stable(previous, current, count);
}

static int layer_sample_index(uint64_t counter)
{
    static const uint64_t frames[LAYER_SAMPLE_COUNT] = {
        UINT64_C(8), UINT64_C(60), UINT64_C(120), UINT64_C(300)
    };

    for (unsigned index = 0U; index < LAYER_SAMPLE_COUNT; ++index) {
        if (frames[index] == counter) {
            return (int)index;
        }
    }
    return -1;
}

static const char *visible_layer_name(const struct layer_record *record)
{
    if (!record->visible_seen) {
        return "none";
    }
    return record->masked_uniform ? "king-bg0" : "mixed";
}

/* The tracked record: counts, layer names, frame numbers, booleans, attempts
 * and PCs only. No path, pixel, palette word, digest or hash is printed. */
static void print_layer_record(const struct layer_record *record,
                               const struct pcfx_machine *machine)
{
    printf("probe=layer\n");
    printf("media=%s\n", record->media);
    if (record->visible_seen) {
        printf("first_visible_frame=%" PRIu64 "\n",
               record->first_visible_frame);
    } else {
        printf("first_visible_frame=none\n");
    }
    printf("visible_layer=%s\n", visible_layer_name(record));
    printf("vram_first_nonuniform_layer=%s\n", record->vram_layer);
    for (unsigned index = 0U; index < LAYER_SAMPLE_COUNT; ++index) {
        const struct layer_sample *sample = &record->samples[index];
        printf("frame=%" PRIu64 " nonblack=%" PRIu32
               " distinct_capped=%" PRIu32 " differs_from_masked=%u"
               " stable=%u\n",
               sample->frame, sample->nonblack, sample->distinct_capped,
               sample->differs_from_masked ? 1U : 0U,
               sample->stable ? 1U : 0U);
    }
    print_counts(&machine->video_observation);
    print_layers(&machine->video_observation);
    printf("bram=%s bram_written=%u bram_outcome=%s\n",
           record->bram_written ? "written" : "blank",
           record->bram_written ? 1U : 0U,
           record->bram_applicable ? "accepted" : "not-applicable");
    printf("outcome=reached\n");
    printf("attempts=%" PRIu32 "\n", record->attempts);
}

/* Steps two cold-booted machines in lockstep, one step each per attempt. The
 * unmasked machine supplies the visible frame; the BG0-masked machine is the
 * backdrop oracle. The run stops once the frame-300 sample is taken. Both
 * callers reset each machine immediately before this call, so the backup arrays
 * are zero at entry. */
static int run_layer_pair(struct pcfx_machine *unmasked,
                          struct pcfx_machine *masked,
                          const struct run_spec *spec,
                          const char *media_name,
                          bool bram_applicable)
{
    struct timespec start;
    struct layer_record record;
    uint32_t *frame_unmasked = NULL;
    uint32_t *frame_masked = NULL;
    uint32_t *previous = NULL;
    size_t pixel_count = 0U;
    uint64_t last_counter = 0U;
    bool have_previous = false;
    bool reached = false;
    bool runtime_limit = false;
    uint32_t attempts = 0U;
    int status = EXIT_REACHED;

    memset(&record, 0, sizeof(record));
    record.media = media_name;
    record.bram_applicable = bram_applicable;
    frame_unmasked = malloc(PCFX_VIDEO_FRAME_MAX_PIXELS *
                            sizeof(*frame_unmasked));
    frame_masked = malloc(PCFX_VIDEO_FRAME_MAX_PIXELS *
                          sizeof(*frame_masked));
    previous = malloc(PCFX_VIDEO_FRAME_MAX_PIXELS * sizeof(*previous));
    if (frame_unmasked == NULL || frame_masked == NULL || previous == NULL) {
        puts("outcome=host-error reason=allocation");
        status = EXIT_HOST_ERROR;
        goto done;
    }
    if (clock_gettime(CLOCK_MONOTONIC, &start) != 0) {
        puts("outcome=host-error reason=clock");
        status = EXIT_HOST_ERROR;
        goto done;
    }

    while (attempts < spec->attempts) {
        struct timespec now;
        int64_t elapsed_ns;
        enum pcfx_step_result step_unmasked;
        enum pcfx_step_result step_masked;
        struct pcfx_video_frame_view view_unmasked;
        struct pcfx_video_frame_view view_masked;
        int sample;

        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            puts("outcome=host-error reason=clock");
            status = EXIT_HOST_ERROR;
            goto done;
        }
        elapsed_ns =
            ((int64_t)now.tv_sec - (int64_t)start.tv_sec) * INT64_C(1000000000) +
            ((int64_t)now.tv_nsec - (int64_t)start.tv_nsec);
        if (elapsed_ns >= (int64_t)spec->milliseconds * INT64_C(1000000)) {
            runtime_limit = true;
            break;
        }
        ++attempts;
        step_unmasked = pcfx_machine_step(unmasked);
        step_masked = pcfx_machine_step(masked);
        if (step_unmasked != PCFX_STEP_OK || step_masked != PCFX_STEP_OK) {
            print_guest_stop(step_unmasked != PCFX_STEP_OK ? &unmasked->stop
                                                           : &masked->stop,
                             attempts);
            status = EXIT_GUEST_STOP;
            goto done;
        }
        /* The attribution compares the two machines' frames, so the frame
         * counters must advance together. A composition-path change that let
         * the host-only BG0 mask alter timing would otherwise compare
         * mismatched frames and could report a wrong visible layer with exit
         * 0; fail closed instead. */
        if (masked->video_frame.counter != unmasked->video_frame.counter) {
            puts("outcome=host-error reason=lockstep");
            status = EXIT_HOST_ERROR;
            goto done;
        }
        if (unmasked->video_frame.counter == last_counter) {
            continue;
        }
        last_counter = unmasked->video_frame.counter;
        if (!pcfx_machine_capture_frame(unmasked, frame_unmasked,
                                        PCFX_VIDEO_FRAME_MAX_PIXELS,
                                        &view_unmasked) ||
            !pcfx_machine_capture_frame(masked, frame_masked,
                                        PCFX_VIDEO_FRAME_MAX_PIXELS,
                                        &view_masked) ||
            view_unmasked.pixel_count != view_masked.pixel_count ||
            view_unmasked.pixel_count == 0U) {
            puts("outcome=host-error reason=frame");
            status = EXIT_HOST_ERROR;
            goto done;
        }
        pixel_count = view_unmasked.pixel_count;
        if (!record.visible_seen &&
            memcmp(frame_unmasked, frame_masked,
                   pixel_count * sizeof(frame_unmasked[0])) != 0) {
            record.visible_seen = true;
            record.first_visible_frame = last_counter;
            record.masked_uniform = frame_uniform(frame_masked, pixel_count);
        }
        sample = layer_sample_index(last_counter);
        if (sample >= 0) {
            struct layer_sample *entry = &record.samples[sample];
            entry->frame = last_counter;
            entry->nonblack = frame_nonblack(frame_unmasked, pixel_count);
            entry->distinct_capped =
                frame_distinct_capped(frame_unmasked, pixel_count);
            entry->differs_from_masked =
                memcmp(frame_unmasked, frame_masked,
                       pixel_count * sizeof(frame_unmasked[0])) != 0;
            entry->stable = have_previous &&
                            layer_frames_stable(previous, frame_unmasked,
                                                pixel_count);
        }
        if (last_counter >= LAYER_STOP_FRAME) {
            reached = true;
            break;
        }
        memcpy(previous, frame_unmasked, pixel_count * sizeof(previous[0]));
        have_previous = true;
    }

    if (!reached) {
        record.bram_written = !backup_blank(unmasked);
        printf("bram=%s bram_written=%u bram_outcome=rejected\n",
               record.bram_written ? "written" : "blank",
               record.bram_written ? 1U : 0U);
        printf("outcome=budget-exhausted limit=%s pc=0x%08" PRIx32
               " attempts=%" PRIu32 "\n",
               runtime_limit ? "runtime" : "attempts", unmasked->pc, attempts);
        status = EXIT_BUDGET;
        goto done;
    }

    record.attempts = attempts;
    record.vram_layer = unmasked->video_observation.nonuniform_seen
                            ? layer_name(
                                  unmasked->video_observation.nonuniform_layers)
                            : "none";
    record.bram_written = !backup_blank(unmasked);
    print_layer_record(&record, unmasked);

done:
    free(previous);
    free(frame_masked);
    free(frame_unmasked);
    return status;
}

static int run_layer_ovb(const char *container, const struct run_spec *spec)
{
    struct ovadrive_media media;
    struct pcfx_machine *unmasked;
    struct pcfx_machine *masked;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    int status;

    memset(&media, 0, sizeof(media));
    media.view.fd = -1;
    if (!ovadrive_media_open_ovb(container, &media, &reason)) {
        printf("outcome=rejected-admission reason=%s\n",
               pcfx_disc_refusal_token(reason));
        return EXIT_REFUSED;
    }
    unmasked = malloc(sizeof(*unmasked));
    masked = malloc(sizeof(*masked));
    if (unmasked == NULL || masked == NULL) {
        puts("outcome=host-error reason=allocation");
        free(masked);
        free(unmasked);
        ovadrive_media_close(&media);
        return EXIT_HOST_ERROR;
    }
    if (!pcfx_machine_reset(unmasked, media.loader, media.loader_size) ||
        !pcfx_machine_reset(masked, media.loader, media.loader_size)) {
        puts("outcome=host-error reason=setup");
        status = EXIT_HOST_ERROR;
    } else {
        unmasked->video_frame.enabled = true;
        masked->video_frame.enabled = true;
        if (!pcfx_machine_load_disc(unmasked, &media.view) ||
            !pcfx_machine_load_disc(masked, &media.view)) {
            puts("outcome=host-error reason=disc");
            status = EXIT_HOST_ERROR;
        } else {
            masked->video_frame.bg0_masked = true;
            unmasked->video_observation.enabled = true;
            status = run_layer_pair(unmasked, masked, spec, "authored-ovb",
                                    false);
        }
    }
    free(masked);
    free(unmasked);
    ovadrive_media_close(&media);
    return status;
}

static int run_layer_run(const uint8_t *bytes, const struct run_spec *spec,
                         const char *disc_path)
{
    struct ovadrive_media media;
    struct pcfx_machine *unmasked;
    struct pcfx_machine *masked;
    bool have_disc = disc_path != NULL;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    int status;

    memset(&media, 0, sizeof(media));
    media.view.fd = -1;
    if (have_disc && !ovadrive_media_open(disc_path, &media, &reason)) {
        printf("outcome=rejected-admission reason=%s\n",
               pcfx_disc_refusal_token(reason));
        return EXIT_REFUSED;
    }
    unmasked = malloc(sizeof(*unmasked));
    masked = malloc(sizeof(*masked));
    if (unmasked == NULL || masked == NULL) {
        puts("outcome=host-error reason=allocation");
        free(masked);
        free(unmasked);
        ovadrive_media_close(&media);
        return EXIT_HOST_ERROR;
    }
    if (!pcfx_machine_reset(unmasked, bytes, PCFX_ROM_SIZE) ||
        !pcfx_machine_reset(masked, bytes, PCFX_ROM_SIZE)) {
        puts("outcome=host-error reason=setup");
        status = EXIT_HOST_ERROR;
    } else {
        unmasked->video_frame.enabled = true;
        masked->video_frame.enabled = true;
        if (!pcfx_machine_load_disc(unmasked,
                                    have_disc ? &media.view : NULL) ||
            !pcfx_machine_load_disc(masked,
                                    have_disc ? &media.view : NULL)) {
            puts("outcome=host-error reason=disc");
            status = EXIT_HOST_ERROR;
        } else {
            masked->video_frame.bg0_masked = true;
            unmasked->video_observation.enabled = true;
            status = run_layer_pair(unmasked, masked, spec,
                                    have_disc ? "present" : "absent", true);
        }
    }
    free(masked);
    free(unmasked);
    ovadrive_media_close(&media);
    return status;
}

static int run_probe(struct pcfx_machine *machine, const uint8_t *bytes,
                     const struct run_spec *spec)
{
    struct timespec start;
    uint32_t attempts = 0;
    const char *limit = "attempts";
    bool enable_reported = false;

    if (clock_gettime(CLOCK_MONOTONIC, &start) != 0 ||
        !pcfx_machine_reset(machine, bytes, PCFX_ROM_SIZE)) {
        puts("outcome=host-error reason=setup");
        return EXIT_HOST_ERROR;
    }
    machine->video_observation.enabled = true;
    while (attempts < spec->attempts) {
        struct timespec now;
        int64_t elapsed_ns;
        const struct pcfx_video_observation *observation =
            &machine->video_observation;
        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            puts("outcome=host-error reason=clock");
            return EXIT_HOST_ERROR;
        }
        elapsed_ns =
            ((int64_t)now.tv_sec - (int64_t)start.tv_sec) * INT64_C(1000000000) +
            ((int64_t)now.tv_nsec - (int64_t)start.tv_nsec);
        if (elapsed_ns >= (int64_t)spec->milliseconds * INT64_C(1000000)) {
            limit = "runtime";
            break;
        }
        machine->video_observation.attempt = attempts + 1U;
        ++attempts;
        if (pcfx_machine_step(machine) != PCFX_STEP_OK) {
            print_guest_stop(&machine->stop, attempts);
            return EXIT_GUEST_STOP;
        }
        if (observation->enable_seen && !enable_reported) {
            printf("event=video-enable attempt=%" PRIu32 " pc=0x%08" PRIx32
                   " layer=%s\n",
                   observation->enable_attempt, observation->enable_pc,
                   layer_name(observation->enable_layers));
            enable_reported = true;
        }
        if (observation->nonuniform_seen) {
            /* The predicate scans all retained VRAM gated only by the display
             * enable bits; it does not consult the active display window. The
             * record is therefore named for what it measures: non-uniform VRAM,
             * an upper bound on when content could have become visible. */
            printf("frame=non-uniform-vram attempt=%" PRIu32 " pc=0x%08" PRIx32
                   " layer=%s\n",
                   observation->nonuniform_attempt,
                   observation->nonuniform_pc,
                   layer_name(observation->nonuniform_layers));
            print_counts(observation);
            print_layers(observation);
            print_vce(observation);
            printf("outcome=reached layer=%s\n",
                   layer_name(observation->nonuniform_layers));
            return EXIT_REACHED;
        }
    }
    print_counts(&machine->video_observation);
    print_layers(&machine->video_observation);
    print_vce(&machine->video_observation);
    printf("outcome=budget-exhausted limit=%s pc=0x%08" PRIx32
           " attempts=%" PRIu32 "\n",
           limit, machine->pc, attempts);
    return EXIT_BUDGET;
}

/* The retail admission rung. It admits a cue through the shipped parser and
 * prints only a rung, an outcome, a sector count and a typed refusal token; it
 * never prints the argument, a path, a digest, a byte or a frame. No guest
 * runs here, so the mode needs no BIOS. */
static int run_retail_admit(const char *path)
{
    struct ovadrive_media media;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    int status = EXIT_REACHED;

    memset(&media, 0, sizeof(media));
    media.view.fd = -1;
    if (ovadrive_media_open(path, &media, &reason)) {
        printf("probe=retail\n");
        printf("rung=loads\n");
        printf("outcome=admitted\n");
        printf("sectors=%" PRIu32 "\n", media.view.sector_count);
    } else {
        printf("probe=retail\n");
        printf("rung=none\n");
        printf("outcome=rejected-admission\n");
        printf("refusal=%s\n", pcfx_disc_refusal_token(reason));
        status = EXIT_REFUSED;
    }
    ovadrive_media_close(&media);
    return status;
}

static void watchdog(int signal_number)
{
    (void)signal_number;
    /* Keep the hard deadline effective even if an output FD is blocked. */
    _Exit(EXIT_BUDGET);
}

int main(int argc, char **argv)
{
    struct run_spec spec = {0};
    struct sigaction action = {.sa_handler = watchdog};
    bool qualify = argc == 3 && strcmp(argv[1], "--qualify") == 0;
    bool run = argc == 5 && strcmp(argv[1], "--run") == 0 &&
               parse_run(argv + 3, &spec);
    bool layer_ovb = argc == 5 && strcmp(argv[1], "--layer-ovb") == 0 &&
                     parse_run(argv + 3, &spec);
    bool retail_admit = argc == 3 && strcmp(argv[1], "--retail-admit") == 0;
    bool layer_run = false;
    const char *disc_path = NULL;
    uint8_t *bytes;
    const char *refusal;
    int status = EXIT_REACHED;

    if (argc == 5 && strcmp(argv[1], "--layer-run") == 0 &&
        parse_run(argv + 3, &spec)) {
        layer_run = true;
    } else if (argc == 7 && strcmp(argv[1], "--layer-run") == 0 &&
               parse_run(argv + 3, &spec) && strcmp(argv[5], "--disc") == 0) {
        layer_run = true;
        disc_path = argv[6];
    }

    if (!qualify && !run && !layer_ovb && !layer_run && !retail_admit) {
        puts("outcome=host-error reason=usage");
        return EXIT_HOST_ERROR;
    }
    if (sigemptyset(&action.sa_mask) != 0 ||
        sigaction(SIGALRM, &action, NULL) != 0) {
        puts("outcome=host-error reason=watchdog");
        return EXIT_HOST_ERROR;
    }
    (void)alarm(WATCHDOG_SECONDS);

    if (layer_ovb) {
        status = run_layer_ovb(argv[2], &spec);
        goto flush;
    }

    if (retail_admit) {
        status = run_retail_admit(argv[2]);
        goto flush;
    }

    bytes = malloc(PCFX_ROM_SIZE);
    if (bytes == NULL) {
        puts("outcome=host-error reason=allocation");
        return EXIT_HOST_ERROR;
    }
    refusal = read_firmware(argv[2], bytes);
    if (refusal == NULL && !firmware_identity_matches(bytes)) {
        refusal = "wrong-identity";
    }

    if (refusal != NULL) {
        printf("outcome=rejected-admission reason=%s\n", refusal);
        status = EXIT_REFUSED;
    } else if (qualify) {
        puts("outcome=qualified size=1048576");
    } else if (layer_run) {
        status = run_layer_run(bytes, &spec, disc_path);
    } else {
        struct pcfx_machine *machine = malloc(sizeof(*machine));
        if (machine == NULL) {
            puts("outcome=host-error reason=allocation");
            status = EXIT_HOST_ERROR;
        } else {
            status = run_probe(machine, bytes, &spec);
            free(machine);
        }
    }

    free(bytes);
flush:
    if (fflush(stdout) == EOF) {
        return EXIT_HOST_ERROR;
    }
    return status;
}
