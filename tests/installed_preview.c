#include "authored_seam_fixture.h"
#include "authored_track.h"
#include "libretro.h"
#include "pcfx_machine.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dlfcn.h>

/* The version has one tracked source, the VERSION file at the repository root,
 * supplied by the package script as -DOVADRIVE_VERSION. There is no compiled
 * default, so a build that omits the define fails here. */
#ifndef OVADRIVE_VERSION
#error "OVADRIVE_VERSION must be defined by the build (see VERSION)"
#endif

#define EXPECTED_NEUTRAL_PIXEL UINT32_C(0xff000000)
#define EXPECTED_UP_PIXEL UINT32_C(0xff010101)
#define EXPECTED_NEUTRAL_PCM INT16_C(-8192)
#define EXPECTED_HIGH_PCM INT16_C(7680)
#define EXPECTED_AUDIO_FRAMES 800U

typedef void (*set_environment_fn)(retro_environment_t);
typedef void (*set_video_refresh_fn)(retro_video_refresh_t);
typedef void (*set_audio_sample_fn)(retro_audio_sample_t);
typedef void (*set_audio_sample_batch_fn)(retro_audio_sample_batch_t);
typedef void (*set_input_poll_fn)(retro_input_poll_t);
typedef void (*set_input_state_fn)(retro_input_state_t);
typedef void (*init_fn)(void);
typedef void (*deinit_fn)(void);
typedef unsigned (*api_version_fn)(void);
typedef void (*get_system_info_fn)(struct retro_system_info *);
typedef void (*get_system_av_info_fn)(struct retro_system_av_info *);
typedef void (*reset_fn)(void);
typedef void (*run_fn)(void);
typedef bool (*load_game_fn)(const struct retro_game_info *);
typedef void (*unload_game_fn)(void);

struct core_api {
    set_environment_fn set_environment;
    set_video_refresh_fn set_video_refresh;
    set_audio_sample_fn set_audio_sample;
    set_audio_sample_batch_fn set_audio_sample_batch;
    set_input_poll_fn set_input_poll;
    set_input_state_fn set_input_state;
    init_fn init;
    deinit_fn deinit;
    api_version_fn api_version;
    get_system_info_fn get_system_info;
    get_system_av_info_fn get_system_av_info;
    reset_fn reset;
    run_fn run;
    load_game_fn load_game;
    unload_game_fn unload_game;
};

struct metadata_field {
    const char *key;
    const char *expected;
    unsigned count;
    bool matches;
};

struct host_state {
    bool accept_xrgb8888;
    uint32_t input_mask;
    unsigned pixel_format_requests;
    unsigned input_descriptors;
    unsigned video_calls;
    unsigned audio_batch_calls;
    unsigned audio_sample_calls;
    unsigned input_polls;
    unsigned input_queries;
    unsigned log_calls;
    unsigned video_width;
    unsigned video_height;
    size_t video_pitch;
    uint32_t first_pixel;
    /* The whole delivered frame, sized for the seam's fixed maximum. */
    uint32_t *frame;
    size_t frame_capacity;
    size_t frame_pixels;
    size_t audio_frames;
    int16_t samples[EXPECTED_AUDIO_FRAMES * 2U];
    enum retro_log_level last_log_level;
    char last_log[192];
};

static struct host_state host;

static bool fail(const char *reason)
{
    (void)fprintf(stderr, "installed preview smoke failed: %s\n", reason);
    return false;
}

enum fixture_kind {
    FIXTURE_DIAGNOSTIC = 0,
    FIXTURE_SEAM,
    FIXTURE_SEAM_CONTROL
};

static bool fixture_kind_parse(const char *name, enum fixture_kind *kind)
{
    if (strcmp(name, "diagnostic") == 0) {
        *kind = FIXTURE_DIAGNOSTIC;
        return true;
    }
    if (strcmp(name, "seam") == 0) {
        *kind = FIXTURE_SEAM;
        return true;
    }
    if (strcmp(name, "seam-control") == 0) {
        *kind = FIXTURE_SEAM_CONTROL;
        return true;
    }
    return false;
}

static size_t fixture_size(enum fixture_kind kind)
{
    return kind == FIXTURE_DIAGNOSTIC ? (size_t)AUTHORED_TRACK_SIZE
                                      : (size_t)AUTHORED_SEAM_ROM_SIZE;
}

