#define _POSIX_C_SOURCE 200809L

#include "libretro.h"
#include "ovadrive_media.h"
#include "ovadrive_portability.h"
#include "ovadrive_sha256.h"
#include "pcfx_machine.h"

#ifdef OVADRIVE_TEST
#include "core_test_access.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The version has one tracked source, the VERSION file at the repository
 * root. Every build site passes it as -DOVADRIVE_VERSION; there is no compiled
 * default, so a build that omits the define fails here instead of shipping a
 * stale literal. */
#ifndef OVADRIVE_VERSION
#error "OVADRIVE_VERSION must be defined by the build (see VERSION)"
#endif

#define OVADRIVE_GUEST_INSTRUCTION_BUDGET UINT32_C(50000)
/* A seam frame interval is about 119,665 guest instructions (measured), so the
 * diagnostic budget cannot reach one; this cap still bounds every call. */
#define OVADRIVE_SEAM_STEP_BUDGET UINT32_C(1000000)
/* One fixed firmware name under the frontend's system directory. */
#define OVADRIVE_PATH_BUFFER 4096U

/* The published Mednafen PC-FX v1.00 digest. The witness may override it so a
 * synthetic 1 MiB fixture can prove admission without a private BIOS. */
#ifndef OVADRIVE_TEST_FIRMWARE_SHA256
#define OVADRIVE_FIRMWARE_SHA256 \
    "4b44ccf5d84cc83daa2e6a2bee00fdafa14eb58bdf5859e96d8861a891675417"
#else
#define OVADRIVE_FIRMWARE_SHA256 OVADRIVE_TEST_FIRMWARE_SHA256
#endif

static const uint8_t diagnostic_magic[8] = {
    UINT8_C(0x4f), UINT8_C(0x56), UINT8_C(0x41), UINT8_C(0x44),
    UINT8_C(0x52), UINT8_C(0x49), UINT8_C(0x56), UINT8_C(0x45)
};
static const uint8_t seam_magic[8] = {
    UINT8_C(0x4f), UINT8_C(0x56), UINT8_C(0x41), UINT8_C(0x53),
    UINT8_C(0x45), UINT8_C(0x41), UINT8_C(0x4d), UINT8_C(0x31)
};

/* Exactly one content path is live after every successful load. The previous
 * kind's allocations are released by activate_content after the swap. */
enum active_kind {
    ACTIVE_NONE = 0,
    ACTIVE_DIAGNOSTIC,
    ACTIVE_SEAM,
    ACTIVE_CUE,
    ACTIVE_OVB
};

static enum active_kind active_kind;
static struct pcfx_diagnostic *active_diagnostic;
static struct pcfx_machine *active_machine;
static uint8_t *active_rom;
static uint32_t *active_frame;
/* The adapter-owned descriptor and container loader for the path routes. The
 * machine borrows the view and, for a container, the loader bytes. */
static struct ovadrive_media active_media = { .view = { .fd = -1 } };
static retro_environment_t environment_callback;
static retro_video_refresh_t video_callback;
static retro_audio_sample_t audio_sample_callback;
static retro_audio_sample_batch_t audio_batch_callback;
static retro_input_poll_t input_poll_callback;
static retro_input_state_t input_state_callback;
static retro_log_printf_t frontend_log_callback;
static bool guest_stop_logged;
static const int16_t seam_silence[PCFX_DIAG_PCM_FRAMES * 2U];

static void log_message(enum retro_log_level level, const char *message)
{
    if (frontend_log_callback != NULL) {
        frontend_log_callback(level, "%s\n", message);
    } else {
        (void)fprintf(stderr, "%s\n", message);
    }
}

/* The port-0 buttons the core reads, with the names the frontend shows. The
 * masks are the reference's default libretro mapping: pressed = 1, the face
 * buttons in bits 6-11, Select and Run in bits 4-5 and the D-pad in bits 0-3.
 * This one table feeds both the diagnostic guest and the machine. */
