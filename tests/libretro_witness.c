#include "authored_seam_fixture.h"
#include "authored_track.h"
#include "libretro.h"
#include "pcfx_machine.h"

#include <stdbool.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXPECTED_NEUTRAL_PIXEL UINT32_C(0xff000000)
#define EXPECTED_MUTATED_PIXEL UINT32_C(0xff010101)
#define EXPECTED_NEUTRAL_PCM INT16_C(-8192)
#define EXPECTED_HIGH_PCM INT16_C(7680)
#define EXPECTED_AUDIO_FRAMES 800U
/* Select is pad bit 4, the low-byte bit that moves the diagnostic palette. */
#define EXPECTED_SELECT_PIXEL UINT32_C(0xff101010)
#define EXPECTED_PRESSED_PIXEL UINT32_C(0xffffffff)

struct host_state {
    bool accept_xrgb8888;
    uint32_t input_mask;
    uint32_t delivered_mask; /* What the last poll latched. */
    bool input_late;         /* A planted host one call behind. */
    uint32_t previous_mask;
    unsigned pixel_format_requests;
    const struct retro_input_descriptor *descriptors;
    unsigned input_polls;
    unsigned input_queries;
    unsigned video_calls;
    unsigned audio_batch_calls;
    unsigned audio_sample_calls;
    unsigned log_calls;
    enum retro_log_level last_log_level;
    unsigned video_width;
    unsigned video_height;
    size_t video_pitch;
    uint32_t first_pixel;
    /* The whole delivered frame, copied into host-owned storage. Sized for the
     * seam's fixed maximum; diagnostic cases read only the first 32x24 words. */
    uint32_t frame[PCFX_VIDEO_FRAME_MAX_PIXELS];
    size_t frame_pixels;
    bool frame_uniform;
    size_t audio_frames;
    bool audio_partial; /* Accept at most audio_accept frames per call. */
    size_t audio_accept;
    int16_t first_left;
    int16_t first_right;
    int16_t last_sample_left;
    int16_t last_sample_right;
    int16_t audio_samples[EXPECTED_AUDIO_FRAMES * 2U];
    char last_log[192];
};

static struct host_state host;
/* The expected seam frame retained from the happy-path case, so the
 * wrong-palette control can be compared word by word. */
static uint32_t seam_expected_frame[PCFX_VIDEO_FRAME_MAX_PIXELS];
static unsigned test_number;
static unsigned failures;

static void report_test(const char *name, bool passed)
{
    ++test_number;
    printf("%s %u - %s\n", passed ? "ok" : "not ok", test_number, name);
    if (!passed) {
        ++failures;
    }
}

static void RETRO_CALLCONV host_log(enum retro_log_level level,
                                    const char *format,
                                    ...)
{
    va_list arguments;
    host.last_log_level = level;
    ++host.log_calls;
    va_start(arguments, format);
    (void)vsnprintf(host.last_log, sizeof(host.last_log), format, arguments);
    va_end(arguments);
}

static bool RETRO_CALLCONV host_environment(unsigned command, void *data)
{
    if (command == RETRO_ENVIRONMENT_GET_LOG_INTERFACE && data != NULL) {
        struct retro_log_callback *log_interface =
            (struct retro_log_callback *)data;
        log_interface->log = host_log;
        return true;
    }
    if (command == RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS && data != NULL) {
        host.descriptors = (const struct retro_input_descriptor *)data;
        return true;
    }
    if (command != RETRO_ENVIRONMENT_SET_PIXEL_FORMAT || data == NULL) {
        return false;
    }
    ++host.pixel_format_requests;
    return *(const enum retro_pixel_format *)data ==
               RETRO_PIXEL_FORMAT_XRGB8888 &&
           host.accept_xrgb8888;
}

static void RETRO_CALLCONV host_video_refresh(const void *data,
                                              unsigned width,
                                              unsigned height,
                                              size_t pitch)
{
    ++host.video_calls;
    host.video_width = width;
    host.video_height = height;
    host.video_pitch = pitch;
    host.first_pixel = 0U;
    host.frame_pixels = 0U;
    host.frame_uniform = false;
    if (data != NULL && width != 0U && height != 0U &&
        pitch >= sizeof(host.first_pixel)) {
        memcpy(&host.first_pixel, data, sizeof(host.first_pixel));
        if ((size_t)width * height <=
                sizeof(host.frame) / sizeof(host.frame[0]) &&
            pitch >= (size_t)width * sizeof(host.frame[0])) {
            const unsigned char *bytes = (const unsigned char *)data;
            unsigned row;
            size_t index;
            for (row = 0U; row < height; ++row) {
                memcpy(&host.frame[(size_t)row * width],
                       bytes + (size_t)row * pitch,
                       (size_t)width * sizeof(host.frame[0]));
            }
            host.frame_pixels = (size_t)width * height;
            host.frame_uniform = host.frame_pixels != 0U;
            for (index = 1U; index < host.frame_pixels; ++index) {
                if (host.frame[index] != host.frame[0]) {
                    host.frame_uniform = false;
                }
            }
        }
    }
}

