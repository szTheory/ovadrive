#include "authored_track.h"
#include "libretro.h"

#include <stdbool.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXPECTED_NEUTRAL_PIXEL UINT32_C(0xff000000)
#define EXPECTED_PRESSED_PIXEL UINT32_C(0xffff6d00)
#define EXPECTED_MUTATED_PIXEL UINT32_C(0xff240000)
#define EXPECTED_NEUTRAL_PCM INT16_C(-8192)
#define EXPECTED_PRESSED_PCM INT16_C(7680)

struct host_state {
    bool accept_xrgb8888;
    uint32_t input_mask;
    unsigned pixel_format_requests;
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
    size_t audio_frames;
    int16_t first_left;
    int16_t first_right;
    int16_t last_sample_left;
    int16_t last_sample_right;
    char last_log[192];
};

static struct host_state host;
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
    if (data != NULL && width != 0U && height != 0U &&
        pitch >= sizeof(host.first_pixel)) {
        memcpy(&host.first_pixel, data, sizeof(host.first_pixel));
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
}

static size_t RETRO_CALLCONV host_audio_sample_batch(const int16_t *data,
                                                    size_t frames)
{
    ++host.audio_batch_calls;
    host.audio_frames = frames;
    host.first_left = 0;
    host.first_right = 0;
    if (data != NULL && frames != 0U) {
        host.first_left = data[0];
        host.first_right = data[1];
    }
    return frames;
}

static void RETRO_CALLCONV host_input_poll(void)
{
    ++host.input_polls;
}

static int16_t RETRO_CALLCONV host_input_state(unsigned port,
                                              unsigned device,
                                              unsigned index,
                                              unsigned id)
{
    static const unsigned ids[5] = {
        RETRO_DEVICE_ID_JOYPAD_A,
        RETRO_DEVICE_ID_JOYPAD_B,
        RETRO_DEVICE_ID_JOYPAD_X,
        RETRO_DEVICE_ID_JOYPAD_Y,
        RETRO_DEVICE_ID_JOYPAD_START
    };
    unsigned bit;

    ++host.input_queries;
    if (port != 0U || device != RETRO_DEVICE_JOYPAD || index != 0U) {
        return 0;
    }
    for (bit = 0U; bit < 5U; ++bit) {
        if (id == ids[bit]) {
            return (host.input_mask & (UINT32_C(1) << bit)) != 0U ? 1 : 0;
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
    host.audio_frames = 0U;
    host.first_left = 0;
    host.first_right = 0;
    host.last_sample_left = 0;
    host.last_sample_right = 0;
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
        system_info.valid_extensions == NULL ||
        strcmp(system_info.valid_extensions, "ovd") != 0 ||
        system_info.need_fullpath || retro_api_version() != RETRO_API_VERSION ||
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

static bool test_load_run_input_reset_and_audio(uint8_t *track)
{
    struct retro_system_av_info av_info;
    uint32_t neutral_pixel;
    int16_t neutral_pcm;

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
        av_info.geometry.max_width != 32U ||
        av_info.geometry.max_height != 24U ||
        av_info.timing.sample_rate != 48000.0 ||
        av_info.timing.fps != 1500.0) {
        return false;
    }

    retro_run();
    neutral_pixel = host.first_pixel;
    neutral_pcm = host.first_left;
    if (host.video_calls != 1U || host.audio_batch_calls != 1U ||
        host.video_width != 32U || host.video_height != 24U ||
        host.video_pitch != 32U * sizeof(uint32_t) ||
        neutral_pixel != EXPECTED_NEUTRAL_PIXEL ||
        host.audio_frames != 32U || neutral_pcm != EXPECTED_NEUTRAL_PCM ||
        host.first_right != EXPECTED_NEUTRAL_PCM) {
        return false;
    }

    host.input_mask = UINT32_C(0x1f);
    retro_run();
    if (host.video_calls != 2U || host.audio_batch_calls != 2U ||
        host.first_pixel != EXPECTED_PRESSED_PIXEL ||
        host.first_left != EXPECTED_PRESSED_PCM ||
        host.first_right != EXPECTED_PRESSED_PCM || host.input_polls < 2U ||
        host.input_queries < 10U) {
        return false;
    }

    retro_reset();
    host.input_mask = 0U;
    clear_outputs();
    retro_run();
    if (host.video_calls != 1U || host.audio_batch_calls != 1U ||
        host.first_pixel != neutral_pixel || host.first_left != neutral_pcm ||
        host.first_right != neutral_pcm) {
        return false;
    }

    retro_set_audio_sample_batch(NULL);
    clear_outputs();
    retro_run();
    retro_set_audio_sample_batch(host_audio_sample_batch);
    return host.video_calls == 1U && host.audio_batch_calls == 0U &&
           host.audio_sample_calls == 32U &&
           host.first_pixel == neutral_pixel &&
           host.first_left == neutral_pcm && host.first_right == neutral_pcm &&
           host.last_sample_left == neutral_pcm &&
           host.last_sample_right == neutral_pcm;
}

static bool test_bad_replacements_preserve_active_game(uint8_t *track)
{
    uint8_t wrong_magic[AUTHORED_TRACK_SIZE];
    unsigned frames_before;
    unsigned audio_before;

    frames_before = host.video_calls;
    audio_before = host.audio_batch_calls;
    if (load_track(track, AUTHORED_TRACK_SIZE - 1U)) {
        return false;
    }
    if (host.last_log_level != RETRO_LOG_WARN ||
        strstr(host.last_log, "4096-byte OVADRIVE") == NULL ||
        strchr(host.last_log, '/') != NULL) {
        return false;
    }
    retro_run();
    if (host.video_calls != frames_before + 1U ||
        host.audio_batch_calls != audio_before + 1U ||
        host.first_pixel != EXPECTED_NEUTRAL_PIXEL ||
        host.first_left != EXPECTED_NEUTRAL_PCM) {
        return false;
    }

    memcpy(wrong_magic, track, sizeof(wrong_magic));
    wrong_magic[0] ^= UINT8_C(1);
    host.input_mask = UINT32_C(0x1f);
    if (load_track(wrong_magic, sizeof(wrong_magic))) {
        return false;
    }
    if (host.last_log_level != RETRO_LOG_WARN ||
        strstr(host.last_log, "4096-byte OVADRIVE") == NULL ||
        strchr(host.last_log, '/') != NULL) {
        return false;
    }
    frames_before = host.video_calls;
    audio_before = host.audio_batch_calls;
    host.input_mask = 0U;
    retro_run();
    return host.video_calls == frames_before + 1U &&
           host.audio_batch_calls == audio_before + 1U &&
           host.first_pixel == EXPECTED_NEUTRAL_PIXEL &&
           host.first_left == EXPECTED_NEUTRAL_PCM;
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
    replacements_ok = run_ok && test_bad_replacements_preserve_active_game(track);
    report_test("malformed replacements preserve the running diagnostic",
                replacements_ok);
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
    retro_deinit();

    printf("1..%u\n", test_number);
    return failures == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
