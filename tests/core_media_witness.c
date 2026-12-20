/* Host-contract witness for the shipped core's content routes.
 *
 * The witness compiles the core adapter directly and drives it through the
 * libretro ABI with a scratch system directory. It proves the frontend path
 * route (a .cue that resolves its .bin, with a user-supplied pcfx.rom from
 * GET_SYSTEM_DIRECTORY), the bare-.bin refusal, the retained in-memory data
 * route, and that a frontend reset after a cue load reloads the disc view and
 * still produces a frame.
 *
 * The core is built with -DOVADRIVE_TEST_FIRMWARE_SHA256 so a deterministic
 * 1 MiB zero fixture stands in for the private BIOS; no firmware byte or path
 * appears in any log. */

#define _POSIX_C_SOURCE 200809L

#include "authored_track.h"
#include "libretro.h"
#include "pcfx_disc.h"
#include "pcfx_machine.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define IMAGE_SECTORS 4U

static unsigned test_number;
static unsigned failures;
static bool quiet;
static char scratch_root[4096];
static char system_dir[4096];

struct host_state {
    bool accept_xrgb8888;
    unsigned pixel_format_requests;
    unsigned video_calls;
    unsigned audio_batch_calls;
    unsigned log_calls;
    enum retro_log_level last_log_level;
    char last_log[192];
    unsigned video_width;
    unsigned video_height;
};

static struct host_state host;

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

static bool make_scratch(char path[4096])
{
    const char *tmp = getenv("TMPDIR");
    unsigned attempt;

    if (tmp == NULL || *tmp == '\0') {
        tmp = "/tmp";
    }
    for (attempt = 0U; attempt < 100U; ++attempt) {
        int printed = snprintf(path, 4096, "%s/ovadrive-core-media-%ld-%u", tmp,
                               (long)getpid(), attempt);
        if (printed <= 0 || (size_t)printed >= 4096) {
            return false;
        }
        if (mkdir(path, 0700) == 0) {
            return true;
        }
    }
    return false;
}

static void remove_tree(const char *path)
{
    DIR *directory = opendir(path);
    struct dirent *entry;

    if (directory == NULL) {
        return;
    }
    while ((entry = readdir(directory)) != NULL) {
        char child[4096];
        struct stat info;
        int printed;

        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        printed = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (printed < 0 || (size_t)printed >= sizeof(child)) {
            continue;
        }
        if (lstat(child, &info) == 0 && S_ISDIR(info.st_mode)) {
            remove_tree(child);
        } else {
            (void)unlink(child);
        }
    }
    (void)closedir(directory);
    (void)rmdir(path);
}

static bool write_bytes(const char *path, const void *bytes, size_t size)
{
    FILE *file = fopen(path, "wb");
    bool ok;

    if (file == NULL) {
        return false;
    }
    ok = fwrite(bytes, 1U, size, file) == size;
    if (fclose(file) != 0) {
        ok = false;
    }
    return ok;
}

static bool write_text(const char *path, const char *text)
{
    return write_bytes(path, text, strlen(text));
}

static void bcd(uint8_t *out, unsigned value)
{
    *out = (uint8_t)(((value / 10U) << 4) | (value % 10U));
}

static void build_sector(uint8_t raw[PCFX_DISC_SECTOR_SIZE], uint32_t lba)
{
    unsigned aba = lba + 150U;

    memset(raw, 0, PCFX_DISC_SECTOR_SIZE);
    raw[0] = 0x00U;
    memset(raw + 1, 0xFF, 10U);
    raw[11] = 0x00U;
    bcd(&raw[12], (aba / (60U * 75U)) % 100U);
    bcd(&raw[13], (aba / 75U) % 60U);
    bcd(&raw[14], aba % 75U);
    raw[15] = 1U;
    /* One distinguishable user byte per sector; the guest never reads it. */
    raw[16U + 100U] = (uint8_t)(0x10U + lba);
}

static bool write_image(const char *path)
{
    size_t size = (size_t)IMAGE_SECTORS * PCFX_DISC_SECTOR_SIZE;
    uint8_t *image = malloc(size);
    uint32_t lba;
    bool ok;

    if (image == NULL) {
        return false;
    }
    for (lba = 0U; lba < IMAGE_SECTORS; ++lba) {
        build_sector(image + (size_t)lba * PCFX_DISC_SECTOR_SIZE, lba);
    }
    ok = write_bytes(path, image, size);
    free(image);
    return ok;
}

static bool write_cue(const char *cue_path, const char *bin_name)
{
    char text[256];
    int printed = snprintf(text, sizeof(text),
                           "FILE %s BINARY\nTRACK 01 MODE1/2352\n"
                           "INDEX 01 00:00:00\n",
                           bin_name);
    return printed > 0 && (size_t)printed < sizeof(text) &&
           write_text(cue_path, text);
}

static bool write_zero_bios(void)
{
    char path[4096];
    uint8_t *bytes = (uint8_t *)calloc((size_t)PCFX_ROM_SIZE, 1U);
    bool ok;

    if (bytes == NULL) {
        return false;
    }
    (void)snprintf(path, sizeof(path), "%s/pcfx.rom", system_dir);
    ok = write_bytes(path, bytes, (size_t)PCFX_ROM_SIZE);
    free(bytes);
    return ok;
}