static void RETRO_CALLCONV host_audio_sample(int16_t left, int16_t right)
{
    if (host.audio_sample_calls == 0U) {
        host.first_left = left;
        host.first_right = right;
    }
    ++host.audio_sample_calls;
    host.last_sample_left = left;
    host.last_sample_right = right;
    if (host.audio_sample_calls <= EXPECTED_AUDIO_FRAMES) {
        size_t frame = host.audio_sample_calls - 1U;
        host.audio_samples[frame * 2U] = left;
        host.audio_samples[frame * 2U + 1U] = right;
    }
}

static size_t RETRO_CALLCONV host_audio_sample_batch(const int16_t *data,
                                                    size_t frames)
{
    ++host.audio_batch_calls;
    if (host.audio_partial) {
        size_t taken = frames < host.audio_accept ? frames : host.audio_accept;
        if (data == NULL || taken > EXPECTED_AUDIO_FRAMES - host.audio_frames) {
            return 0U;
        }
        memcpy(&host.audio_samples[host.audio_frames * 2U], data,
               taken * 2U * sizeof(host.audio_samples[0]));
        host.audio_frames += taken;
        return taken;
    }
    host.audio_frames = frames;
    host.first_left = 0;
    host.first_right = 0;
    if (data != NULL && frames != 0U) {
        host.first_left = data[0];
        host.first_right = data[1];
        if (frames <= EXPECTED_AUDIO_FRAMES) {
            memcpy(host.audio_samples, data,
                   frames * 2U * sizeof(host.audio_samples[0]));
        }
    }
    return frames;
}

static void RETRO_CALLCONV host_input_poll(void)
{
    ++host.input_polls;
    host.delivered_mask = host.input_late ? host.previous_mask
                                          : host.input_mask;
    host.previous_mask = host.input_mask;
}

static int16_t RETRO_CALLCONV host_input_state(unsigned port,
                                              unsigned device,
                                              unsigned index,
                                              unsigned id)
{
    static const unsigned ids[12] = {
        RETRO_DEVICE_ID_JOYPAD_A,
        RETRO_DEVICE_ID_JOYPAD_B,
        RETRO_DEVICE_ID_JOYPAD_X,
        RETRO_DEVICE_ID_JOYPAD_Y,
        RETRO_DEVICE_ID_JOYPAD_L,
        RETRO_DEVICE_ID_JOYPAD_R,
        RETRO_DEVICE_ID_JOYPAD_SELECT,
        RETRO_DEVICE_ID_JOYPAD_START,
        RETRO_DEVICE_ID_JOYPAD_UP,
        RETRO_DEVICE_ID_JOYPAD_DOWN,
        RETRO_DEVICE_ID_JOYPAD_LEFT,
        RETRO_DEVICE_ID_JOYPAD_RIGHT
    };
    unsigned bit;

    ++host.input_queries;
    if (port != 0U || device != RETRO_DEVICE_JOYPAD || index != 0U) {
        return 0;
    }
    for (bit = 0U; bit < 12U; ++bit) {
        if (id == ids[bit]) {
            return (host.delivered_mask & (UINT32_C(1) << bit)) != 0U ? 1 : 0;
        }
    }
    return 0;
}

static void clear_outputs(void)
{
    host.video_calls = 0U;
    host.audio_batch_calls = 0U;
    host.audio_sample_calls = 0U;
    host.video_width = 0U;
    host.video_height = 0U;
    host.video_pitch = 0U;
    host.first_pixel = 0U;
    host.frame_pixels = 0U;
    host.frame_uniform = false;
    host.audio_frames = 0U;
    host.first_left = 0;
    host.first_right = 0;
    host.last_sample_left = 0;
    host.last_sample_right = 0;
    memset(host.audio_samples, 0, sizeof(host.audio_samples));
}