static const struct {
    unsigned id;
    uint32_t mask;
    const char *description;
} buttons[] = {
    {RETRO_DEVICE_ID_JOYPAD_A, UINT32_C(0x0800), "I"},
    {RETRO_DEVICE_ID_JOYPAD_B, UINT32_C(0x0400), "II"},
    {RETRO_DEVICE_ID_JOYPAD_X, UINT32_C(0x0200), "III"},
    {RETRO_DEVICE_ID_JOYPAD_Y, UINT32_C(0x0040), "IV"},
    {RETRO_DEVICE_ID_JOYPAD_L, UINT32_C(0x0080), "V"},
    {RETRO_DEVICE_ID_JOYPAD_R, UINT32_C(0x0100), "VI"},
    {RETRO_DEVICE_ID_JOYPAD_SELECT, UINT32_C(0x0010), "Select"},
    {RETRO_DEVICE_ID_JOYPAD_START, UINT32_C(0x0020), "Run"},
    {RETRO_DEVICE_ID_JOYPAD_UP, UINT32_C(0x0001), "Up"},
    {RETRO_DEVICE_ID_JOYPAD_DOWN, UINT32_C(0x0002), "Down"},
    {RETRO_DEVICE_ID_JOYPAD_LEFT, UINT32_C(0x0004), "Left"},
    {RETRO_DEVICE_ID_JOYPAD_RIGHT, UINT32_C(0x0008), "Right"}
};

#define OVADRIVE_BUTTON_COUNT (sizeof(buttons) / sizeof(buttons[0]))

static void describe_inputs(void)
{
    /* The last entry stays all zero and ends the list. */
    static struct retro_input_descriptor descriptors[OVADRIVE_BUTTON_COUNT + 1U];
    size_t index;

    for (index = 0U; index < OVADRIVE_BUTTON_COUNT; ++index) {
        descriptors[index].port = 0U;
        descriptors[index].device = RETRO_DEVICE_JOYPAD;
        descriptors[index].index = 0U;
        descriptors[index].id = buttons[index].id;
        descriptors[index].description = buttons[index].description;
    }
    (void)environment_callback(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS,
                               descriptors);
}

static uint32_t poll_pad_mask(void)
{
    uint32_t pad_mask = 0U;
    size_t index;

    if (input_state_callback == NULL) {
        return pad_mask;
    }
    for (index = 0U; index < OVADRIVE_BUTTON_COUNT; ++index) {
        if (input_state_callback(0U, RETRO_DEVICE_JOYPAD, 0U,
                                 buttons[index].id) != 0) {
            pad_mask |= buttons[index].mask;
        }
    }
    return pad_mask;
}

/* Installs the candidate content path and only then releases what the previous
 * kind owned, so exactly one path and one ownership set stay live. A null
 * candidate for a kind means no active content. A container's loader bytes are
 * owned by the copied media and freed by ovadrive_media_close. */
static void activate_content(enum active_kind kind,
                             struct pcfx_diagnostic *diagnostic,
                             struct pcfx_machine *machine,
                             uint8_t *rom,
                             uint32_t *frame,
                             const struct ovadrive_media *media)
{
    enum active_kind previous_kind = active_kind;
    struct pcfx_diagnostic *previous_diagnostic = active_diagnostic;
    struct pcfx_machine *previous_machine = active_machine;
    uint8_t *previous_rom = active_rom;
    uint32_t *previous_frame = active_frame;
    struct ovadrive_media previous_media = active_media;

    active_kind = kind;
    active_diagnostic = diagnostic;
    active_machine = machine;
    active_rom = rom;
    active_frame = frame;
    if (media != NULL) {
        active_media = *media;
    } else {
        active_media.view.fd = -1;
        active_media.view.image_size = 0;
        active_media.view.image_offset = 0;
        active_media.view.sector_count = 0;
        active_media.view.index01_file_sector = 0;
        active_media.view.track_start_lba = 0;
        active_media.view.track_user_sectors = 0;
        active_media.view.mode = 0;
        active_media.view.present = false;
        active_media.loader = NULL;
        active_media.loader_size = 0;
    }

    if (previous_kind == ACTIVE_DIAGNOSTIC) {
        pcfx_diagnostic_destroy(previous_diagnostic);
    } else if (previous_kind == ACTIVE_SEAM) {
        free(previous_machine);
        free(previous_rom);
        free(previous_frame);
    } else if (previous_kind == ACTIVE_CUE || previous_kind == ACTIVE_OVB) {
        free(previous_machine);
        free(previous_rom);
        free(previous_frame);
        ovadrive_media_close(&previous_media);
    }
    guest_stop_logged = false;
}