static void clear_host(void)
{
    host.pixel_format_requests = 0U;
    host.video_calls = 0U;
    host.audio_batch_calls = 0U;
    host.log_calls = 0U;
    host.last_log_level = RETRO_LOG_INFO;
    host.last_log[0] = '\0';
    host.video_width = 0U;
    host.video_height = 0U;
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
    if (command == RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY && data != NULL) {
        *(const char **)data = system_dir;
        return true;
    }
    if (command == RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS) {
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
    (void)data;
    (void)pitch;
    ++host.video_calls;
    host.video_width = width;
    host.video_height = height;
}

static void RETRO_CALLCONV host_audio_sample(int16_t left, int16_t right)
{
    (void)left;
    (void)right;
}

static size_t RETRO_CALLCONV host_audio_sample_batch(const int16_t *data,
                                                    size_t frames)
{
    (void)data;
    ++host.audio_batch_calls;
    return frames;
}

static void RETRO_CALLCONV host_input_poll(void)
{
}

static int16_t RETRO_CALLCONV host_input_state(unsigned port, unsigned device,
                                               unsigned index, unsigned id)
{
    (void)port;
    (void)device;
    (void)index;
    (void)id;
    return 0;
}

static bool load_path(const char *path)
{
    const struct retro_game_info game = {path, NULL, 0U, NULL};
    return retro_load_game(&game);
}

static bool load_data(const uint8_t *bytes, size_t size)
{
    const struct retro_game_info game = {NULL, bytes, size, NULL};
    return retro_load_game(&game);
}

static bool test_system_contract(void)
{
    struct retro_system_info info;

    memset(&info, 0, sizeof(info));
    retro_get_system_info(&info);
    return info.library_name != NULL &&
           strcmp(info.library_name, "Ovadrive") == 0 &&
           info.library_version != NULL &&
           strcmp(info.library_version, OVADRIVE_VERSION) == 0 &&
           info.valid_extensions != NULL &&
           strcmp(info.valid_extensions, "cue|ovb|ovd|ovm") == 0 &&
           info.need_fullpath && info.block_extract;
}

static bool test_cue_path_loads(void)
{
    char cue[4096];
    char bin[4096];

    (void)snprintf(cue, sizeof(cue), "%s/disc.cue", scratch_root);
    (void)snprintf(bin, sizeof(bin), "%s/disc.bin", scratch_root);
    if (!write_zero_bios() || !write_image(bin) ||
        !write_cue(cue, "disc.bin")) {
        return false;
    }
    host.accept_xrgb8888 = true;
    clear_host();
    if (!load_path(cue)) {
        return false;
    }
    retro_run();
    return host.video_calls >= 1U &&
           host.video_width == PCFX_VIDEO_FRAME_MAX_WIDTH &&
           host.video_height == PCFX_VIDEO_FRAME_MAX_HEIGHT;
}

static bool test_bare_bin_refuses(void)
{
    char bin[4096];

    (void)snprintf(bin, sizeof(bin), "%s/disc.bin", scratch_root);
    host.accept_xrgb8888 = true;
    clear_host();
    if (load_path(bin)) {
        return false;
    }
    return host.log_calls != 0U && host.last_log_level == RETRO_LOG_WARN &&
           strstr(host.last_log, "bare-bin") != NULL &&
           strchr(host.last_log, '/') == NULL;
}

static bool test_data_route_still_loads(void)
{
    uint8_t track[AUTHORED_TRACK_SIZE];

    authored_track_build(track);
    host.accept_xrgb8888 = true;
    clear_host();
    return load_data(track, AUTHORED_TRACK_SIZE);
}

/* A frontend reset after a cue load must reset the machine, reload the disc
 * view and still publish a frame. */
static bool test_reset_reloads_disc_view(void)
{
    char cue[4096];
    unsigned before;

    (void)snprintf(cue, sizeof(cue), "%s/disc.cue", scratch_root);
    host.accept_xrgb8888 = true;
    clear_host();
    if (!load_path(cue)) {
        return false;
    }
    retro_run();
    if (host.video_calls < 1U) {
        return false;
    }
    before = host.video_calls;
    retro_reset();
    retro_run();
    return host.video_calls > before;
}

int main(int argc, char **argv)
{
    bool passed;

    quiet = argc > 1 && strcmp(argv[1], "--quiet") == 0;
    if (!make_scratch(scratch_root)) {
        (void)fprintf(stderr, "core media witness: scratch directory failed\n");
        return EXIT_FAILURE;
    }
    (void)snprintf(system_dir, sizeof(system_dir), "%s/system", scratch_root);
    if (mkdir(system_dir, 0700) != 0) {
        (void)fprintf(stderr, "core media witness: system directory failed\n");
        remove_tree(scratch_root);
        return EXIT_FAILURE;
    }

    memset(&host, 0, sizeof(host));
    retro_set_environment(host_environment);
    retro_set_video_refresh(host_video_refresh);
    retro_set_audio_sample(host_audio_sample);
    retro_set_audio_sample_batch(host_audio_sample_batch);
    retro_set_input_poll(host_input_poll);
    retro_set_input_state(host_input_state);
    retro_init();

    passed = test_system_contract();
    report_test("the core advertises cue|ovb|ovd|ovm with fullpath flags",
                passed, "system info differs");
    passed = passed && test_cue_path_loads();
    report_test("a .cue path loads with a system-directory BIOS", passed,
                "cue path did not load or produce a frame");
    passed = passed && test_bare_bin_refuses();
    report_test("a bare .bin path is refused path-free", passed,
                "bare .bin was not refused with a typed token");
    passed = passed && test_data_route_still_loads();
    report_test("the in-memory data route still loads the diagnostic", passed,
                "data route no longer loads");
    passed = passed && test_reset_reloads_disc_view();
    report_test("a reset after a cue load reloads the disc view and frames",
                passed, "reset lost the disc view or produced no frame");

    retro_deinit();
    remove_tree(scratch_root);
    printf("1..%u\n", test_number);
    return failures == 0U && test_number != 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
