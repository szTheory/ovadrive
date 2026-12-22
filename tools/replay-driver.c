/* A bounded replay evidence driver: the shipped machine plus the shared media
 * adapter, run through either an authored OVABOOT1 container or a qualified
 * BIOS plus a cue, emitting one path-free evidence line.
 *
 * The driver never emits an axis or a rung. It reports what happened as raw
 * evidence only: admission, the boot-magic and header read, whether the guest
 * entered or returned from RAM, the completed-frame count, whether a completed
 * frame was non-uniform, the drive sectors served, the outcome and the attempt
 * count. On a guest stop it names only the typed fault, PC, opcode and the two
 * extra guest values the standing approval allows (a refused KING register and
 * a refused drive command with its ATN bit). The Python harness derives every
 * axis from this line.
 *
 * It never prints the argument, a path, a title, a digest or a raw stream.
 *
 * Exit status: 0 reached, 1 refused admission, 2 host error, 3 guest stop,
 * 4 budget exhausted, 5 admitted with a failed data read. */
#define _POSIX_C_SOURCE 200809L

#include "ovadrive_media.h"
#include "ovadrive_sha256.h"
#include "pcfx_disc.h"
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
#define MAX_FRAMES UINT32_C(10000)

/* The after-frame must be identical for this many consecutive composed frames
 * before a named input counts as a flip. */
#define INPUT_STABILITY_FRAMES 4U

#define HEADER_START_OFFSET 32U
#define HEADER_COUNT_OFFSET 36U

enum exit_status {
    EXIT_REACHED = 0,
    EXIT_REFUSED = 1,
    EXIT_HOST_ERROR = 2,
    EXIT_GUEST_STOP = 3,
    EXIT_BUDGET = 4,
    EXIT_DATA_READ_FAILED = 5
};

/* The pre-registered screen predicate, read once from a private config. The
 * values never leave this process except as a typed boolean and an exact
 * private frame count the harness compares and never prints. */
struct screen_predicate {
    bool present;
    uint32_t frame_min;
    uint32_t stable_min;
};

struct run_spec {
    uint32_t attempts;
    uint32_t milliseconds;
    uint32_t frames;
    struct screen_predicate predicate;
    /* NULL for a screen run; "no-disc" or "data-read-failed" for a baseline. */
    const char *baseline;
    /* A named controller input: 0 when absent. The token points at the static
     * pad table, so it stays valid for the run. */
    uint32_t input_frame;
    uint16_t input_buttons;
    const char *input_button;
};

/* The closed pad token set, in the reference's button order. Each mask is the
 * port-0 button bit the machine captures at the next scan latch. */
struct pad_token {
    const char *name;
    uint16_t mask;
};

static const struct pad_token pad_tokens[] = {
    {"up", UINT16_C(0x0001)},
    {"down", UINT16_C(0x0002)},
    {"left", UINT16_C(0x0004)},
    {"right", UINT16_C(0x0008)},
    {"i", UINT16_C(0x0800)},
    {"ii", UINT16_C(0x0400)},
    {"iii", UINT16_C(0x0200)},
    {"iv", UINT16_C(0x0040)},
    {"v", UINT16_C(0x0080)},
    {"vi", UINT16_C(0x0100)},
    {"run", UINT16_C(0x0020)},
    {"select", UINT16_C(0x0010)}
};

struct admission {
    bool admitted;
    bool data_read;
    bool magic_match;
    bool start_nonzero;
    bool count_in_range;
    const char *bucket;
    enum pcfx_disc_refusal reason;
};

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
    int flags = O_RDONLY | O_NONBLOCK;
#if defined(O_NOFOLLOW)
    /* Never follow a symlink to the BIOS: the read must be the named file. */
    flags |= O_NOFOLLOW;