/* Cold reset then enable, then load the disc view: the reset clears the whole
 * machine, including the frame seam's enabled flag and the borrowed disc. */
static bool content_reset(struct pcfx_machine *machine, const uint8_t *rom,
                          const struct pcfx_disc_view *view)
{
    if (!pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE)) {
        return false;
    }
    machine->video_frame.enabled = true;
    if (view != NULL && view->present) {
        if (!pcfx_machine_load_disc(machine, view)) {
            return false;
        }
    }
    return true;
}

static bool seam_reset(struct pcfx_machine *machine, const uint8_t *rom)
{
    return content_reset(machine, rom, NULL);
}

static bool publish_outputs(const struct pcfx_diag_snapshot *snapshot)
{
    size_t width;
    size_t height;
    size_t pixels;

    if (snapshot == NULL || snapshot->xrgb8888 == NULL ||
        snapshot->pcm_stereo == NULL || snapshot->frame_width == 0U ||
        snapshot->frame_height == 0U || snapshot->pcm_rate == 0U ||
        snapshot->pcm_frames > SIZE_MAX / (2U * sizeof(int16_t))) {
        return false;
    }
    width = snapshot->frame_width;
    height = snapshot->frame_height;
    if (width > UINT_MAX || height > UINT_MAX ||
        width > SIZE_MAX / height || width > SIZE_MAX / sizeof(uint32_t)) {
        return false;
    }
    pixels = width * height;
    if (snapshot->pixel_count < pixels) {
        return false;
    }

    if (video_callback != NULL) {
        video_callback(snapshot->xrgb8888, (unsigned)width,
                       (unsigned)height, width * sizeof(uint32_t));
    }
    if (audio_batch_callback != NULL) {
        /* The frontend may take fewer frames than offered. Taking none ends
         * this delivery, so a stalled frontend cannot spin the core. */
        size_t sent = 0U;
        while (sent < snapshot->pcm_frames) {
            size_t taken = audio_batch_callback(
                snapshot->pcm_stereo + 2U * sent, snapshot->pcm_frames - sent);
            if (taken == 0U || taken > snapshot->pcm_frames - sent) {
                break;
            }
            sent += taken;
        }
    } else if (audio_sample_callback != NULL) {
        size_t frame;
        for (frame = 0U; frame < snapshot->pcm_frames; ++frame) {
            audio_sample_callback(snapshot->pcm_stereo[2U * frame],
                                  snapshot->pcm_stereo[2U * frame + 1U]);
        }
    }
    return true;
}

/* The seam guest produces no audio, so each delivered frame is followed by the
 * same silent stereo pacing the diagnostic path uses. */
static void publish_silence(void)
{
    if (audio_batch_callback != NULL) {
        size_t sent = 0U;
        while (sent < PCFX_DIAG_PCM_FRAMES) {
            size_t taken = audio_batch_callback(seam_silence + 2U * sent,
                                                PCFX_DIAG_PCM_FRAMES - sent);
            if (taken == 0U || taken > PCFX_DIAG_PCM_FRAMES - sent) {
                break;
            }
            sent += taken;
        }
    } else if (audio_sample_callback != NULL) {
        size_t frame;
        for (frame = 0U; frame < PCFX_DIAG_PCM_FRAMES; ++frame) {
            audio_sample_callback(seam_silence[2U * frame],
                                  seam_silence[2U * frame + 1U]);
        }
    }
}

/* Steps until the seam counter advances, publishes only the view the capture
 * validated, then offers silent PCM. A stopped guest or an exhausted cap
 * publishes nothing this call. */