static bool delivered_frame_is_uniform(uint32_t expected)
{
    size_t index;

    if (host.frame_pixels !=
            (size_t)PCFX_DIAG_FRAME_WIDTH * PCFX_DIAG_FRAME_HEIGHT ||
        !host.frame_uniform) {
        return false;
    }
    for (index = 0U; index < host.frame_pixels; ++index) {
        if (host.frame[index] != expected) {
            return false;
        }
    }
    return true;
}

/* How many words of the last delivered frame equal value. */
static size_t count_frame_word(uint32_t value)
{
    size_t count = 0U;
    size_t index;

    for (index = 0U; index < host.frame_pixels; ++index) {
        if (host.frame[index] == value) {
            ++count;
        }
    }
    return count;
}

static bool captured_pcm_is_square_stereo(void)
{
    bool found_low = false;
    bool found_high = false;
    size_t frame;

    if (host.audio_frames != EXPECTED_AUDIO_FRAMES) {
        return false;
    }
    for (frame = 0U; frame < host.audio_frames; ++frame) {
        int16_t left = host.audio_samples[frame * 2U];
        int16_t right = host.audio_samples[frame * 2U + 1U];
        if (left != right ||
            (left != EXPECTED_NEUTRAL_PCM && left != EXPECTED_HIGH_PCM)) {
            return false;
        }
        found_low = found_low || left == EXPECTED_NEUTRAL_PCM;
        found_high = found_high || left == EXPECTED_HIGH_PCM;
    }
    return found_low && found_high;
}

/* A zero-frequency guest holds one wave index for the whole render, so every
 * sample equals the first. */
static bool captured_pcm_is_constant(void)
{
    size_t frame;

    if (host.audio_frames != EXPECTED_AUDIO_FRAMES) {
        return false;
    }
    for (frame = 0U; frame < host.audio_frames; ++frame) {
        if (host.audio_samples[frame * 2U] != host.first_left ||
            host.audio_samples[frame * 2U + 1U] != host.first_left) {
            return false;
        }
    }
    return true;
}

static bool load_track(const uint8_t *track, size_t size)
{
    const struct retro_game_info game = {NULL, track, size, NULL};
    return retro_load_game(&game);
}

static bool test_system_contract_and_format_gate(uint8_t *track)
{
    struct retro_system_info system_info;
    struct retro_game_info game = {NULL, track, AUTHORED_TRACK_SIZE, NULL};

    memset(&system_info, 0, sizeof(system_info));
    retro_get_system_info(&system_info);
    host.accept_xrgb8888 = false;
    clear_outputs();
    if (system_info.library_name == NULL ||
        strcmp(system_info.library_name, "Ovadrive") != 0 ||
        system_info.library_version == NULL ||
        strcmp(system_info.library_version, OVADRIVE_VERSION) != 0 ||
        system_info.valid_extensions == NULL ||
        strcmp(system_info.valid_extensions, "cue|ovb|ovd|ovm") != 0 ||
        !system_info.need_fullpath || !system_info.block_extract ||
        retro_api_version() != RETRO_API_VERSION ||
        retro_load_game(&game) || host.pixel_format_requests != 1U ||
        host.video_calls != 0U || host.audio_batch_calls != 0U ||
        host.log_calls == 0U || host.last_log_level != RETRO_LOG_WARN ||
        strstr(host.last_log, "XRGB8888") == NULL ||
        strchr(host.last_log, '/') != NULL) {
        return false;
    }
    retro_run();
    return host.video_calls == 0U && host.audio_batch_calls == 0U;
}

/* The press must show in the very call that polls it. */
static bool press_shows_in_the_same_call(void)
{
    host.input_mask = UINT32_C(1) << 6; /* Select, delivered bit 6. */
    retro_run();
    return host.first_pixel == EXPECTED_SELECT_PIXEL;
}

static bool test_late_input_is_caught(void)
{
    bool passed = true;

    for (unsigned late = 0U; late < 2U; ++late) {
        host.input_mask = 0U;
        host.previous_mask = 0U;
        host.input_late = late != 0U;
        retro_reset();
        retro_run();
        passed = passed && host.first_pixel == EXPECTED_NEUTRAL_PIXEL;
        if (late == 0U) {
            passed = passed && press_shows_in_the_same_call();
        } else {
            passed = passed && !press_shows_in_the_same_call() &&
                     host.first_pixel == EXPECTED_NEUTRAL_PIXEL;
            retro_run();
            passed = passed && host.first_pixel == EXPECTED_SELECT_PIXEL;
        }
    }
    host.input_late = false;
    host.input_mask = 0U;
    retro_reset();
    return passed;
}