/* Fills bytes (fixture_size(kind) long) from the tracked builder. */
static bool fixture_build(enum fixture_kind kind, uint8_t *bytes)
{
    if (kind == FIXTURE_DIAGNOSTIC) {
        authored_track_build(bytes);
        return true;
    }
    return authored_seam_fixture_build(bytes,
                                       kind == FIXTURE_SEAM ? 0U : 1U);
}

static bool write_fixture(enum fixture_kind kind, const char *path)
{
    size_t size = fixture_size(kind);
    uint8_t *bytes = (uint8_t *)malloc(size);
    FILE *file;
    size_t written;

    if (bytes == NULL || !fixture_build(kind, bytes)) {
        free(bytes);
        return fail("fixture output could not be prepared");
    }
    file = fopen(path, "wb");
    if (file == NULL) {
        free(bytes);
        return fail("fixture output could not be opened");
    }
    written = fwrite(bytes, 1U, size, file);
    free(bytes);
    if (fclose(file) != 0 || written != size) {
        return fail("fixture output could not be written completely");
    }
    return true;
}

static bool metadata_parse_value(char *line, const char *key,
                                 char *value, size_t value_capacity,
                                 bool *is_key)
{
    char *equals = strchr(line, '=');
    char *key_start = line;
    char *key_end;
    char *value_start;
    char *value_end;
    size_t key_length;
    size_t value_length;

    *is_key = false;
    if (equals == NULL) {
        return true;
    }
    key_end = equals;
    while (key_start < key_end && (*key_start == ' ' || *key_start == '\t')) {
        ++key_start;
    }
    while (key_end > key_start &&
           (key_end[-1] == ' ' || key_end[-1] == '\t')) {
        --key_end;
    }
    key_length = (size_t)(key_end - key_start);
    if (key_length != strlen(key) || memcmp(key_start, key, key_length) != 0) {
        return true;
    }
    *is_key = true;

    value_start = equals + 1;
    while (*value_start == ' ' || *value_start == '\t') {
        ++value_start;
    }
    if (*value_start != '"') {
        return false;
    }
    ++value_start;
    value_end = strchr(value_start, '"');
    if (value_end == NULL) {
        return false;
    }
    while (value_end[1] == ' ' || value_end[1] == '\t' ||
           value_end[1] == '\r' || value_end[1] == '\n') {
        ++value_end;
    }
    if (value_end[1] != '\0') {
        return false;
    }
    value_length = (size_t)(strchr(value_start, '"') - value_start);
    if (value_length >= value_capacity) {
        return false;
    }
    memcpy(value, value_start, value_length);
    value[value_length] = '\0';
    return true;
}

static bool metadata_read(const char *path, struct metadata_field *fields,
                          size_t field_count)
{
    char line[512];
    FILE *file = fopen(path, "rb");
    bool ok = file != NULL;

    if (file == NULL) {
        return false;
    }
    while (ok && fgets(line, sizeof(line), file) != NULL) {
        size_t index;
        size_t length = strlen(line);
        bool complete_line = length > 0U && line[length - 1U] == '\n';
        if (!complete_line && !feof(file)) {
            ok = false;
            break;
        }
        for (index = 0U; ok && index < field_count; ++index) {
            char parsed[128];
            bool is_key;
            if (!metadata_parse_value(line, fields[index].key, parsed,
                                      sizeof(parsed), &is_key)) {
                ok = false;
                break;
            }
            if (is_key) {
                ++fields[index].count;
                fields[index].matches =
                    strcmp(parsed, fields[index].expected) == 0;
            }
        }
    }
    if (ferror(file) != 0) {
        ok = false;
    }
    if (fclose(file) != 0) {
        ok = false;
    }
    return ok;
}