static void run_seam(void)
{
    struct pcfx_video_frame_view view;
    uint64_t before;
    uint32_t attempts = 0U;

    if (active_machine == NULL || active_frame == NULL) {
        return;
    }
    if (input_poll_callback != NULL) {
        input_poll_callback();
    }
    /* Only the machine-backed routes have a controller. The seam guest reads no
     * pad, so its frame stays unchanged. */
    if (active_kind == ACTIVE_CUE || active_kind == ACTIVE_OVB) {
        pcfx_machine_set_pad(active_machine, 0U,
                             (uint16_t)poll_pad_mask());
    }
    before = active_machine->video_frame.counter;
    while (attempts < OVADRIVE_SEAM_STEP_BUDGET &&
           active_machine->video_frame.counter == before) {
        if (pcfx_machine_step(active_machine) != PCFX_STEP_OK) {
            if (!guest_stop_logged) {
                char message[160];
                (void)snprintf(message, sizeof(message),
                               "Ovadrive seam guest stopped: pc=0x%08" PRIx32
                               " fault=%u",
                               active_machine->stop.pc,
                               (unsigned)active_machine->stop.cause);
                log_message(RETRO_LOG_ERROR, message);
                guest_stop_logged = true;
            }
            return;
        }
        ++attempts;
    }
    if (active_machine->video_frame.counter == before) {
        return;
    }
    if (!pcfx_machine_capture_frame(active_machine, active_frame,
                                    (size_t)PCFX_VIDEO_FRAME_MAX_PIXELS,
                                    &view)) {
        return;
    }
    /* The capture rejects any width or height above PCFX_VIDEO_FRAME_MAX_*,
     * so both casts fit unsigned and the pitch fits size_t. */
    if (video_callback != NULL) {
        video_callback(active_frame, (unsigned)view.width,
                       (unsigned)view.height, view.width * sizeof(uint32_t));
    }
    publish_silence();
}

void retro_set_environment(retro_environment_t callback)
{
    struct retro_log_callback log_interface;
    environment_callback = callback;
    frontend_log_callback = NULL;
    if (callback != NULL &&
        callback(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log_interface) &&
        log_interface.log != NULL) {
        frontend_log_callback = log_interface.log;
    }
}

void retro_set_video_refresh(retro_video_refresh_t callback)
{
    video_callback = callback;
}

void retro_set_audio_sample(retro_audio_sample_t callback)
{
    audio_sample_callback = callback;
}

void retro_set_audio_sample_batch(retro_audio_sample_batch_t callback)
{
    audio_batch_callback = callback;
}

void retro_set_input_poll(retro_input_poll_t callback)
{
    input_poll_callback = callback;
}

void retro_set_input_state(retro_input_state_t callback)
{
    input_state_callback = callback;
}

void retro_init(void)
{
}

void retro_deinit(void)
{
    retro_unload_game();
    environment_callback = NULL;
    frontend_log_callback = NULL;
    video_callback = NULL;
    audio_sample_callback = NULL;
    audio_batch_callback = NULL;
    input_poll_callback = NULL;
    input_state_callback = NULL;
}

unsigned retro_api_version(void)
{
    return RETRO_API_VERSION;
}

void retro_get_system_info(struct retro_system_info *info)
{
    if (info == NULL) {
        return;
    }
    info->library_name = "Ovadrive";
    info->library_version = OVADRIVE_VERSION;
    info->valid_extensions = "cue|ovb|ovd|ovm";
    info->need_fullpath = true;
    info->block_extract = true;
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
    /* RetroArch sizes its video driver, and therefore the recording stream,
     * from the geometry this call reports after load_game. A later
     * SET_GEOMETRY only moves the viewport, so seam content must report its
     * own 512x480 base here or the recording is initialized at the
     * diagnostic's 32x24. The maximum stays 512x480 for both kinds. */
    bool seam = active_kind == ACTIVE_SEAM || active_kind == ACTIVE_CUE ||
                active_kind == ACTIVE_OVB;
    unsigned base_width = seam ? PCFX_VIDEO_FRAME_MAX_WIDTH
                               : PCFX_DIAG_FRAME_WIDTH;
    unsigned base_height = seam ? PCFX_VIDEO_FRAME_MAX_HEIGHT
                                : PCFX_DIAG_FRAME_HEIGHT;

    if (info == NULL) {
        return;
    }
    info->geometry.base_width = base_width;
    info->geometry.base_height = base_height;
    info->geometry.max_width = PCFX_VIDEO_FRAME_MAX_WIDTH;
    info->geometry.max_height = PCFX_VIDEO_FRAME_MAX_HEIGHT;
    info->geometry.aspect_ratio =
        (float)base_width / (float)base_height;
    info->timing.fps =
        (double)PCFX_DIAG_PCM_RATE / (double)PCFX_DIAG_PCM_FRAMES;
    info->timing.sample_rate = (double)PCFX_DIAG_PCM_RATE;
}