static bool test_load_run_input_reset_and_audio(uint8_t *track)
{
    /* The pixel each mapped id produces: palette = ((pad_word & 0x00ff) << 8)
     * | 0x0088, luma = palette >> 8, pixel = 0xff000000 | luma * 0x010101. */
    static const uint32_t button_pixels[12] = {
        UINT32_C(0xff000000), /* A  I    0x0800 */
        UINT32_C(0xff000000), /* B  II   0x0400 */
        UINT32_C(0xff000000), /* X  III  0x0200 */
        UINT32_C(0xff404040), /* Y  IV   0x0040 */
        UINT32_C(0xff808080), /* L  V    0x0080 */
        UINT32_C(0xff000000), /* R  VI   0x0100 */
        UINT32_C(0xff101010), /* Select  0x0010 */
        UINT32_C(0xff202020), /* Start   0x0020 */
        UINT32_C(0xff010101), /* Up      0x0001 */
        UINT32_C(0xff020202), /* Down    0x0002 */
        UINT32_C(0xff040404), /* Left    0x0004 */
        UINT32_C(0xff080808)  /* Right   0x0008 */
    };
    struct retro_system_av_info av_info;
    uint32_t neutral_pixel;
    int16_t neutral_pcm;
    unsigned button;

    host.accept_xrgb8888 = true;
    host.input_mask = 0U;
    clear_outputs();
    if (!load_track(track, AUTHORED_TRACK_SIZE)) {
        return false;
    }
    memset(&av_info, 0, sizeof(av_info));
    retro_get_system_av_info(&av_info);
    if (av_info.geometry.base_width != 32U ||
        av_info.geometry.base_height != 24U ||
        av_info.geometry.max_width != 512U ||
        av_info.geometry.max_height != 480U ||
        av_info.timing.sample_rate != 48000.0 ||
        av_info.timing.fps != 60.0) {
        return false;
    }

    retro_run();
    neutral_pixel = host.first_pixel;
    neutral_pcm = host.first_left;
    if (host.video_calls != 1U || host.audio_batch_calls != 1U ||
        host.video_width != 32U || host.video_height != 24U ||
        host.video_pitch != 32U * sizeof(uint32_t) ||
        neutral_pixel != EXPECTED_NEUTRAL_PIXEL ||
        !delivered_frame_is_uniform(EXPECTED_NEUTRAL_PIXEL) ||
        host.audio_frames != EXPECTED_AUDIO_FRAMES ||
        neutral_pcm != EXPECTED_NEUTRAL_PCM ||
        host.first_right != EXPECTED_NEUTRAL_PCM ||
        host.audio_samples[2U * 256U] != EXPECTED_HIGH_PCM ||
        !captured_pcm_is_square_stereo()) {
        return false;
    }

    for (button = 0U; button < 12U; ++button) {
        bool audio_ok;

        host.input_mask = UINT32_C(1) << button;
        retro_run();
        /* The guest frequency is (0x80 + pad_low) & 0xff. L (0x0080) wraps it
         * to zero, so its PCM is one constant sample; every other mapped bit
         * leaves a square wave. */
        audio_ok = button == 4U ? captured_pcm_is_constant()
                                : captured_pcm_is_square_stereo();
        if (host.video_calls != button + 2U ||
            host.audio_batch_calls != button + 2U ||
            host.first_pixel != button_pixels[button] ||
            !delivered_frame_is_uniform(button_pixels[button]) ||
            host.audio_frames != EXPECTED_AUDIO_FRAMES ||
            host.first_left != host.first_right || !audio_ok) {
            return false;
        }
    }

    host.input_mask = UINT32_C(0x0fff);
    retro_run();
    if (host.video_calls != 14U || host.audio_batch_calls != 14U ||
        host.first_pixel != EXPECTED_PRESSED_PIXEL ||
        host.audio_frames != EXPECTED_AUDIO_FRAMES ||
        host.first_left != host.first_right ||
        !captured_pcm_is_square_stereo() || host.input_polls < 14U ||
        host.input_queries < 168U) {
        return false;
    }

    retro_reset();
    host.input_mask = 0U;
    clear_outputs();
    retro_run();
    if (host.video_calls != 1U || host.audio_batch_calls != 1U ||
        host.first_pixel != neutral_pixel || host.first_left != neutral_pcm ||
        host.first_right != neutral_pcm ||
        host.audio_samples[2U * 256U] != EXPECTED_HIGH_PCM ||
        !captured_pcm_is_square_stereo()) {
        return false;
    }

    retro_reset();
    retro_set_audio_sample_batch(NULL);
    clear_outputs();
    retro_run();
    retro_set_audio_sample_batch(host_audio_sample_batch);
    return host.video_calls == 1U && host.audio_batch_calls == 0U &&
           host.audio_sample_calls == EXPECTED_AUDIO_FRAMES &&
           host.first_pixel == neutral_pixel &&
           host.first_left == EXPECTED_NEUTRAL_PCM &&
           host.first_right == EXPECTED_NEUTRAL_PCM &&
           host.last_sample_left == EXPECTED_HIGH_PCM &&
           host.last_sample_right == EXPECTED_HIGH_PCM &&
           host.audio_samples[2U * 256U] == EXPECTED_HIGH_PCM;
}

