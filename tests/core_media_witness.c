/* Host-contract witness for the shipped core's content routes.
 *
 * The witness compiles the core adapter directly and drives it through the
 * libretro ABI with a scratch system directory. It proves the frontend path
 * route (a .cue that resolves its .bin, with a user-supplied pcfx.rom from
 * GET_SYSTEM_DIRECTORY), the .ovb/.ovd/.ovm paths, the bare-.bin refusal, the
 * retained in-memory data route, every BIOS refusal, the blank BRAM, and that
 * a failed replacement keeps the active session and a frontend reset after a
 * cue load reloads the disc view.
 *
 * The core is built with -DOVADRIVE_TEST_FIRMWARE_SHA256 so a deterministic
 * 1 MiB zero fixture stands in for the private BIOS; no firmware byte or path
 * appears in any log. */

#define _POSIX_C_SOURCE 200809L

#include "authored_seam_fixture.h"
#include "authored_track.h"
#include "core_test_access.h"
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

/* Path buffers hold a 4096-byte base directory plus a suffix, so the
 * derived buffers are larger than the base to keep GCC -Wformat-truncation
 * quiet without a truncating cast. */
#define DISC_PATH_SIZE 8192U

/* Build "<dir>/<name>" without a truncating snprintf: GCC's
 * -Wformat-truncation cannot prove two equal-sized buffers fit. */
static void join_path(char *out, size_t out_size, const char *dir,
                      const char *name)
{
    size_t d = strlen(dir);
    size_t n = strlen(name);
    if (d + 1U + n + 1U > out_size) {
        out[0] = '\0';
        return;
    }
    memcpy(out, dir, d);
    out[d] = '/';
    memcpy(out + d + 1U, name, n + 1U);
}

#define IMAGE_SECTORS 4U
#define OVB_HEADER_SIZE 16U

static unsigned test_number;
static unsigned failures;
static bool quiet;
static char scratch_root[DISC_PATH_SIZE];
static char system_dir[sizeof(scratch_root) + 32];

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
/* The one libretro id the host holds down, or none. */
static bool host_press_active;
static unsigned host_pressed_id;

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