void retro_set_controller_port_device(unsigned port, unsigned device)
{
    (void)port;
    (void)device;
}

void retro_reset(void)
{
    if (active_kind == ACTIVE_DIAGNOSTIC && active_diagnostic != NULL) {
        if (pcfx_diagnostic_reset(active_diagnostic)) {
            guest_stop_logged = false;
        } else {
            log_message(RETRO_LOG_ERROR, "Ovadrive diagnostic reset failed");
        }
        return;
    }
    if (active_kind == ACTIVE_SEAM && active_machine != NULL &&
        active_rom != NULL) {
        if (seam_reset(active_machine, active_rom)) {
            guest_stop_logged = false;
        } else {
            log_message(RETRO_LOG_ERROR, "Ovadrive seam reset failed");
        }
        return;
    }
    if ((active_kind == ACTIVE_CUE || active_kind == ACTIVE_OVB) &&
        active_machine != NULL) {
        const uint8_t *rom = active_kind == ACTIVE_OVB ? active_media.loader
                                                       : active_rom;
        if (rom != NULL &&
            content_reset(active_machine, rom, &active_media.view)) {
            guest_stop_logged = false;
        } else {
            log_message(RETRO_LOG_ERROR, "Ovadrive content reset failed");
        }
    }
}

void retro_run(void)
{
    struct pcfx_diag_snapshot snapshot;
    enum pcfx_diag_state state;
    uint32_t pad_mask;
    uint32_t scans_before;
    unsigned attempt;
    if (active_kind == ACTIVE_SEAM || active_kind == ACTIVE_CUE ||
        active_kind == ACTIVE_OVB) {
        run_seam();
        return;
    }
    if (active_diagnostic == NULL) {
        return;
    }
    if (input_poll_callback != NULL) {
        input_poll_callback();
    }
    pad_mask = poll_pad_mask();
    if (!pcfx_diagnostic_snapshot(active_diagnostic, &snapshot)) {
        return;
    }
    scans_before = snapshot.pad_scans;
    for (attempt = 0U; attempt < 2U; ++attempt) {
        state = pcfx_diagnostic_advance(active_diagnostic, pad_mask,
                                        OVADRIVE_GUEST_INSTRUCTION_BUDGET);
        if (!pcfx_diagnostic_snapshot(active_diagnostic, &snapshot)) {
            return;
        }
        if (snapshot.pad_scans != scans_before ||
            state == PCFX_DIAG_GUEST_STOPPED ||
            state == PCFX_DIAG_NOT_READY) {
            break;
        }
    }
    if (snapshot.stopped && !guest_stop_logged) {
        char message[160];
        (void)snprintf(message, sizeof(message),
                       "Ovadrive guest stopped: pc=0x%08" PRIx32
                       " fault=%u device_fault=%u",
                       snapshot.pc, (unsigned)snapshot.fault,
                       (unsigned)snapshot.diagnostic_fault);
        log_message(RETRO_LOG_ERROR, message);
        guest_stop_logged = true;
    }
    (void)publish_outputs(&snapshot);
}

size_t retro_serialize_size(void)
{
    return 0U;
}

bool retro_serialize(void *data, size_t size)
{
    (void)data;
    (void)size;
    return false;
}

bool retro_unserialize(const void *data, size_t size)
{
    (void)data;
    (void)size;
    return false;
}

void retro_cheat_reset(void)
{
}

void retro_cheat_set(unsigned index, bool enabled, const char *code)
{
    (void)index;
    (void)enabled;
    (void)code;
}

static void reject_content(void)
{
    log_message(RETRO_LOG_WARN,
                "Ovadrive rejected content: expected a 4096-byte OVADRIVE "
                "diagnostic track or a 1048576-byte OVASEAM1 machine image");
}