static bool test_partial_audio_writes(void)
{
    int16_t whole[EXPECTED_AUDIO_FRAMES * 2U];
    bool delivered;
    bool refused;

    host.input_mask = 0U;
    retro_reset();
    clear_outputs();
    retro_run();
    memcpy(whole, host.audio_samples, sizeof(whole));

    host.audio_partial = true;
    host.audio_accept = 100U;
    retro_reset();
    clear_outputs();
    retro_run();
    delivered = host.audio_batch_calls == 8U &&
                host.audio_frames == EXPECTED_AUDIO_FRAMES &&
                memcmp(host.audio_samples, whole, sizeof(whole)) == 0;

    /* A frontend that takes nothing ends the delivery. */
    host.audio_accept = 0U;
    clear_outputs();
    retro_run();
    refused = host.audio_batch_calls == 1U && host.audio_frames == 0U;
    host.audio_partial = false;
    return delivered && refused;
}

static bool test_bad_replacements_preserve_active_game(uint8_t *track)
{
    static const uint32_t input_sequence[3] = {
        UINT32_C(0), UINT32_C(1), UINT32_C(2)
    };
    uint8_t wrong_magic[AUTHORED_TRACK_SIZE];
    uint32_t baseline_pixels[3];
    int16_t baseline_audio[3][EXPECTED_AUDIO_FRAMES * 2U];
    unsigned run;

    memcpy(wrong_magic, track, sizeof(wrong_magic));
    wrong_magic[0] ^= UINT8_C(1);
    host.accept_xrgb8888 = true;
    if (!load_track(track, AUTHORED_TRACK_SIZE)) {
        return false;
    }
    retro_reset();
    clear_outputs();
    for (run = 0U; run < 3U; ++run) {
        host.input_mask = input_sequence[run];
        retro_run();
        if (host.video_calls != run + 1U ||
            host.audio_batch_calls != run + 1U ||
            host.audio_frames != EXPECTED_AUDIO_FRAMES ||
            !captured_pcm_is_square_stereo()) {
            return false;
        }
        baseline_pixels[run] = host.first_pixel;
        memcpy(baseline_audio[run], host.audio_samples,
               sizeof(baseline_audio[run]));
    }

    /* Rejections must leave the persistent guest scan and PSG phase intact. */
    retro_reset();
    clear_outputs();
    for (run = 0U; run < 3U; ++run) {
        if (run == 1U && load_track(track, AUTHORED_TRACK_SIZE - 1U)) {
            return false;
        }
        if (run == 2U && load_track(wrong_magic, sizeof(wrong_magic))) {
            return false;
        }
        if (run != 0U &&
            (host.last_log_level != RETRO_LOG_WARN ||
             strstr(host.last_log, "4096-byte OVADRIVE") == NULL ||
             strchr(host.last_log, '/') != NULL)) {
            return false;
        }
        host.input_mask = input_sequence[run];
        retro_run();
        if (host.video_calls != run + 1U ||
            host.audio_batch_calls != run + 1U ||
            host.audio_frames != EXPECTED_AUDIO_FRAMES ||
            host.first_pixel != baseline_pixels[run] ||
            memcmp(host.audio_samples, baseline_audio[run],
                   sizeof(baseline_audio[run])) != 0) {
            return false;
        }
    }
    return true;
}

static bool test_mutated_track_changes_guest_output(uint8_t *track)
{
    track[AUTHORED_SECTOR_SIZE + 73U] = UINT8_C(0x59);
    if (!load_track(track, AUTHORED_TRACK_SIZE)) {
        return false;
    }
    host.input_mask = 0U;
    clear_outputs();
    retro_run();
    return host.video_calls == 1U && host.audio_batch_calls == 1U &&
           host.first_pixel == EXPECTED_MUTATED_PIXEL &&
           host.first_pixel != EXPECTED_NEUTRAL_PIXEL;
}