static bool metadata_matches_abi(const char *path,
                                 const struct retro_system_info *system_info)
{
    struct metadata_field fields[] = {
        {"display_name", "Ovadrive PC-FX Preview", 0U, false},
        {"corename", "Ovadrive", 0U, false},
        {"display_version", OVADRIVE_VERSION, 0U, false},
        {"supported_extensions", "cue|ovb|ovd|ovm", 0U, false},
        {"supports_no_game", "false", 0U, false},
        {"firmware_count", "1", 0U, false},
        {"needs_fullpath", "true", 0U, false},
        {"firmware0_desc", "PC-FX BIOS image (pcfx.rom)", 0U, false},
        {"firmware0_path", "pcfx.rom", 0U, false},
        {"firmware0_opt", "false", 0U, false},
        {"license", "Apache-2.0", 0U, false},
        {"systemname", "PC-FX", 0U, false}
    };
    size_t index;

    if (!metadata_read(path, fields, sizeof(fields) / sizeof(fields[0]))) {
        return false;
    }
    for (index = 0U; index < sizeof(fields) / sizeof(fields[0]); ++index) {
        if (fields[index].count != 1U || !fields[index].matches) {
            return false;
        }
    }
    return system_info != NULL && system_info->library_name != NULL &&
           system_info->library_version != NULL &&
           system_info->valid_extensions != NULL &&
           strcmp(fields[1].expected, system_info->library_name) == 0 &&
           strcmp(fields[2].expected, system_info->library_version) == 0 &&
           strcmp(fields[3].expected, system_info->valid_extensions) == 0 &&
           system_info->need_fullpath && system_info->block_extract;
}

static bool load_symbol(void *library, const char *name, void *destination,
                        size_t destination_size)
{
    void *symbol;
    const char *error;

    (void)dlerror();
    symbol = dlsym(library, name);
    error = dlerror();
    if (symbol == NULL || error != NULL ||
        destination_size != sizeof(symbol)) {
        return false;
    }
    memcpy(destination, &symbol, destination_size);
    return true;
}

#define LOAD_API(api, library, field, symbol_name) \
    load_symbol((library), (symbol_name), &(api)->field, sizeof((api)->field))

static bool core_api_load(void *library, struct core_api *api)
{
    return LOAD_API(api, library, set_environment, "retro_set_environment") &&
           LOAD_API(api, library, set_video_refresh, "retro_set_video_refresh") &&
           LOAD_API(api, library, set_audio_sample, "retro_set_audio_sample") &&
           LOAD_API(api, library, set_audio_sample_batch,
                    "retro_set_audio_sample_batch") &&
           LOAD_API(api, library, set_input_poll, "retro_set_input_poll") &&
           LOAD_API(api, library, set_input_state, "retro_set_input_state") &&
           LOAD_API(api, library, init, "retro_init") &&
           LOAD_API(api, library, deinit, "retro_deinit") &&
           LOAD_API(api, library, api_version, "retro_api_version") &&
           LOAD_API(api, library, get_system_info, "retro_get_system_info") &&
           LOAD_API(api, library, get_system_av_info,
                    "retro_get_system_av_info") &&
           LOAD_API(api, library, reset, "retro_reset") &&
           LOAD_API(api, library, run, "retro_run") &&
           LOAD_API(api, library, load_game, "retro_load_game") &&
           LOAD_API(api, library, unload_game, "retro_unload_game");
}

static void RETRO_CALLCONV host_log(enum retro_log_level level,
                                    const char *format, ...)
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
        const struct retro_input_descriptor *entry =
            (const struct retro_input_descriptor *)data;
        host.input_descriptors = 0U;
        while (entry[host.input_descriptors].description != NULL) {
            ++host.input_descriptors;
        }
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
    if (data != NULL && width != 0U && height != 0U &&
        pitch >= sizeof(host.first_pixel)) {
        memcpy(&host.first_pixel, data, sizeof(host.first_pixel));
        if (host.frame != NULL &&
            (size_t)width * height <= host.frame_capacity &&
            pitch >= (size_t)width * sizeof(host.frame[0])) {
            const unsigned char *bytes = (const unsigned char *)data;
            unsigned row;
            for (row = 0U; row < height; ++row) {
                memcpy(&host.frame[(size_t)row * width],
                       bytes + (size_t)row * pitch,
                       (size_t)width * sizeof(host.frame[0]));
            }
            host.frame_pixels = (size_t)width * height;
        }
    }
}

static void RETRO_CALLCONV host_audio_sample(int16_t left, int16_t right)
{
    ++host.audio_sample_calls;
    if (host.audio_sample_calls <= EXPECTED_AUDIO_FRAMES) {
        size_t frame = host.audio_sample_calls - 1U;
        host.samples[frame * 2U] = left;
        host.samples[frame * 2U + 1U] = right;
    }
}