static bool load_diagnostic(const struct retro_game_info *game)
{
    struct pcfx_diagnostic *candidate;

    candidate = pcfx_diagnostic_create(PCFX_DIAG_GUEST_READ6);
    if (candidate == NULL) {
        log_message(RETRO_LOG_ERROR,
                    "Ovadrive could not allocate a diagnostic instance");
        return false;
    }
    if (!pcfx_diagnostic_load_track(candidate, (const uint8_t *)game->data,
                                    game->size)) {
        pcfx_diagnostic_destroy(candidate);
        reject_content();
        return false;
    }
    activate_content(ACTIVE_DIAGNOSTIC, candidate, NULL, NULL, NULL, NULL);
    describe_inputs();
    return true;
}

static bool load_seam(const struct retro_game_info *game)
{
    struct pcfx_machine *machine;
    uint8_t *rom;
    uint32_t *frame;

    machine = (struct pcfx_machine *)malloc(sizeof(*machine));
    if (machine == NULL) {
        log_message(RETRO_LOG_ERROR,
                    "Ovadrive could not allocate a seam machine");
        return false;
    }
    rom = (uint8_t *)malloc((size_t)PCFX_ROM_SIZE);
    if (rom == NULL) {
        free(machine);
        log_message(RETRO_LOG_ERROR,
                    "Ovadrive could not allocate the seam content copy");
        return false;
    }
    frame = (uint32_t *)malloc((size_t)PCFX_VIDEO_FRAME_MAX_PIXELS *
                               sizeof(*frame));
    if (frame == NULL) {
        free(rom);
        free(machine);
        log_message(RETRO_LOG_ERROR,
                    "Ovadrive could not allocate the seam frame buffer");
        return false;
    }
    memcpy(rom, game->data, (size_t)PCFX_ROM_SIZE);
    if (!seam_reset(machine, rom)) {
        free(frame);
        free(rom);
        free(machine);
        log_message(RETRO_LOG_ERROR, "Ovadrive could not reset the seam machine");
        return false;
    }
    activate_content(ACTIVE_SEAM, NULL, machine, rom, frame, NULL);
    /* The seam guest never reads a pad: its pad scan has no controller
     * attached. It therefore advertises no input descriptors, and run_seam's
     * poll is per-call pacing only. */
    return true;
}

/* Case-insensitive extension check on the final path component. The token
 * never appears in a log; the extension only chooses a route. */
static bool path_has_extension(const char *path, const char *extension)
{
    size_t path_length;
    size_t extension_length;
    size_t index;

    if (path == NULL || extension == NULL) {
        return false;
    }
    path_length = strlen(path);
    extension_length = strlen(extension);
    if (path_length < extension_length + 1U) {
        return false;
    }
    if (path[path_length - extension_length - 1U] != '.') {
        return false;
    }
    for (index = 0U; index < extension_length; ++index) {
        char character = path[path_length - extension_length + index];
        if (character >= 'A' && character <= 'Z') {
            character = (char)(character - 'A' + 'a');
        }
        if (character != extension[index]) {
            return false;
        }
    }
    return true;
}

static void log_refusal(const char *prefix, const char *token)
{
    char message[96];

    if (token == NULL) {
        return;
    }
    (void)snprintf(message, sizeof(message), "Ovadrive %s: %s", prefix, token);
    log_message(RETRO_LOG_WARN, message);
}

/* Read exactly expected bytes from a regular file. The token is typed and
 * path-free; it is the only thing a caller may log. */
static bool read_file_span(const char *path, size_t expected, uint8_t **out,
                           const char **token)
{
    struct stat info;
    uint8_t *bytes;
    size_t offset = 0U;
    int fd;

    *out = NULL;
    *token = NULL;
    if (path == NULL) {
        *token = "disc-null";
        return false;
    }
    fd = open(path, OVADRIVE_OPEN_READ);
    if (fd < 0) {
        *token = errno == ENOENT ? "missing" : "unreadable";
        return false;
    }
    if (fstat(fd, &info) != 0) {
        (void)close(fd);
        *token = "unreadable";
        return false;
    }
    if (!S_ISREG(info.st_mode)) {
        (void)close(fd);
        *token = "not-regular";
        return false;
    }
    if (info.st_size > (off_t)expected) {
        (void)close(fd);
        *token = "oversized";
        return false;
    }
    if (info.st_size < (off_t)expected) {
        (void)close(fd);
        *token = "short";
        return false;
    }
    bytes = (uint8_t *)malloc(expected);
    if (bytes == NULL) {
        (void)close(fd);
        *token = "unreadable";
        return false;
    }
    while (offset < expected) {
        ssize_t count = read(fd, bytes + offset, expected - offset);
        if (count <= 0) {
            free(bytes);
            (void)close(fd);
            *token = "unreadable";
            return false;
        }
        offset += (size_t)count;
    }
    if (close(fd) != 0) {
        free(bytes);
        *token = "unreadable";
        return false;
    }
    *out = bytes;
    return true;
}