/* Exactly the port-0 joypad buttons the core reads, each named once. */
static bool test_input_descriptors(void)
{
    const uint32_t wanted = UINT32_C(1) << RETRO_DEVICE_ID_JOYPAD_A |
                            UINT32_C(1) << RETRO_DEVICE_ID_JOYPAD_B |
                            UINT32_C(1) << RETRO_DEVICE_ID_JOYPAD_X |
                            UINT32_C(1) << RETRO_DEVICE_ID_JOYPAD_Y |
                            UINT32_C(1) << RETRO_DEVICE_ID_JOYPAD_L |
                            UINT32_C(1) << RETRO_DEVICE_ID_JOYPAD_R |
                            UINT32_C(1) << RETRO_DEVICE_ID_JOYPAD_SELECT |
                            UINT32_C(1) << RETRO_DEVICE_ID_JOYPAD_START |
                            UINT32_C(1) << RETRO_DEVICE_ID_JOYPAD_UP |
                            UINT32_C(1) << RETRO_DEVICE_ID_JOYPAD_DOWN |
                            UINT32_C(1) << RETRO_DEVICE_ID_JOYPAD_LEFT |
                            UINT32_C(1) << RETRO_DEVICE_ID_JOYPAD_RIGHT;
    const struct retro_input_descriptor *entry = host.descriptors;
    uint32_t named = 0U;

    if (entry == NULL) {
        return false;
    }
    for (; entry->description != NULL; ++entry) {
        if (entry->port != 0U || entry->device != RETRO_DEVICE_JOYPAD ||
            entry->index != 0U || entry->id >= 32U ||
            (named & UINT32_C(1) << entry->id) != 0U) {
            return false;
        }
        named |= UINT32_C(1) << entry->id;
    }
    return named == wanted;
}

/* A seam frame at the fixed maximum: exact geometry, pitch, first word, the
 * measured two-colour split and the silent PCM pacing. */
static bool seam_output_is(uint32_t backdrop)
{
    return host.video_calls == 1U &&
           host.video_width == PCFX_VIDEO_FRAME_MAX_WIDTH &&
           host.video_height == PCFX_VIDEO_FRAME_MAX_HEIGHT &&
           host.video_pitch ==
               (size_t)PCFX_VIDEO_FRAME_MAX_WIDTH * sizeof(uint32_t) &&
           host.frame_pixels == PCFX_VIDEO_FRAME_MAX_PIXELS &&
           host.first_pixel == backdrop &&
           count_frame_word(backdrop) == 30720U &&
           count_frame_word(UINT32_C(0x00808080)) == 215040U &&
           host.audio_frames == EXPECTED_AUDIO_FRAMES &&
           host.first_left == 0 && host.first_right == 0;
}

static bool test_seam_content_delivers_frame(void)
{
    uint8_t *rom = (uint8_t *)malloc(AUTHORED_SEAM_ROM_SIZE);
    struct retro_system_av_info av_info;
    bool passed;

    if (rom == NULL || !authored_seam_fixture_build(rom, 0U)) {
        free(rom);
        return false;
    }
    host.accept_xrgb8888 = true;
    host.input_mask = 0U;
    clear_outputs();
    if (!load_track(rom, AUTHORED_SEAM_ROM_SIZE)) {
        free(rom);
        return false;
    }
    /* The frontend sizes its video driver and recording stream from this call
     * after load, so seam content must report 512x480 as its base geometry. */
    memset(&av_info, 0, sizeof(av_info));
    retro_get_system_av_info(&av_info);
    if (av_info.geometry.base_width != PCFX_VIDEO_FRAME_MAX_WIDTH ||
        av_info.geometry.base_height != PCFX_VIDEO_FRAME_MAX_HEIGHT ||
        av_info.geometry.max_width != PCFX_VIDEO_FRAME_MAX_WIDTH ||
        av_info.geometry.max_height != PCFX_VIDEO_FRAME_MAX_HEIGHT ||
        av_info.geometry.aspect_ratio !=
            (float)PCFX_VIDEO_FRAME_MAX_WIDTH /
                (float)PCFX_VIDEO_FRAME_MAX_HEIGHT) {
        free(rom);
        return false;
    }
    retro_run();
    passed = seam_output_is(UINT32_C(0x00404040));
    if (passed) {
        memcpy(seam_expected_frame, host.frame, sizeof(seam_expected_frame));
    }
    /* A second call composes another frame and delivers it identically. */
    clear_outputs();
    retro_run();
    passed = passed && seam_output_is(UINT32_C(0x00404040));
    free(rom);
    return passed;
}