static size_t RETRO_CALLCONV host_audio_sample_batch(const int16_t *data,
                                                    size_t frames)
{
    ++host.audio_batch_calls;
    host.audio_frames = frames;
    if (data != NULL && frames <= EXPECTED_AUDIO_FRAMES) {
        memcpy(host.samples, data, frames * 2U * sizeof(host.samples[0]));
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
    ++host.input_queries;
    if (port == 0U && device == RETRO_DEVICE_JOYPAD && index == 0U &&
        id == RETRO_DEVICE_ID_JOYPAD_UP) {
        return (host.input_mask & UINT32_C(1)) != 0U ? 1 : 0;
    }
    return 0;
}

static void outputs_clear(void)
{
    host.video_calls = 0U;
    host.audio_batch_calls = 0U;
    host.audio_sample_calls = 0U;
    host.video_width = 0U;
    host.video_height = 0U;
    host.video_pitch = 0U;
    host.first_pixel = 0U;
    host.frame_pixels = 0U;
    host.audio_frames = 0U;
    memset(host.samples, 0, sizeof(host.samples));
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

/* A seam frame at the fixed maximum with the measured two-colour split and
 * silent PCM pacing. */
static bool seam_output_matches(uint32_t backdrop)
{
    return host.video_calls == 1U && host.audio_batch_calls == 1U &&
           host.audio_sample_calls == 0U &&
           host.video_width == PCFX_VIDEO_FRAME_MAX_WIDTH &&
           host.video_height == PCFX_VIDEO_FRAME_MAX_HEIGHT &&
           host.video_pitch ==
               (size_t)PCFX_VIDEO_FRAME_MAX_WIDTH * sizeof(uint32_t) &&
           host.frame_pixels == PCFX_VIDEO_FRAME_MAX_PIXELS &&
           host.first_pixel == backdrop &&
           count_frame_word(backdrop) == 30720U &&
           count_frame_word(UINT32_C(0x00808080)) == 215040U &&
           host.audio_frames == EXPECTED_AUDIO_FRAMES &&
           host.samples[0] == 0 && host.samples[1] == 0;
}

static bool audio_is_expected(void)
{
    bool has_low = false;
    bool has_high = false;
    size_t frame;

    if (host.audio_frames != EXPECTED_AUDIO_FRAMES) {
        return false;
    }
    for (frame = 0U; frame < EXPECTED_AUDIO_FRAMES; ++frame) {
        int16_t left = host.samples[frame * 2U];
        int16_t right = host.samples[frame * 2U + 1U];
        if (left != right ||
            (left != EXPECTED_NEUTRAL_PCM && left != EXPECTED_HIGH_PCM)) {
            return false;
        }
        has_low = has_low || left == EXPECTED_NEUTRAL_PCM;
        has_high = has_high || left == EXPECTED_HIGH_PCM;
    }
    return has_low && has_high;
}

static bool output_matches(uint32_t expected_pixel)
{
    return host.video_calls == 1U && host.audio_batch_calls == 1U &&
           host.audio_sample_calls == 0U && host.video_width == 32U &&
           host.video_height == 24U &&
           host.video_pitch == 32U * sizeof(uint32_t) &&
           host.first_pixel == expected_pixel && audio_is_expected();
}

/* Reads the whole file, requires EOF and compares it with the same tracked
 * builder that wrote it. Returns heap bytes the caller frees, or NULL. */
static uint8_t *read_fixture(enum fixture_kind kind, const char *path)
{
    size_t size = fixture_size(kind);
    uint8_t *expected = (uint8_t *)malloc(size);
    uint8_t *bytes = (uint8_t *)malloc(size);
    FILE *file;
    bool ok;
    int extra;

    if (expected == NULL || bytes == NULL || !fixture_build(kind, expected)) {
        free(expected);
        free(bytes);
        return NULL;
    }
    file = fopen(path, "rb");
    if (file == NULL) {
        free(expected);
        free(bytes);
        return NULL;
    }
    ok = fread(bytes, 1U, size, file) == size;
    extra = ok ? fgetc(file) : EOF;
    ok = ok && extra == EOF && ferror(file) == 0;
    if (fclose(file) != 0) {
        ok = false;
    }
    ok = ok && memcmp(bytes, expected, size) == 0;
    free(expected);
    if (!ok) {
        free(bytes);
        return NULL;
    }
    return bytes;
}

static bool run_smoke(const char *module_path, const char *metadata_path,
                      const char *diagnostic_path, const char *seam_path,
                      const char *control_path)
{
    uint8_t wrong_magic[AUTHORED_TRACK_SIZE];
    uint8_t *diagnostic = NULL;
    uint8_t *seam = NULL;
    uint8_t *control = NULL;
    uint8_t *magicless = NULL;
    struct retro_system_info system_info;
    struct retro_system_av_info av_info;
    struct retro_game_info game;
    struct core_api api;
    void *library = dlopen(module_path, RTLD_NOW | RTLD_LOCAL);
    bool api_ready = false;
    bool initialized = false;
    bool result = false;

    memset(&host, 0, sizeof(host));
    memset(&api, 0, sizeof(api));
    host.frame = (uint32_t *)malloc((size_t)PCFX_VIDEO_FRAME_MAX_PIXELS *
                                    sizeof(uint32_t));
    if (host.frame == NULL) {
        return fail("host frame buffer could not be allocated");
    }
    host.frame_capacity = PCFX_VIDEO_FRAME_MAX_PIXELS;
    if (library == NULL) {
        free(host.frame);
        host.frame = NULL;
        return fail("relocated module could not be loaded");
    }
    if (!core_api_load(library, &api)) {
        (void)dlclose(library);
        free(host.frame);
        host.frame = NULL;
        return fail("a mandatory libretro ABI entry point is missing");
    }
    api_ready = true;
    if (api.api_version() != RETRO_API_VERSION) {
        (void)fail("libretro API version does not match the pinned ABI");
        goto done;
    }
    memset(&system_info, 0, sizeof(system_info));
    api.get_system_info(&system_info);
    if (!metadata_matches_abi(metadata_path, &system_info)) {
        (void)fail("metadata does not match the ABI and preview contract");
        goto done;
    }
    diagnostic = read_fixture(FIXTURE_DIAGNOSTIC, diagnostic_path);
    seam = read_fixture(FIXTURE_SEAM, seam_path);
    control = read_fixture(FIXTURE_SEAM_CONTROL, control_path);
    if (diagnostic == NULL || seam == NULL || control == NULL) {
        (void)fail("fixture length or authored contents do not match");
        goto done;
    }

    api.set_environment(host_environment);
    api.set_video_refresh(host_video_refresh);
    api.set_audio_sample(host_audio_sample);
    api.set_audio_sample_batch(host_audio_sample_batch);
    api.set_input_poll(host_input_poll);
    api.set_input_state(host_input_state);
    api.init();
    initialized = true;

    memcpy(wrong_magic, diagnostic, sizeof(wrong_magic));
    wrong_magic[0] ^= UINT8_C(1);
    host.accept_xrgb8888 = true;
    game.path = NULL;
    game.data = wrong_magic;
    game.size = sizeof(wrong_magic);
    game.meta = NULL;
    outputs_clear();
    if (api.load_game(&game) || host.pixel_format_requests != 1U ||
        host.log_calls == 0U || host.last_log_level != RETRO_LOG_WARN ||
        strstr(host.last_log, "expected a 4096-byte OVADRIVE") == NULL ||
        strchr(host.last_log, '/') != NULL) {
        (void)fail("wrong-magic media was not refused path-free");
        goto done;
    }
    api.run();
    if (host.video_calls != 0U || host.audio_batch_calls != 0U ||
        host.audio_sample_calls != 0U) {
        (void)fail("refused media produced output callbacks");
        goto done;
    }

    game.data = diagnostic;
    game.size = AUTHORED_TRACK_SIZE;
    if (!api.load_game(&game) || host.pixel_format_requests != 2U) {
        (void)fail("authored memory-backed content was not admitted");
        goto done;
    }
    if (host.input_descriptors != 12U) {
        (void)fail("content load did not name the twelve input buttons");
        goto done;
    }
    memset(&av_info, 0, sizeof(av_info));
    api.get_system_av_info(&av_info);
    if (av_info.geometry.base_width != 32U ||
        av_info.geometry.base_height != 24U ||
        av_info.geometry.max_width != 512U ||
        av_info.geometry.max_height != 480U ||
        av_info.timing.sample_rate != 48000.0 ||
        av_info.timing.fps != 60.0) {
        (void)fail("installed timing or frame geometry differs");
        goto done;
    }

    api.reset();
    host.input_mask = 0U;
    outputs_clear();
    api.run();
    if (!output_matches(EXPECTED_NEUTRAL_PIXEL) ||
        host.samples[2U * 256U] != EXPECTED_HIGH_PCM ||
        host.input_polls != 1U) {
        (void)fail("neutral frame or stereo PCM callbacks differ");
        goto done;
    }
    host.input_mask = UINT32_C(1);
    outputs_clear();
    api.run();
    if (!output_matches(EXPECTED_UP_PIXEL)) {
        (void)fail("port-zero Up input did not change the installed frame");
        goto done;
    }
    if (host.input_polls != 2U || host.input_queries < 10U) {
        (void)fail("port-zero input callbacks were not exercised");
        goto done;
    }

    game.path = NULL;
    game.data = seam;
    game.size = AUTHORED_SEAM_ROM_SIZE;
    outputs_clear();
    if (!api.load_game(&game) || host.pixel_format_requests != 3U) {
        (void)fail("authored seam content was not admitted");
        goto done;
    }
    api.run();
    if (!seam_output_matches(UINT32_C(0x00404040))) {
        (void)fail("seam frame geometry, pixels or PCM differ");
        goto done;
    }

    game.data = control;
    game.size = AUTHORED_SEAM_ROM_SIZE;
    outputs_clear();
    if (!api.load_game(&game) || host.pixel_format_requests != 4U) {
        (void)fail("authored seam control was not admitted");
        goto done;
    }
    api.run();
    if (!seam_output_matches(UINT32_C(0x00C0C0C0))) {
        (void)fail("wrong-palette control frame differs");
        goto done;
    }

    magicless = (uint8_t *)malloc((size_t)AUTHORED_SEAM_ROM_SIZE);
    if (magicless == NULL) {
        (void)fail("magic-less seam media could not be prepared");
        goto done;
    }
    memcpy(magicless, seam, (size_t)AUTHORED_SEAM_ROM_SIZE);
    magicless[0] = (uint8_t)(magicless[0] ^ UINT8_C(1));
    game.data = magicless;
    game.size = AUTHORED_SEAM_ROM_SIZE;
    outputs_clear();
    if (api.load_game(&game) || host.last_log_level != RETRO_LOG_WARN ||
        strstr(host.last_log, "OVASEAM1") == NULL ||
        strchr(host.last_log, '/') != NULL) {
        (void)fail("magic-less 1 MiB media was not refused path-free");
        goto done;
    }
    outputs_clear();
    api.run();
    if (!seam_output_matches(UINT32_C(0x00C0C0C0))) {
        (void)fail("refused replacement destroyed the active seam session");
        goto done;
    }

    api.unload_game();
    outputs_clear();
    api.run();
    if (host.video_calls != 0U || host.audio_batch_calls != 0U ||
        host.audio_sample_calls != 0U) {
        (void)fail("unload did not suppress later output");
        goto done;
    }
    api.deinit();
    initialized = false;
    api.run();
    if (host.video_calls != 0U || host.audio_batch_calls != 0U ||
        host.audio_sample_calls != 0U) {
        (void)fail("deinit did not suppress later output");
        goto done;
    }
    result = true;

done:
    if (initialized && api_ready) {
        api.deinit();
    }
    free(magicless);
    free(control);
    free(seam);
    free(diagnostic);
    free(host.frame);
    host.frame = NULL;
    host.frame_capacity = 0U;
    if (dlclose(library) != 0) {
        result = false;
        (void)fail("relocated module could not be closed");
    }
    if (result) {
        (void)puts("installed preview smoke passed: metadata, ABI, authored diagnostic fixture, wrong-magic refusal, neutral/A frame callbacks, 800 stereo PCM frames, authored seam fixture at 512x480 with its wrong-palette control, magic-less 1 MiB refusal, unload and deinit");
    }
    return result;
}

int main(int argc, char **argv)
{
    if (argc == 4 && strcmp(argv[1], "--write-fixture") == 0) {
        enum fixture_kind kind;
        if (!fixture_kind_parse(argv[2], &kind)) {
            (void)fprintf(stderr, "unknown fixture kind: %s\n", argv[2]);
            return EXIT_FAILURE;
        }
        return write_fixture(kind, argv[3]) ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 7 && strcmp(argv[1], "--smoke") == 0) {
        return run_smoke(argv[2], argv[3], argv[4], argv[5], argv[6]) ?
                   EXIT_SUCCESS : EXIT_FAILURE;
    }
    (void)fprintf(stderr,
                  "usage: installed-preview --write-fixture KIND OUTPUT | "
                  "--smoke MODULE INFO DIAGNOSTIC SEAM SEAM_CONTROL\n"
                  "KIND: diagnostic | seam | seam-control\n");
    return EXIT_FAILURE;
}