static const char *system_directory(void)
{
    const char *directory = NULL;

    if (environment_callback == NULL ||
        !environment_callback(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY,
                              &directory) ||
        directory == NULL) {
        return NULL;
    }
    return directory;
}

/* The user-supplied pcfx.rom: exact 1 MiB, published digest, typed path-free
 * refusal. The caller owns the returned buffer on success. */
static const char *load_bios(const char *system_dir, uint8_t **out)
{
    char path[OVADRIVE_PATH_BUFFER];
    uint8_t *bytes = NULL;
    const char *token = NULL;
    char digest[65];
    int printed;

    *out = NULL;
    printed = snprintf(path, sizeof(path), "%s/pcfx.rom", system_dir);
    if (printed <= 0 || (size_t)printed >= sizeof(path)) {
        return "system-directory";
    }
    if (!read_file_span(path, (size_t)PCFX_ROM_SIZE, &bytes, &token)) {
        return token;
    }
    ovadrive_sha256(bytes, (size_t)PCFX_ROM_SIZE, digest);
    if (!ovadrive_sha256_hex_equals(digest, OVADRIVE_FIRMWARE_SHA256)) {
        free(bytes);
        return "wrong-identity";
    }
    *out = bytes;
    return NULL;
}

static bool load_cue_path(const char *path)
{
    struct ovadrive_media media;
    struct pcfx_machine *machine;
    uint32_t *frame;
    uint8_t *bios = NULL;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;
    const char *system_dir;
    const char *token;

    media.view.fd = -1;
    system_dir = system_directory();
    if (system_dir == NULL) {
        log_refusal("firmware refused", "system-directory");
        return false;
    }
    token = load_bios(system_dir, &bios);
    if (token != NULL) {
        log_refusal("firmware refused", token);
        return false;
    }
    if (!ovadrive_media_open(path, &media, &reason)) {
        free(bios);
        log_refusal("disc refused", pcfx_disc_refusal_token(reason));
        return false;
    }
    machine = (struct pcfx_machine *)malloc(sizeof(*machine));
    frame = (uint32_t *)malloc((size_t)PCFX_VIDEO_FRAME_MAX_PIXELS *
                               sizeof(*frame));
    if (machine == NULL || frame == NULL) {
        free(machine);
        free(frame);
        free(bios);
        ovadrive_media_close(&media);
        log_message(RETRO_LOG_ERROR,
                    "Ovadrive could not allocate the cue content");
        return false;
    }
    if (!content_reset(machine, bios, &media.view)) {
        free(frame);
        free(machine);
        free(bios);
        ovadrive_media_close(&media);
        log_message(RETRO_LOG_ERROR, "Ovadrive could not reset the cue content");
        return false;
    }
    activate_content(ACTIVE_CUE, NULL, machine, bios, frame, &media);
    return true;
}

static bool load_ovb_path(const char *path)
{
    struct ovadrive_media media;
    struct pcfx_machine *machine;
    uint32_t *frame;
    enum pcfx_disc_refusal reason = PCFX_DISC_OK;

    media.view.fd = -1;
    if (!ovadrive_media_open_ovb(path, &media, &reason)) {
        log_refusal("disc refused", pcfx_disc_refusal_token(reason));
        return false;
    }
    machine = (struct pcfx_machine *)malloc(sizeof(*machine));
    frame = (uint32_t *)malloc((size_t)PCFX_VIDEO_FRAME_MAX_PIXELS *
                               sizeof(*frame));
    if (machine == NULL || frame == NULL) {
        free(machine);
        free(frame);
        ovadrive_media_close(&media);
        log_message(RETRO_LOG_ERROR,
                    "Ovadrive could not allocate the container content");
        return false;
    }
    if (!content_reset(machine, media.loader, &media.view)) {
        free(frame);
        free(machine);
        ovadrive_media_close(&media);
        log_message(RETRO_LOG_ERROR,
                    "Ovadrive could not reset the container content");
        return false;
    }
    activate_content(ACTIVE_OVB, NULL, machine, NULL, frame, &media);
    return true;
}