/* A seam-to-seam load and a diagnostic-after-seam load must each leave exactly
 * one content path live and render the newly loaded content. */
static bool test_seam_replacement_leaves_one_path(uint8_t *track)
{
    uint8_t *expected = (uint8_t *)malloc(AUTHORED_SEAM_ROM_SIZE);
    uint8_t *control = (uint8_t *)malloc(AUTHORED_SEAM_ROM_SIZE);
    bool passed;

    if (expected == NULL || control == NULL ||
        !authored_seam_fixture_build(expected, 0U) ||
        !authored_seam_fixture_build(control, 1U)) {
        free(control);
        free(expected);
        return false;
    }
    host.accept_xrgb8888 = true;
    host.input_mask = 0U;
    passed = load_track(expected, AUTHORED_SEAM_ROM_SIZE) &&
             load_track(control, AUTHORED_SEAM_ROM_SIZE);
    clear_outputs();
    retro_run();
    passed = passed && seam_output_is(UINT32_C(0x00C0C0C0));
    /* main builds the track once, and the admitted-sector case rewrote that
     * same array in place without restoring it. */
    authored_track_build(track);
    passed = passed && load_track(track, AUTHORED_TRACK_SIZE);
    /* The diagnostic reports its own 32x24 base geometry again after the
     * seam session, so the frontend is never left sized for 512x480. */
    {
        struct retro_system_av_info av_info;
        memset(&av_info, 0, sizeof(av_info));
        retro_get_system_av_info(&av_info);
        passed = passed &&
                 av_info.geometry.base_width == PCFX_DIAG_FRAME_WIDTH &&
                 av_info.geometry.base_height == PCFX_DIAG_FRAME_HEIGHT &&
                 av_info.geometry.max_width == PCFX_VIDEO_FRAME_MAX_WIDTH &&
                 av_info.geometry.max_height == PCFX_VIDEO_FRAME_MAX_HEIGHT;
    }
    clear_outputs();
    retro_run();
    passed = passed && host.video_calls == 1U &&
             host.audio_batch_calls == 1U &&
             host.video_width == PCFX_DIAG_FRAME_WIDTH &&
             host.video_height == PCFX_DIAG_FRAME_HEIGHT &&
             host.video_pitch ==
                 (size_t)PCFX_DIAG_FRAME_WIDTH * sizeof(uint32_t) &&
             host.frame_pixels ==
                 (size_t)PCFX_DIAG_FRAME_WIDTH * PCFX_DIAG_FRAME_HEIGHT &&
             host.first_pixel == EXPECTED_NEUTRAL_PIXEL &&
             delivered_frame_is_uniform(EXPECTED_NEUTRAL_PIXEL) &&
             host.audio_frames == EXPECTED_AUDIO_FRAMES;
    free(control);
    free(expected);
    return passed;
}

/* The control differs from the retained expected frame in exactly the backdrop
 * band, and every differing word is attributable to palette entry 0 alone.
 * Leaves the control session active for the refusal case. */
static bool test_wrong_palette_control(void)
{
    uint8_t *rom = (uint8_t *)malloc(AUTHORED_SEAM_ROM_SIZE);
    size_t differing = 0U;
    bool attributable = true;
    bool passed;
    size_t index;

    if (rom == NULL || !authored_seam_fixture_build(rom, 1U)) {
        free(rom);
        return false;
    }
    host.accept_xrgb8888 = true;
    host.input_mask = 0U;
    clear_outputs();
    passed = load_track(rom, AUTHORED_SEAM_ROM_SIZE);
    free(rom);
    if (!passed) {
        return false;
    }
    retro_run();
    passed = seam_output_is(UINT32_C(0x00C0C0C0));
    if (passed) {
        for (index = 0U; index < PCFX_VIDEO_FRAME_MAX_PIXELS; ++index) {
            if (host.frame[index] != seam_expected_frame[index]) {
                ++differing;
                if (seam_expected_frame[index] != UINT32_C(0x00404040) ||
                    host.frame[index] != UINT32_C(0x00C0C0C0)) {
                    attributable = false;
                }
            }
        }
        passed = differing == 30720U && attributable;
    }
    return passed;
}

/* A 1 MiB image without the authored magic is refused path-free and must leave
 * the active control seam session rendering; teardown then suppresses output. */