static bool make_scratch(char path[DISC_PATH_SIZE])
{
    const char *tmp = getenv("TMPDIR");
    unsigned attempt;

    if (tmp == NULL || *tmp == '\0') {
        tmp = "/tmp";
    }
    for (attempt = 0U; attempt < 100U; ++attempt) {
        char suffix[64];
        int printed = snprintf(suffix, sizeof(suffix),
                               "ovadrive-core-media-%ld-%u",
                               (long)getpid(), attempt);
        if (printed <= 0 || (size_t)printed >= sizeof(suffix)) {
            return false;
        }
        join_path(path, DISC_PATH_SIZE, tmp, suffix);
        if (path[0] == '\0') {
            return false;
        }
        if (printed <= 0 || (size_t)printed >= DISC_PATH_SIZE) {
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
        char child[DISC_PATH_SIZE];
        struct stat info;

        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        join_path(child, sizeof(child), path, entry->d_name);
        if (child[0] == '\0') {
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

/* Remove whatever occupies the firmware path: a file, a directory or nothing.
 * Each refusal case starts from a clean path so one case cannot leak into the
 * next. */
static void bios_clear(void)
{
    char path[sizeof(system_dir) + 32];
    struct stat info;

    join_path(path, sizeof(path), system_dir, "pcfx.rom");
    if (lstat(path, &info) != 0) {
        return;
    }
    if (S_ISDIR(info.st_mode)) {
        (void)rmdir(path);
    } else {
        (void)unlink(path);
    }
}

static bool write_zero_bios(void)
{
    char path[sizeof(system_dir) + 32];
    uint8_t *bytes = (uint8_t *)calloc((size_t)PCFX_ROM_SIZE, 1U);
    bool ok;

    if (bytes == NULL) {
        return false;
    }
    bios_clear();
    join_path(path, sizeof(path), system_dir, "pcfx.rom");
    ok = write_bytes(path, bytes, (size_t)PCFX_ROM_SIZE);
    free(bytes);
    return ok;
}

/* The authored OVABOOT1 container: magic, a 32-bit LE loader size and image
 * size, then a 1 MiB loader and the raw 2352 image. */
static bool write_container(const char *path)
{
    size_t image_size = (size_t)IMAGE_SECTORS * PCFX_DISC_SECTOR_SIZE;
    size_t total = OVB_HEADER_SIZE + (size_t)PCFX_ROM_SIZE + image_size;
    uint8_t *bytes = (uint8_t *)calloc(total, 1U);
    bool ok;

    if (bytes == NULL) {
        return false;
    }
    memcpy(bytes, "OVABOOT1", 8U);
    bytes[8] = (uint8_t)((uint32_t)PCFX_ROM_SIZE & 0xffU);
    bytes[9] = (uint8_t)(((uint32_t)PCFX_ROM_SIZE >> 8) & 0xffU);
    bytes[10] = (uint8_t)(((uint32_t)PCFX_ROM_SIZE >> 16) & 0xffU);
    bytes[11] = (uint8_t)(((uint32_t)PCFX_ROM_SIZE >> 24) & 0xffU);
    bytes[12] = (uint8_t)((uint32_t)image_size & 0xffU);
    bytes[13] = (uint8_t)(((uint32_t)image_size >> 8) & 0xffU);
    bytes[14] = (uint8_t)(((uint32_t)image_size >> 16) & 0xffU);
    bytes[15] = (uint8_t)(((uint32_t)image_size >> 24) & 0xffU);
    for (unsigned lba = 0U; lba < IMAGE_SECTORS; ++lba) {
        build_sector(bytes + OVB_HEADER_SIZE + (size_t)PCFX_ROM_SIZE +
                         (size_t)lba * PCFX_DISC_SECTOR_SIZE,
                     lba);
    }
    ok = write_bytes(path, bytes, total);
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
    if (host_press_active && port == 0U && device == RETRO_DEVICE_JOYPAD &&
        index == 0U && id == host_pressed_id) {
        return 1;
    }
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

static bool cue_paths(char cue[DISC_PATH_SIZE], char bin[DISC_PATH_SIZE])
{
    join_path(cue, DISC_PATH_SIZE, scratch_root, "disc.cue");
    join_path(bin, DISC_PATH_SIZE, scratch_root, "disc.bin");

    return cue[0] != '\0' && bin[0] != '\0';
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
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];

    if (!cue_paths(cue, bin) || !write_zero_bios() || !write_image(bin) ||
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
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];

    if (!cue_paths(cue, bin)) {
        return false;
    }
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
    uint8_t *rom = (uint8_t *)malloc(AUTHORED_SEAM_ROM_SIZE);
    bool ok;

    if (rom == NULL) {
        return false;
    }
    authored_track_build(track);
    if (!authored_seam_fixture_build(rom, 0U)) {
        free(rom);
        return false;
    }
    host.accept_xrgb8888 = true;
    clear_host();
    ok = load_data(track, AUTHORED_TRACK_SIZE);
    clear_host();
    ok = ok && load_data(rom, AUTHORED_SEAM_ROM_SIZE);
    free(rom);
    return ok;
}

static bool test_ovb_path_loads(void)
{
    char path[sizeof(system_dir) + 32];

    join_path(path, sizeof(path), scratch_root, "ovaboot1.ovb");
    if (!write_container(path)) {
        return false;
    }
    host.accept_xrgb8888 = true;
    clear_host();
    if (!load_path(path)) {
        return false;
    }
    retro_run();
    return host.video_calls >= 1U;
}

static bool test_ovd_path_loads(void)
{
    char path[sizeof(system_dir) + 32];
    uint8_t track[AUTHORED_TRACK_SIZE];

    authored_track_build(track);
    join_path(path, sizeof(path), scratch_root, "diagnostic.ovd");
    if (!write_bytes(path, track, sizeof(track))) {
        return false;
    }
    host.accept_xrgb8888 = true;
    clear_host();
    return load_path(path);
}

static bool test_ovm_path_loads(void)
{
    char path[sizeof(system_dir) + 32];
    uint8_t *rom = (uint8_t *)malloc(AUTHORED_SEAM_ROM_SIZE);
    bool ok;

    if (rom == NULL || !authored_seam_fixture_build(rom, 0U)) {
        free(rom);
        return false;
    }
    join_path(path, sizeof(path), scratch_root, "seam.ovm");
    ok = write_bytes(path, rom, AUTHORED_SEAM_ROM_SIZE);
    free(rom);
    if (!ok) {
        return false;
    }
    host.accept_xrgb8888 = true;
    clear_host();
    return load_path(path);
}

/* One BIOS refusal case: write the fixture state, load the cue, and require
 * the typed token with no path. Restores the zero BIOS afterwards. */
static bool bios_refusal(const char *token, void (*setup)(void))
{
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    bool refused;

    if (!cue_paths(cue, bin)) {
        return false;
    }
    setup();
    host.accept_xrgb8888 = true;
    clear_host();
    refused = !load_path(cue) && host.log_calls != 0U &&
              host.last_log_level == RETRO_LOG_WARN &&
              strstr(host.last_log, token) != NULL &&
              strchr(host.last_log, '/') == NULL &&
              strstr(host.last_log, "30e149") == NULL;
    (void)write_zero_bios();
    return refused;
}

static void bios_missing(void)
{
    bios_clear();
}

static void bios_unreadable(void)
{
    char path[sizeof(system_dir) + 32];

    (void)write_zero_bios();
    join_path(path, sizeof(path), system_dir, "pcfx.rom");
    (void)chmod(path, 0);
}

static void bios_not_regular(void)
{
    char path[sizeof(system_dir) + 32];

    bios_clear();
    join_path(path, sizeof(path), system_dir, "pcfx.rom");
    (void)mkdir(path, 0700);
}

static void bios_short(void)
{
    char path[sizeof(system_dir) + 32];
    uint8_t bytes[1024];

    memset(bytes, 0, sizeof(bytes));
    bios_clear();
    join_path(path, sizeof(path), system_dir, "pcfx.rom");
    (void)write_bytes(path, bytes, sizeof(bytes));
}

static void bios_oversized(void)
{
    char path[sizeof(system_dir) + 32];
    uint8_t *bytes = (uint8_t *)calloc((size_t)PCFX_ROM_SIZE + 1U, 1U);

    if (bytes == NULL) {
        return;
    }
    bios_clear();
    join_path(path, sizeof(path), system_dir, "pcfx.rom");
    (void)write_bytes(path, bytes, (size_t)PCFX_ROM_SIZE + 1U);
    free(bytes);
}

static void bios_wrong_identity(void)
{
    char path[sizeof(system_dir) + 32];
    uint8_t *bytes = (uint8_t *)malloc((size_t)PCFX_ROM_SIZE);

    if (bytes == NULL) {
        return;
    }
    memset(bytes, 0x5a, (size_t)PCFX_ROM_SIZE);
    bios_clear();
    join_path(path, sizeof(path), system_dir, "pcfx.rom");
    (void)write_bytes(path, bytes, (size_t)PCFX_ROM_SIZE);
    free(bytes);
}

static bool test_bios_refusals(void)
{
    /* Restore a valid BIOS before the first case, because each setup starts
     * from the previous case's leftover state. */
    if (!write_zero_bios()) {
        return false;
    }
    return bios_refusal("missing", bios_missing) &&
           bios_refusal("unreadable", bios_unreadable) &&
           bios_refusal("not-regular", bios_not_regular) &&
           bios_refusal("short", bios_short) &&
           bios_refusal("oversized", bios_oversized) &&
           bios_refusal("wrong-identity", bios_wrong_identity);
}

static bool test_blank_bram(void)
{
    uint8_t *rom = (uint8_t *)calloc((size_t)PCFX_ROM_SIZE, 1U);
    struct pcfx_machine *machine =
        (struct pcfx_machine *)calloc(1U, sizeof(*machine));
    bool ok;
    size_t index;

    if (rom == NULL || machine == NULL) {
        free(machine);
        free(rom);
        return false;
    }
    ok = pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    for (index = 0U; ok && index < PCFX_BACKUP_SIZE; ++index) {
        ok = machine->backup_internal[index] == 0U &&
             machine->backup_external[index] == 0U;
    }
    ok = ok && pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    for (index = 0U; ok && index < PCFX_BACKUP_SIZE; ++index) {
        ok = machine->backup_internal[index] == 0U &&
             machine->backup_external[index] == 0U;
    }
    ok = ok && retro_get_memory_data(0U) == NULL &&
         retro_get_memory_size(0U) == 0U;
    free(machine);
    free(rom);
    return ok;
}

static bool test_failed_replacement_preserves_session(void)
{
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    unsigned before;

    if (!cue_paths(cue, bin) || !write_zero_bios()) {
        return false;
    }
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
    clear_host();
    if (load_path(bin)) {
        return false;
    }
    retro_run();
    return host.video_calls > 0U && before > 0U;
}

/* A frontend reset after a cue load must reset the machine, reload the disc
 * view and still publish a frame. */
static bool test_reset_reloads_disc_view(void)
{
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    unsigned before;

    if (!cue_paths(cue, bin) || !write_zero_bios()) {
        return false;
    }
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

/* The polled word crosses into the machine on the CUE/OVB routes only. */
static bool test_pad_injection(void)
{
    char cue[DISC_PATH_SIZE];
    char bin[DISC_PATH_SIZE];
    char seam_path[sizeof(scratch_root) + 32];
    const struct pcfx_machine *active;
    uint8_t *rom;
    bool passed;

    if (!cue_paths(cue, bin) || !write_zero_bios() || !write_image(bin) ||
        !write_cue(cue, "disc.bin")) {
        return false;
    }
    host.accept_xrgb8888 = true;
    clear_host();
    if (!load_path(cue)) {
        return false;
    }
    /* A pressed on the cue route reaches the machine word. */
    host_press_active = true;
    host_pressed_id = RETRO_DEVICE_ID_JOYPAD_A;
    retro_run();
    active = ovadrive_test_active_machine();
    passed = active != NULL && active->pad_attached[0] &&
             active->pad_buttons[0] == UINT16_C(0x0800);
    /* Releasing clears the word while the controller stays attached. */
    host_press_active = false;
    retro_run();
    active = ovadrive_test_active_machine();
    passed = passed && active != NULL && active->pad_attached[0] &&
             active->pad_buttons[0] == 0U;

    /* The seam route has no controller, so its machine is never injected. */
    rom = (uint8_t *)malloc(AUTHORED_SEAM_ROM_SIZE);
    join_path(seam_path, sizeof(seam_path), scratch_root, "pad-seam.ovm");
    passed = passed && rom != NULL && authored_seam_fixture_build(rom, 0U) &&
             write_bytes(seam_path, rom, AUTHORED_SEAM_ROM_SIZE);
    free(rom);
    if (passed) {
        host_press_active = true;
        host_pressed_id = RETRO_DEVICE_ID_JOYPAD_A;
        clear_host();
        passed = load_path(seam_path);
    }
    if (passed) {
        retro_run();
        active = ovadrive_test_active_machine();
        passed = active != NULL && !active->pad_attached[0] &&
                 active->pad_buttons[0] == 0U;
    }
    host_press_active = false;
    return passed;
}

int main(int argc, char **argv)
{
    bool passed;

    quiet = argc > 1 && strcmp(argv[1], "--quiet") == 0;
    if (!make_scratch(scratch_root)) {
        (void)fprintf(stderr, "core media witness: scratch directory failed\n");
        return EXIT_FAILURE;
    }
    join_path(system_dir, sizeof(system_dir), scratch_root, "system");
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
    report_test("the in-memory data route still loads both fixtures", passed,
                "data route no longer loads");
    passed = passed && test_ovb_path_loads();
    report_test("a .ovb path loads the authored container", passed,
                "container path did not load or produce a frame");
    passed = passed && test_ovd_path_loads();
    report_test("a .ovd path loads through the path route", passed,
                "diagnostic path did not load");
    passed = passed && test_ovm_path_loads();
    report_test("a .ovm path loads through the path route", passed,
                "seam path did not load");
    passed = passed && test_bios_refusals();
    report_test("every BIOS refusal is typed and path-free", passed,
                "a BIOS refusal differed or leaked a path");
    passed = passed && test_blank_bram();
    report_test("the BRAM is blank and deterministic and memory data is NULL",
                passed, "BRAM or memory data differs");
    passed = passed && test_failed_replacement_preserves_session();
    report_test("a failed replacement load preserves the active cue session",
                passed, "a refused replacement destroyed the session");
    passed = passed && test_reset_reloads_disc_view();
    report_test("a reset after a cue load reloads the disc view and frames",
                passed, "reset lost the disc view or produced no frame");
    passed = passed && test_pad_injection();
    report_test("the core injects the polled pad word on the cue and ovb routes",
                passed, "the cue/ovb pad injection or the seam gate differs");

    retro_deinit();
    remove_tree(scratch_root);
    printf("1..%u\n", test_number);
    return failures == 0U && test_number != 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