/* The path route for the in-memory test fixtures: read the exact span, then
 * reuse the same loader the direct ABI route uses. */
static bool load_data_path(const char *path, size_t expected, bool diagnostic)
{
    struct retro_game_info game;
    uint8_t *bytes = NULL;
    const char *token = NULL;
    bool loaded;

    if (!read_file_span(path, expected, &bytes, &token)) {
        log_refusal("content refused", token);
        return false;
    }
    game.path = NULL;
    game.data = bytes;
    game.size = expected;
    game.meta = NULL;
    loaded = diagnostic ? load_diagnostic(&game) : load_seam(&game);
    free(bytes);
    return loaded;
}

static bool load_path(const char *path)
{
    if (path_has_extension(path, "cue")) {
        return load_cue_path(path);
    }
    if (path_has_extension(path, "ovb")) {
        return load_ovb_path(path);
    }
    if (path_has_extension(path, "ovd")) {
        return load_data_path(path, (size_t)PCFX_DIAG_TRACK_SIZE, true);
    }
    if (path_has_extension(path, "ovm")) {
        return load_data_path(path, (size_t)PCFX_ROM_SIZE, false);
    }
    if (path_has_extension(path, "bin")) {
        log_refusal("content refused", "bare-bin");
        return false;
    }
    log_refusal("content refused", "unsupported-extension");
    return false;
}

bool retro_load_game(const struct retro_game_info *game)
{
    enum retro_pixel_format pixel_format = RETRO_PIXEL_FORMAT_XRGB8888;

    if (game == NULL) {
        log_message(RETRO_LOG_WARN,
                    "Ovadrive rejected content: missing game info");
        return false;
    }
    if (environment_callback == NULL ||
        !environment_callback(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT,
                              &pixel_format)) {
        log_message(RETRO_LOG_WARN,
                    "Ovadrive requires frontend XRGB8888 pixel support");
        return false;
    }

    /* A non-NULL data span is the direct ABI test route and routes by content
     * bytes. The frontend route has need_fullpath set, so it supplies a path
     * and no data. */
    if (game->data != NULL) {
        if (game->size == 0U) {
            log_message(RETRO_LOG_WARN,
                        "Ovadrive rejected content: missing in-memory data span");
            return false;
        }
        if (game->size == PCFX_DIAG_TRACK_SIZE &&
            memcmp(game->data, diagnostic_magic, sizeof(diagnostic_magic)) ==
                0) {
            return load_diagnostic(game);
        }
        if (game->size == (size_t)PCFX_ROM_SIZE &&
            memcmp(game->data, seam_magic, sizeof(seam_magic)) == 0) {
            return load_seam(game);
        }
        reject_content();
        return false;
    }
    if (game->path == NULL) {
        log_message(RETRO_LOG_WARN,
                    "Ovadrive rejected content: missing path and data span");
        return false;
    }
    return load_path(game->path);
}

bool retro_load_game_special(unsigned game_type,
                             const struct retro_game_info *info,
                             size_t num_info)
{
    (void)game_type;
    (void)info;
    (void)num_info;
    return false;
}

void retro_unload_game(void)
{
    activate_content(ACTIVE_NONE, NULL, NULL, NULL, NULL, NULL);
}

unsigned retro_get_region(void)
{
    return RETRO_REGION_NTSC;
}

void *retro_get_memory_data(unsigned id)
{
    (void)id;
    return NULL;
}

size_t retro_get_memory_size(unsigned id)
{
    (void)id;
    return 0U;
}

#ifdef OVADRIVE_TEST
/* Test-only view of the live machine, so a witness can prove what the polled
 * pad word did without reading guest state. The production object carries no
 * accessor. */
const struct pcfx_machine *ovadrive_test_active_machine(void)
{
    return active_machine;
}
#endif