static bool test_magicless_seam_is_refused(void)
{
    uint8_t *rom = (uint8_t *)malloc(AUTHORED_SEAM_ROM_SIZE);
    bool passed;

    if (rom == NULL || !authored_seam_fixture_build(rom, 0U)) {
        free(rom);
        return false;
    }
    rom[0] = (uint8_t)(rom[0] ^ UINT8_C(1));
    clear_outputs();
    passed = !load_track(rom, AUTHORED_SEAM_ROM_SIZE) &&
             host.last_log_level == RETRO_LOG_WARN &&
             strstr(host.last_log, "OVASEAM1") != NULL &&
             strchr(host.last_log, '/') == NULL;
    free(rom);
    clear_outputs();
    retro_run();
    passed = passed && seam_output_is(UINT32_C(0x00C0C0C0));
    retro_unload_game();
    clear_outputs();
    retro_run();
    return passed && host.video_calls == 0U && host.audio_batch_calls == 0U &&
           host.audio_sample_calls == 0U;
}

static bool test_unload_suppresses_output(void)
{
    unsigned frames_before = host.video_calls;
    unsigned audio_before = host.audio_batch_calls;

    retro_unload_game();
    retro_run();
    return host.video_calls == frames_before &&
           host.audio_batch_calls == audio_before;
}

int main(void)
{
    uint8_t track[AUTHORED_TRACK_SIZE];
    bool system_ok;
    bool run_ok;
    bool replacements_ok;
    bool mutation_ok;
    bool unload_ok;

    memset(&host, 0, sizeof(host));
    retro_set_environment(host_environment);
    retro_set_video_refresh(host_video_refresh);
    retro_set_audio_sample(host_audio_sample);
    retro_set_audio_sample_batch(host_audio_sample_batch);
    retro_set_input_poll(host_input_poll);
    retro_set_input_state(host_input_state);
    retro_init();
    authored_track_build(track);

    system_ok = test_system_contract_and_format_gate(track);
    report_test("system contract and XRGB8888 refusal", system_ok);
    run_ok = test_load_run_input_reset_and_audio(track);
    report_test("memory load routes neutral and pressed A/V through callbacks",
                run_ok);
    if (!run_ok) {
        printf("# callbacks video=%u audio_batch=%u audio_sample=%u "
               "pixel=0x%08x pcm=(%d,%d) frames=%zu polls=%u queries=%u\n",
               host.video_calls, host.audio_batch_calls,
               host.audio_sample_calls, host.first_pixel, host.first_left,
               host.first_right, host.audio_frames, host.input_polls,
               host.input_queries);
    }
    report_test("a press shows in its own call, and a late host is caught",
                run_ok && test_late_input_is_caught());
    report_test("partial audio batch writes deliver every frame in order",
                run_ok && test_partial_audio_writes());
    replacements_ok = run_ok && test_bad_replacements_preserve_active_game(track);
    report_test("malformed replacements preserve the running diagnostic",
                replacements_ok);
    report_test("content load names the buttons the core reads",
                test_input_descriptors());
    mutation_ok = replacements_ok && test_mutated_track_changes_guest_output(track);
    report_test("admitted sector mutation changes guest-derived output",
                mutation_ok);
    unload_ok = mutation_ok && test_unload_suppresses_output();
    report_test("unload suppresses later frame and audio callbacks", unload_ok);

    report_test("unsupported optional ABI capabilities fail honestly",
                !retro_load_game_special(0U, NULL, 0U) &&
                    retro_serialize_size() == 0U &&
                    !retro_serialize(NULL, 0U) &&
                    !retro_unserialize(NULL, 0U) &&
                    retro_get_memory_data(0U) == NULL &&
                    retro_get_memory_size(0U) == 0U &&
                    retro_get_region() == RETRO_REGION_NTSC);
    report_test("serialize stays unimplemented until a real state predicate",
                retro_serialize_size() == 0U &&
                    !retro_serialize(NULL, 0U) &&
                    !retro_unserialize(NULL, 0U));
    report_test("authored seam content delivers 512x480 at pitch 2048",
                test_seam_content_delivers_frame());
    report_test("a later load releases the previous content and leaves one "
                "path active",
                test_seam_replacement_leaves_one_path(track));
    report_test("the wrong-palette variant changes exactly the backdrop",
                test_wrong_palette_control());
    report_test("a magic-less 1 MiB image is refused and keeps the seam "
                "session",
                test_magicless_seam_is_refused());
    retro_deinit();

    printf("1..%u\n", test_number);
    /* A run that checked nothing has not passed. */
    return failures == 0U && test_number != 0U ? EXIT_SUCCESS
                                             : EXIT_FAILURE;
}
