#include "libretro.h"
#include "pcfx_machine.h"

#include <inttypes.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define OVADRIVE_GUEST_INSTRUCTION_BUDGET UINT32_C(50000)

static struct pcfx_diagnostic *active_diagnostic;
static retro_environment_t environment_callback;
static retro_video_refresh_t video_callback;
static retro_audio_sample_t audio_sample_callback;
static retro_audio_sample_batch_t audio_batch_callback;
static retro_input_poll_t input_poll_callback;
static retro_input_state_t input_state_callback;
static retro_log_printf_t frontend_log_callback;
static bool guest_stop_logged;

static void log_message(enum retro_log_level level, const char *message)
{
    if (frontend_log_callback != NULL) {
        frontend_log_callback(level, "%s\n", message);
    } else {
        (void)fprintf(stderr, "%s\n", message);
    }
}

/* The port-0 buttons the core reads, with the names the frontend shows. */
static const struct {
    unsigned id;
    uint32_t mask;
    const char *description;
} buttons[] = {
    {RETRO_DEVICE_ID_JOYPAD_A, UINT32_C(1) << 0, "A"},
    {RETRO_DEVICE_ID_JOYPAD_B, UINT32_C(1) << 1, "B"},
    {RETRO_DEVICE_ID_JOYPAD_X, UINT32_C(1) << 2, "X"},
    {RETRO_DEVICE_ID_JOYPAD_Y, UINT32_C(1) << 3, "Y"},
    {RETRO_DEVICE_ID_JOYPAD_START, UINT32_C(1) << 4, "Start"}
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
    info->library_version = "0.1";
    info->valid_extensions = "ovd";
    info->need_fullpath = false;
    info->block_extract = false;
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
    if (info == NULL) {
        return;
    }
    info->geometry.base_width = PCFX_DIAG_FRAME_WIDTH;
    info->geometry.base_height = PCFX_DIAG_FRAME_HEIGHT;
    info->geometry.max_width = PCFX_DIAG_FRAME_WIDTH;
    info->geometry.max_height = PCFX_DIAG_FRAME_HEIGHT;
    info->geometry.aspect_ratio =
        (float)PCFX_DIAG_FRAME_WIDTH / (float)PCFX_DIAG_FRAME_HEIGHT;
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
    if (active_diagnostic != NULL &&
        pcfx_diagnostic_reset(active_diagnostic)) {
        guest_stop_logged = false;
    } else if (active_diagnostic != NULL) {
        log_message(RETRO_LOG_ERROR, "Ovadrive diagnostic reset failed");
    }
}

void retro_run(void)
{
    struct pcfx_diag_snapshot snapshot;
    enum pcfx_diag_state state;
    uint32_t pad_mask;
    uint32_t scans_before;
    unsigned attempt;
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
    state = PCFX_DIAG_NOT_READY;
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

bool retro_load_game(const struct retro_game_info *game)
{
    struct pcfx_diagnostic *candidate;
    struct pcfx_diagnostic *previous;
    enum retro_pixel_format pixel_format = RETRO_PIXEL_FORMAT_XRGB8888;

    if (game == NULL || game->data == NULL || game->size == 0U) {
        log_message(RETRO_LOG_WARN,
                    "Ovadrive rejected content: missing in-memory data span");
        return false;
    }
    if (environment_callback == NULL ||
        !environment_callback(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT,
                              &pixel_format)) {
        log_message(RETRO_LOG_WARN,
                    "Ovadrive requires frontend XRGB8888 pixel support");
        return false;
    }

    candidate = pcfx_diagnostic_create(PCFX_DIAG_GUEST_READ6);
    if (candidate == NULL) {
        log_message(RETRO_LOG_ERROR,
                    "Ovadrive could not allocate a diagnostic instance");
        return false;
    }
    if (!pcfx_diagnostic_load_track(candidate,
                                    (const uint8_t *)game->data,
                                    game->size)) {
        pcfx_diagnostic_destroy(candidate);
        log_message(RETRO_LOG_WARN,
                    "Ovadrive rejected content: expected a 4096-byte "
                    "OVADRIVE diagnostic track");
        return false;
    }

    previous = active_diagnostic;
    active_diagnostic = candidate;
    guest_stop_logged = false;
    pcfx_diagnostic_destroy(previous);
    describe_inputs();
    return true;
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
    pcfx_diagnostic_destroy(active_diagnostic);
    active_diagnostic = NULL;
    guest_stop_logged = false;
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