#endif
    int fd = open(path, flags);

    if (fd < 0) {
        if (errno == ENOENT) {
            return "missing";
        }
        if (errno == ELOOP) {
            return "symlink";
        }
        return "unreadable";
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

    if (input == NULL || input[0] < '0' || input[0] > '9') {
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

/* Parse ``<button>@<frame>``: a token from the closed pad set and a positive
 * frame count inside the run. The stored token points at the static table. */
static bool parse_input(const char *input, struct run_spec *spec)
{
    char buffer[32];
    char *at;
    size_t length;
    size_t index;

    if (input == NULL) {
        return false;
    }
    length = strlen(input);
    if (length == 0U || length >= sizeof(buffer)) {
        return false;
    }
    memcpy(buffer, input, length + 1U);
    at = strchr(buffer, '@');
    if (at == NULL || at == buffer) {
        return false;
    }
    *at = '\0';
    for (index = 0U; index < sizeof(pad_tokens) / sizeof(pad_tokens[0]);
         ++index) {
        if (strcmp(buffer, pad_tokens[index].name) == 0) {
            spec->input_buttons = pad_tokens[index].mask;
            spec->input_button = pad_tokens[index].name;
            break;
        }
    }
    if (spec->input_button == NULL) {
        return false;
    }
    if (!parse_u32(at + 1, &spec->input_frame) || spec->input_frame == 0U ||
        spec->input_frame > MAX_FRAMES) {
        return false;
    }
    return true;
}

/* Read the private predicate config once: exactly ``schema``, ``frame-min``
 * and ``stable-min``, the schema token and two positive integers. A missing,
 * malformed, extra-key or non-positive config is refused; the values are never
 * printed. The harness validates the same file before the driver runs. */
static bool read_predicate(const char *path, struct screen_predicate *predicate)
{
    enum { PREDICATE_MAX_BYTES = 256 };
    char buffer[PREDICATE_MAX_BYTES + 1];
    size_t offset = 0U;
    size_t length;
    bool have_schema = false;
    bool have_frame_min = false;
    bool have_stable_min = false;
    int flags = O_RDONLY | O_NONBLOCK;
    int fd;
    char *cursor;

    memset(predicate, 0, sizeof(*predicate));
#if defined(O_NOFOLLOW)
    flags |= O_NOFOLLOW;
#endif
    fd = open(path, flags);
    if (fd < 0) {
        return false;
    }
    while (offset < PREDICATE_MAX_BYTES) {
        ssize_t count = read(fd, buffer + offset, PREDICATE_MAX_BYTES - offset);
        if (count < 0) {
            (void)close(fd);
            return false;
        }
        if (count == 0) {
            break;
        }
        offset += (size_t)count;
    }
    (void)close(fd);
    buffer[offset] = '\0';
    /* Reject a file larger than the bound rather than silently truncating it. */
    if (offset == PREDICATE_MAX_BYTES) {
        return false;
    }
    length = offset;
    cursor = buffer;
    while (length > 0U) {
        char *line = cursor;
        char *newline = strchr(cursor, '\n');
        size_t line_length = newline == NULL ? length : (size_t)(newline - cursor);
        char *equals;

        if (newline == NULL) {
            cursor += length;
            length = 0U;
        } else {
            cursor = newline + 1;
            length -= line_length + 1U;
        }
        if (line_length == 0U) {
            continue;
        }
        line[line_length] = '\0';
        equals = strchr(line, '=');
        if (equals == NULL || equals == line) {
            return false;
        }
        *equals = '\0';
        if (strcmp(line, "schema") == 0) {
            if (have_schema || strcmp(equals + 1, "ovadrive-screen-predicate/1") != 0) {
                return false;
            }
            have_schema = true;
        } else if (strcmp(line, "frame-min") == 0) {
            if (have_frame_min || !parse_u32(equals + 1, &predicate->frame_min) ||
                predicate->frame_min == 0U) {
                return false;
            }
            have_frame_min = true;
        } else if (strcmp(line, "stable-min") == 0) {
            if (have_stable_min || !parse_u32(equals + 1, &predicate->stable_min) ||
                predicate->stable_min == 0U) {
                return false;
            }
            have_stable_min = true;
        } else {
            return false;
        }
    }
    if (!have_schema || !have_frame_min || !have_stable_min) {
        return false;
    }
    predicate->present = true;
    return true;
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

/* One typed, path-free stop fragment. Every cause past a successful fetch has
 * an opcode; the KING register and drive command are the only extra guest
 * values the standing approval lets a stop name. */
static void print_guest_stop(const struct pcfx_stop *stop)
{
    if (stop->cause != PCFX_FAULT_UNALIGNED_FETCH &&
        stop->cause != PCFX_FAULT_UNMAPPED_FETCH) {
        printf(" fault=%s pc=0x%08" PRIx32 " opcode=0x%02x",
               fault_name(stop->cause), stop->pc, (unsigned)stop->opcode);
        if (stop->has_king_register) {
            printf(" register=0x%02x", (unsigned)stop->king_register);
        }
        if (stop->has_drive_refusal) {
            printf(" drive-command=0x%02x atn=%d",
                   (unsigned)stop->drive_command, (int)stop->drive_atn);
        }
    } else {
        printf(" fault=%s pc=0x%08" PRIx32, fault_name(stop->cause), stop->pc);
    }
}

/* Admit the media, then read the magic sector at the track's absolute start and
 * the header sector at the next LBA through the Phase 21 checked read. A
 * one-sector track has no header sector, so it never reports a data read. */
static struct admission admit_media(const char *path, bool container,
                                    struct ovadrive_media *media)
{
    struct admission result;
    uint8_t magic_sector[PCFX_DISC_USER_SIZE];
    uint8_t header_sector[PCFX_DISC_USER_SIZE];
    bool magic_read;
    bool header_read = false;
    uint32_t start_field = 0U;
    uint32_t count_field = 0U;

    memset(&result, 0, sizeof(result));
    result.bucket = "none";
    result.reason = PCFX_DISC_OK;
    if (container) {
        result.admitted = ovadrive_media_open_ovb(path, media, &result.reason);
    } else {
        result.admitted = ovadrive_media_open(path, media, &result.reason);
    }
    if (!result.admitted) {
        return result;
    }

    result.start_nonzero = media->view.track_start_lba > 0U;
    result.bucket = sector_bucket(media->view.track_user_sectors);

    magic_read = pcfx_disc_read_logical_sector_checked(
        &media->view, media->view.track_start_lba, magic_sector,
        &result.reason);
    if (magic_read && result.reason == PCFX_DISC_OK) {
        result.magic_match =
            memcmp(magic_sector, boot_magic, sizeof(boot_magic)) == 0;
    } else {
        magic_read = false;
    }

    if (media->view.track_user_sectors >= 2U) {
        uint64_t header_lba = (uint64_t)media->view.track_start_lba + 1U;

        if (header_lba <= (uint64_t)UINT32_MAX) {
            header_read = pcfx_disc_read_logical_sector_checked(
                &media->view, (uint32_t)header_lba, header_sector,
                &result.reason);
            if (!header_read || result.reason != PCFX_DISC_OK) {
                header_read = false;
            }
        }
    }

    if (header_read) {
        start_field = get_le32(header_sector + HEADER_START_OFFSET);
        count_field = get_le32(header_sector + HEADER_COUNT_OFFSET);
    }
    if (header_read && count_field > 0U &&
        (uint64_t)start_field <= (uint64_t)media->view.track_user_sectors) {
        uint64_t remaining = (uint64_t)media->view.track_user_sectors -
                             (uint64_t)start_field;

        result.count_in_range = (uint64_t)count_field <= remaining;
    }

    result.data_read = magic_read && header_read;
    return result;
}

static void print_admission(const struct admission *result)
{
    if (!result->admitted) {
        printf("admitted=0 data_read=0 refusal=%s",
               pcfx_disc_refusal_token(result->reason));
        return;
    }
    printf("admitted=1 data_read=%d magic_match=%d start_nonzero=%d "
           "count_in_range=%d sectors_bucket=%s",
           result->data_read ? 1 : 0, result->magic_match ? 1 : 0,
           result->start_nonzero ? 1 : 0, result->count_in_range ? 1 : 0,
           result->bucket);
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

static bool elapsed_ms_exceeded(const struct timespec *start, uint32_t limit)
{
    struct timespec now;
    int64_t elapsed_ns;

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        return true;
    }
    elapsed_ns =
        ((int64_t)now.tv_sec - (int64_t)start->tv_sec) * INT64_C(1000000000) +
        ((int64_t)now.tv_nsec - (int64_t)start->tv_nsec);
    return elapsed_ns >= (int64_t)limit * INT64_C(1000000);
}

/* The observation block's enabled layers, in the pinned reporting order. */
static void print_layers(const struct pcfx_video_observation *observation)
{
    printf("layers=vdc-a=%u,vdc-b=%u,bg0=%u,bg1=%u,bg2=%u,bg3=%u,rainbow=%u",
           observation->vdc_enabled[0] ? 1U : 0U,
           observation->vdc_enabled[1] ? 1U : 0U,
           observation->bg_enabled[0] ? 1U : 0U,
           observation->bg_enabled[1] ? 1U : 0U,
           observation->bg_enabled[2] ? 1U : 0U,
           observation->bg_enabled[3] ? 1U : 0U,
           observation->rainbow_layer_enable ? 1U : 0U);
}

/* The renderer the composed frame exercised. A KING BG0 layer that composed a
 * non-uniform frame is king-bg0; an enabled VDC or RAINBOW layer that left the
 * frame a uniform backdrop is a renderer blocker; anything else is none. */
static const char *renderer_name(const struct pcfx_video_observation *observation,
                                 bool frame_nonuniform)
{
    if (observation->bg_enabled[0] && frame_nonuniform) {
        return "king-bg0";
    }
    if ((observation->vdc_enabled[0] || observation->vdc_enabled[1]) &&
        !frame_nonuniform) {
        return "vdc";
    }
    if (observation->rainbow_layer_enable && !frame_nonuniform) {
        return "rainbow";
    }
    return "none";
}

/* Reset the machine with the authored loader (container) or the verified BIOS,
 * optionally load the admitted disc view, enable the frame seam and observation
 * block, and step until the frame limit, the attempt budget or the runtime
 * limit. Evidence is printed as a fragment after the admission fields; the
 * caller adds the newline. A baseline runs the BIOS with no disc data. */
static int run_replay(struct ovadrive_media *media, const uint8_t *bios,
                      const struct run_spec *spec, bool load_disc)
{
    struct pcfx_machine *machine;
    struct pcfx_video_frame_view view;
    struct timespec start;
    uint32_t *pixels;
    uint32_t *previous;
    uint32_t *input_before;
    uint32_t *input_after;
    const uint8_t *rom;
    size_t rom_size;
    uint64_t last_counter = 0U;
    uint32_t attempts = 0U;
    uint32_t frames = 0U;
    uint32_t stable_run = 0U;
    uint32_t ram_entered_frame = 0U;
    uint32_t ram_returned_frame = 0U;
    uint32_t input_applied_frame = 0U;
    uint32_t frame_bound = spec->frames;
    bool have_previous = false;
    bool last_nonuniform = false;
    bool ram_entered = false;
    bool ram_returned = false;
    bool frame_nonuniform = false;
    bool reached = false;
    bool predicate_met = false;
    bool predicate_stable = false;
    bool boot_before_predicate = false;
    bool game_screen = false;
    bool input_applied = false;
    bool input_after_valid = false;
    bool input_before_nonuniform = false;
    bool input_after_nonuniform = false;
    bool input_flip = false;
    const char *outcome = "reached";
    int status = EXIT_REACHED;

    /* A named input needs frames after the injection point to stabilise. */
    if (spec->input_button != NULL) {
        uint32_t needed = spec->input_frame + INPUT_STABILITY_FRAMES + 2U;

        if (needed > frame_bound) {
            frame_bound = needed;
        }
    }

    if (load_disc && media->loader != NULL && media->loader_size != 0U) {
        rom = media->loader;
        rom_size = media->loader_size;
    } else {
        rom = bios;
        rom_size = (size_t)PCFX_ROM_SIZE;
    }

    machine = malloc(sizeof(*machine));
    pixels = malloc((size_t)PCFX_VIDEO_FRAME_MAX_PIXELS * sizeof(*pixels));
    previous = malloc((size_t)PCFX_VIDEO_FRAME_MAX_PIXELS * sizeof(*previous));
    input_before = malloc((size_t)PCFX_VIDEO_FRAME_MAX_PIXELS *
                          sizeof(*input_before));
    input_after = malloc((size_t)PCFX_VIDEO_FRAME_MAX_PIXELS *
                         sizeof(*input_after));
    if (machine == NULL || pixels == NULL || previous == NULL ||
        input_before == NULL || input_after == NULL) {
        printf(" outcome=host-error reason=allocation");
        status = EXIT_HOST_ERROR;
        goto done;
    }
    if (rom == NULL || !pcfx_machine_reset(machine, rom, rom_size)) {
        printf(" outcome=host-error reason=setup");
        status = EXIT_HOST_ERROR;
        goto done;
    }
    if (load_disc && !pcfx_machine_load_disc(machine, &media->view)) {
        printf(" outcome=host-error reason=setup");
        status = EXIT_HOST_ERROR;
        goto done;
    }
    if (clock_gettime(CLOCK_MONOTONIC, &start) != 0) {
        printf(" outcome=host-error reason=clock");
        status = EXIT_HOST_ERROR;
        goto done;
    }
    machine->video_frame.enabled = true;
    machine->video_observation.enabled = true;

    while (attempts < spec->attempts) {
        if (elapsed_ms_exceeded(&start, spec->milliseconds)) {
            outcome = "budget-exhausted";
            break;
        }
        ++attempts;
        if (pcfx_machine_step(machine) != PCFX_STEP_OK) {
            outcome = "guest-stop";
            break;
        }
        if (!ram_entered && machine->pc < PCFX_RAM_SIZE) {
            ram_entered = true;
            ram_entered_frame = frames;
        }
        if (ram_entered && !ram_returned && machine->pc >= PCFX_ROM_BASE) {
            ram_returned = true;
            ram_returned_frame = frames;
        }
        if (machine->video_frame.counter != last_counter) {
            last_counter = machine->video_frame.counter;
            if (!pcfx_machine_capture_frame(
                    machine, pixels, (size_t)PCFX_VIDEO_FRAME_MAX_PIXELS,
                    &view)) {
                printf(" outcome=host-error reason=frame");
                status = EXIT_HOST_ERROR;
                goto done;
            }
            ++frames;
            last_nonuniform = !frame_uniform(pixels, view.pixel_count);
            if (!frame_nonuniform && last_nonuniform) {
                frame_nonuniform = true;
            }
            /* The stability window counts consecutive identical composed
             * frames; a different frame restarts it at one. */
            if (have_previous &&
                pcfx_video_frame_stable(previous, pixels, view.pixel_count)) {
                ++stable_run;
            } else {
                stable_run = 1U;
            }
            have_previous = true;
            memcpy(previous, pixels, view.pixel_count * sizeof(*pixels));
            /* Apply the named input once the before-frame is composed, then
             * capture the after-frame once it is stable for the window. */
            if (spec->input_button != NULL && !input_applied &&
                frames == spec->input_frame) {
                memcpy(input_before, pixels,
                       view.pixel_count * sizeof(*input_before));
                input_before_nonuniform =
                    !frame_uniform(input_before, view.pixel_count);
                pcfx_machine_set_pad(machine, 0U, spec->input_buttons);
                input_applied = true;
                input_applied_frame = frames;
            }
            if (input_applied && !input_after_valid &&
                frames >= input_applied_frame + INPUT_STABILITY_FRAMES &&
                stable_run >= INPUT_STABILITY_FRAMES) {
                memcpy(input_after, pixels,
                       view.pixel_count * sizeof(*input_after));
                input_after_nonuniform =
                    !frame_uniform(input_after, view.pixel_count);
                input_flip =
                    memcmp(input_before, input_after,
                           view.pixel_count * sizeof(*input_before)) != 0;
                input_after_valid = true;
            }
        }
        if (frames >= frame_bound) {
            reached = true;
            break;
        }
    }

    /* An attempt or runtime budget that ends the loop without the frame limit
     * is a budget outcome, never a reached one: a timed-out run must not record
     * a boot/frame-derived blocker. */
    if (!reached && strcmp(outcome, "reached") == 0) {
        outcome = "budget-exhausted";
    }

    /* The predicate is evaluated on the completed frames. It needs the frame
     * bound, a stable window and a composed (non-uniform) frame; the boot
     * provenance needs the RAM entry and return observed before that frame. */
    if (spec->predicate.present) {
        predicate_stable = stable_run >= spec->predicate.stable_min;
        predicate_met = frames >= spec->predicate.frame_min &&
                        predicate_stable && last_nonuniform;
        boot_before_predicate = predicate_met && ram_entered && ram_returned &&
                                ram_entered_frame < frames &&
                                ram_returned_frame < frames;
        /* A game-screen claim needs the frame limit to be reached: a run that
         * ends on a budget or a guest stop must never report the claim. */
        game_screen = reached && predicate_met && predicate_stable &&
                      boot_before_predicate;
    }

    printf(" ram_entered=%d ram_returned=%d frames=%" PRIu32
           " frame_nonuniform=%d drive_sectors=%" PRIu32 " outcome=%s",
           ram_entered ? 1 : 0, ram_returned ? 1 : 0, frames,
           frame_nonuniform ? 1 : 0, machine->drive.sectors_served, outcome);
    if (spec->baseline != NULL) {
        printf(" baseline=%s data_read=0", spec->baseline);
    }
    if (spec->predicate.present) {
        printf(" predicate_met=%d predicate_stable=%d predicate_frame=%" PRIu32
               " boot_before_predicate=%d game_screen=%d",
               predicate_met ? 1 : 0, predicate_stable ? 1 : 0, frames,
               boot_before_predicate ? 1 : 0, game_screen ? 1 : 0);
    }
    /* The renderer token uses the same any-frame non-uniformity the frame axis
     * uses, so a VDC/RAINBOW layer that composed any frame is never reported as
     * a blocker merely because the last frame happened to be uniform. */
    printf(" renderer=%s ", renderer_name(&machine->video_observation,
                                          frame_nonuniform));
    print_layers(&machine->video_observation);
    printf(" input_flip=%d input_before=%d input_after=%d input_button=%s "
           "input_frame=%" PRIu32,
           input_flip ? 1 : 0, input_before_nonuniform ? 1 : 0,
           input_after_nonuniform ? 1 : 0,
           spec->input_button != NULL ? spec->input_button : "none",
           spec->input_button != NULL ? spec->input_frame : 0U);
    if (!reached && strcmp(outcome, "guest-stop") == 0) {
        print_guest_stop(&machine->stop);
        status = EXIT_GUEST_STOP;
    } else if (!reached && strcmp(outcome, "budget-exhausted") == 0) {
        status = EXIT_BUDGET;
    }
    printf(" attempts=%" PRIu32, attempts);

done:
    free(input_after);
    free(input_before);
    free(previous);
    free(pixels);
    free(machine);
    return status;
}

static void watchdog(int signal_number)
{
    (void)signal_number;
    /* Keep the hard deadline effective even if an output FD is blocked. */
    _Exit(EXIT_BUDGET);
}

/* Parse the replay tail: ATTEMPTS MS --frames N (--ovb | --bios BIOS)
 * [--screen-predicate PATH] [--baseline no-disc|data-read-failed]. The media
 * path is always the first positional; --ovb means the media is an authored
 * container and --bios names the firmware for a cue. */
static bool parse_replay(int argc, char **argv, struct run_spec *spec,
                         bool *container, const char **bios,
                         const char **predicate_path)
{
    bool have_frames = false;

    *container = false;
    *bios = NULL;
    *predicate_path = NULL;
    spec->baseline = NULL;
    spec->input_frame = 0U;
    spec->input_buttons = 0U;
    spec->input_button = NULL;
    if (argc < 7 || strcmp(argv[1], "--replay") != 0 ||
        !parse_u32(argv[3], &spec->attempts) || spec->attempts == 0U ||
        spec->attempts > MAX_ATTEMPTS ||
        !parse_u32(argv[4], &spec->milliseconds) ||
        spec->milliseconds == 0U || spec->milliseconds > MAX_RUN_MS) {
        return false;
    }
    for (int i = 5; i < argc; ++i) {
        if (strcmp(argv[i], "--frames") == 0) {
            if (have_frames || i + 1 >= argc ||
                !parse_u32(argv[i + 1], &spec->frames) ||
                spec->frames == 0U || spec->frames > MAX_FRAMES) {
                return false;
            }
            have_frames = true;
            ++i;
        } else if (strcmp(argv[i], "--ovb") == 0) {
            if (*container || *bios != NULL) {
                return false;
            }
            *container = true;
        } else if (strcmp(argv[i], "--bios") == 0) {
            if (*bios != NULL || *container || i + 1 >= argc) {
                return false;
            }
            *bios = argv[++i];
        } else if (strcmp(argv[i], "--screen-predicate") == 0) {
            if (*predicate_path != NULL || i + 1 >= argc) {
                return false;
            }
            *predicate_path = argv[++i];
        } else if (strcmp(argv[i], "--baseline") == 0) {
            if (spec->baseline != NULL || i + 1 >= argc) {
                return false;
            }
            spec->baseline = argv[++i];
            if (strcmp(spec->baseline, "no-disc") != 0 &&
                strcmp(spec->baseline, "data-read-failed") != 0) {
                return false;
            }
        } else if (strcmp(argv[i], "--input") == 0) {
            if (spec->input_button != NULL || i + 1 >= argc ||
                !parse_input(argv[i + 1], spec)) {
                return false;
            }
            ++i;
        } else {
            return false;
        }
    }
    if (spec->baseline != NULL && *container) {
        return false;
    }
    /* A baseline and a named input are different controls; never both. */
    if (spec->baseline != NULL && spec->input_button != NULL) {
        return false;
    }
    return have_frames && (*container || *bios != NULL);
}

int main(int argc, char **argv)
{
    struct sigaction action = {.sa_handler = watchdog};
    struct ovadrive_media media;
    struct run_spec spec = {0};
    struct admission result;
    uint8_t *bios_bytes = NULL;
    bool container = false;
    const char *bios_path = NULL;
    const char *predicate_path = NULL;
    bool admit = argc == 3 && strcmp(argv[1], "--admit") == 0;
    bool replay = parse_replay(argc, argv, &spec, &container, &bios_path,
                               &predicate_path);
    int status;

    if (!admit && !replay) {
        puts("outcome=host-error reason=usage");
        return EXIT_HOST_ERROR;
    }
    if (replay && predicate_path != NULL) {
        if (!read_predicate(predicate_path, &spec.predicate)) {
            puts("outcome=host-error reason=predicate");
            return EXIT_HOST_ERROR;
        }
    }
    if (sigemptyset(&action.sa_mask) != 0 ||
        sigaction(SIGALRM, &action, NULL) != 0) {
        puts("outcome=host-error reason=watchdog");
        return EXIT_HOST_ERROR;
    }
    (void)alarm(WATCHDOG_SECONDS);

    memset(&media, 0, sizeof(media));
    media.view.fd = -1;

    if (admit) {
        result = admit_media(argv[2], false, &media);
        print_admission(&result);
        putchar('\n');
        ovadrive_media_close(&media);
        status = !result.admitted ? EXIT_REFUSED
                                  : (result.data_read ? EXIT_REACHED
                                                      : EXIT_DATA_READ_FAILED);
        goto flush;
    }

    if (!container) {
        bios_bytes = malloc(PCFX_ROM_SIZE);
        if (bios_bytes == NULL) {
            puts("outcome=host-error reason=allocation");
            return EXIT_HOST_ERROR;
        }
        {
            const char *refusal = read_firmware(bios_path, bios_bytes);
            if (refusal == NULL && !firmware_identity_matches(bios_bytes)) {
                refusal = "wrong-identity";
            }
            if (refusal != NULL) {
                printf("admitted=0 data_read=0 refusal=%s\n", refusal);
                free(bios_bytes);
                return EXIT_REFUSED;
            }
        }
    }

    /* A baseline runs the verified BIOS with no disc data. The no-disc
     * baseline never opens the media; the data-read-failed baseline admits the
     * cue to prove the media is authorized, then loads no disc data. */
    if (spec.baseline != NULL) {
        if (strcmp(spec.baseline, "data-read-failed") == 0) {
            result = admit_media(argv[2], container, &media);
            if (!result.admitted) {
                print_admission(&result);
                putchar('\n');
                ovadrive_media_close(&media);
                free(bios_bytes);
                status = EXIT_REFUSED;
                goto flush;
            }
        }
        printf("admitted=1");
        status = run_replay(&media, bios_bytes, &spec, false);
        putchar('\n');
        ovadrive_media_close(&media);
        free(bios_bytes);
        goto flush;
    }

    result = admit_media(argv[2], container, &media);
    print_admission(&result);
    if (!result.admitted) {
        putchar('\n');
        ovadrive_media_close(&media);
        free(bios_bytes);
        status = EXIT_REFUSED;
        goto flush;
    }
    if (!result.data_read) {
        putchar('\n');
        ovadrive_media_close(&media);
        free(bios_bytes);
        status = EXIT_DATA_READ_FAILED;
        goto flush;
    }

    status = run_replay(&media, bios_bytes, &spec, true);
    putchar('\n');
    ovadrive_media_close(&media);
    free(bios_bytes);

flush:
    if (fflush(stdout) == EOF) {
        return EXIT_HOST_ERROR;
    }
    return status;
}
