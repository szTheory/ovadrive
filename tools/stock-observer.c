/* A bounded, derived-only stock observer: the same machine the shipped core
 * uses, with the frame seam enabled after a cold reset. It captures the first
 * frame completing after the VCE BG0 enable bit, derives seven eligibility
 * booleans and the in-window counts, and runs a second cold boot with the
 * host-only BG0 mask as the backdrop oracle. It writes only those derived
 * booleans and counts below <cwd>/.local/, and it never prints or records a
 * path, a digest, a register word, a palette word, a pixel word, an attempt
 * count or a frame counter. The expected firmware digest is an argument: the
 * tracked source embeds no default. */
#define _POSIX_C_SOURCE 200809L
/* Linux's clang does not declare realpath under _POSIX_C_SOURCE alone;
 * _XOPEN_SOURCE 700 implies POSIX.1-2008 and declares it. */
#define _XOPEN_SOURCE 700
#if defined(__APPLE__)
/* Darwin hides the POSIX O_NOFOLLOW under a strict -std=c11 build. */
#define _DARWIN_C_SOURCE 1
#endif

#include "pcfx_video.h" /* also brings pcfx_machine.h; gives the BG0 query */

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

#define MAX_ATTEMPTS UINT32_C(200000000)
#define MAX_RUN_MS UINT32_C(120000)
#define WATCHDOG_SECONDS 130U
/* Long enough for every accepted record path; anything longer is refused. */
#define PATH_BUFFER 4096U
/* The VCE picture-mode BG0 layer-enable bit in compositor_control. */
#define BG0_ENABLE_BIT UINT32_C(0x00000400)

/* O_NOFOLLOW refuses a final symlink at open. Where the platform does not
 * expose it, the tool refuses to write at all rather than run without it.
 * O_TRUNC is deliberately absent: open only creates a missing file, and the
 * existing contents are truncated later through the validated descriptor. */
#if defined(O_NOFOLLOW)
#define OUTPUT_NOFOLLOW_AVAILABLE 1
#define OUTPUT_CREATE_FLAGS (O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW)
#define OUTPUT_OPEN_FLAGS (O_WRONLY | O_NOFOLLOW)
#else
#define OUTPUT_NOFOLLOW_AVAILABLE 0
#define OUTPUT_CREATE_FLAGS (O_WRONLY | O_CREAT | O_EXCL)
#define OUTPUT_OPEN_FLAGS (O_WRONLY)
#endif

enum exit_status {
    EXIT_RECORDED = 0,
    EXIT_REFUSED = 1,
    EXIT_HOST_ERROR = 2,
    EXIT_GUEST_STOP = 3,
    EXIT_BUDGET = 4,
    EXIT_BLOCKED = 5
};

struct options {
    const char *expected_sha256;
    const char *record;
    const char *firmware;
    bool masked;
};

static uint32_t rotate_right(uint32_t word, unsigned count)
{
    return (word >> count) | (word << (32U - count));
}

/* SHA-256 compression per FIPS 180-4 sections 4.2.2 and 6.2.2. This is a
 * character-for-character inline copy of tools/video-capture.c, per this
 * project's one-file tool pattern (each tool compiles as a single translation
 * unit, with no shared hash header or .c include). It is deliberately the same
 * routine, not a second implementation: any fix to the block loop, padding or
 * endianness must be applied to both copies, or the observer would compute a
 * different digest than the admission tool for the same image. What the
 * observer must never carry is a second *admission path*: the expected digest
 * is always the caller's --expected-sha256 argument, never a compiled default. */
static void sha256_block(uint32_t state[8], const uint8_t block[64])
{
    static const uint32_t constants[64] = {
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
        0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
        0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
        0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
        0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
        0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
        0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
        0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
        0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
        0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
        0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
        0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
        0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
        0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
        0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
        0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
    };
    uint32_t words[64];
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];

    for (size_t i = 0; i < 16; ++i) {
        const uint8_t *bytes = block + i * 4U;
        words[i] = ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
                   ((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
    }
    for (size_t i = 16; i < 64; ++i) {
        uint32_t x = words[i - 15];
        uint32_t y = words[i - 2];
        uint32_t s0 = rotate_right(x, 7) ^ rotate_right(x, 18) ^ (x >> 3);
        uint32_t s1 = rotate_right(y, 17) ^ rotate_right(y, 19) ^ (y >> 10);
        words[i] = words[i - 16] + s0 + words[i - 7] + s1;
    }
    for (size_t i = 0; i < 64; ++i) {
        uint32_t sum1 = rotate_right(e, 6) ^ rotate_right(e, 11) ^
                        rotate_right(e, 25);
        uint32_t choice = (e & f) ^ (~e & g);
        uint32_t first = h + sum1 + choice + constants[i] + words[i];
        uint32_t sum0 = rotate_right(a, 2) ^ rotate_right(a, 13) ^
                        rotate_right(a, 22);
        uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        h = g;
        g = f;
        f = e;
        e = d + first;
        d = c;
        c = b;
        b = a;
        a = first + sum0 + majority;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

/* The expected digest is the caller's argument; the tracked source carries no
 * default and no digest literal. */
static bool firmware_identity_matches(const uint8_t bytes[PCFX_ROM_SIZE],
                                      const char *expected)
{
    uint32_t state[8] = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U
    };
    uint8_t padding[64] = {0x80U};
    uint64_t bit_length = (uint64_t)PCFX_ROM_SIZE * 8U;
    char digest[65];

    _Static_assert(PCFX_ROM_SIZE % 64U == 0, "ROM must fill SHA-256 blocks");
    for (size_t offset = 0; offset < PCFX_ROM_SIZE; offset += 64U) {
        sha256_block(state, bytes + offset);
    }
    for (unsigned i = 0; i < 8; ++i) {
        padding[63U - i] = (uint8_t)(bit_length >> (8U * i));
    }
    sha256_block(state, padding);
    for (size_t i = 0; i < 8; ++i) {
        (void)snprintf(digest + i * 8U, 9U, "%08" PRIx32, state[i]);
    }
    return strcmp(digest, expected) == 0;
}

/* Exactly 64 characters, each a lowercase hexadecimal digit. The shape check
 * runs before any firmware is read, so a malformed argument is a usage
 * refusal, not an admission attempt. */
static bool digest_is_valid(const char *digest)
{
    size_t i;

    for (i = 0; i < 64U; ++i) {
        char c = digest[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return digest[64] == '\0';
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

/* The one containment invariant: a resolved absolute path is <cwd>/.local or
 * below it. Admission and the post-open descriptor check share it. */
static bool path_under_local_root(const char *resolved)
{
    char cwd[PATH_BUFFER];
    char local_root[PATH_BUFFER];
    int length;

    if (getcwd(cwd, sizeof(cwd)) == NULL) {
        return false;
    }
    length = snprintf(local_root, sizeof(local_root), "%s%s.local", cwd,
                      cwd[0] != '\0' && cwd[strlen(cwd) - 1U] == '/' ? ""
                                                                     : "/");
    if (length <= 0 || (size_t)length >= sizeof(local_root)) {
        return false;
    }
    return strcmp(resolved, local_root) == 0 ||
           (strncmp(resolved, local_root, (size_t)length) == 0 &&
            resolved[length] == '/');
}

/* The record must be a plain file at or under <cwd>/.local/. The parent must
 * already exist and resolve. One inside <cwd> but outside .local, one outside
 * <cwd>, and one whose parent does not resolve are all refused. */
static bool output_path_allowed(const char *path)
{
    char directory[PATH_BUFFER];
    char *slash;
    char *resolved;
    struct stat info;
    bool allowed;

    if (strlen(path) >= sizeof(directory)) {
        return false;
    }
    (void)snprintf(directory, sizeof(directory), "%s", path);
    slash = strrchr(directory, '/');
    if (slash == NULL) {
        (void)snprintf(directory, sizeof(directory), ".");
    } else if (slash == directory) {
        slash[1] = '\0';
    } else {
        *slash = '\0';
    }
    resolved = realpath(directory, NULL);
    if (resolved == NULL) {
        return false;
    }
    allowed = path_under_local_root(resolved);
    free(resolved);
    if (!allowed) {
        return false;
    }
    /* A final symlink or other non-regular file would escape containment. */
    if (lstat(path, &info) == 0) {
        if (!S_ISREG(info.st_mode)) {
            return false;
        }
    } else if (errno != ENOENT) {
        return false;
    }
    return true;
}

/* Re-derive the object actually opened, not the path first checked. macOS
 * names it through F_GETPATH; Linux through /proc/self/fd. Where neither
 * mechanism is compiled in, the admission check plus O_NOFOLLOW is the
 * documented weaker guard against a concurrent parent-component rename. */
#if (defined(__APPLE__) && defined(F_GETPATH)) || defined(__linux__)
#define OUTPUT_DESCRIPTOR_PATH_AVAILABLE 1
#else
#define OUTPUT_DESCRIPTOR_PATH_AVAILABLE 0
#endif

#if OUTPUT_DESCRIPTOR_PATH_AVAILABLE
static bool descriptor_path(int fd, char resolved[PATH_BUFFER])
{
#if defined(__APPLE__) && defined(F_GETPATH)
    return fcntl(fd, F_GETPATH, resolved) == 0;
#elif defined(__linux__)
    char link[64];
    ssize_t count;
    int length = snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);

    if (length <= 0 || (size_t)length >= sizeof(link)) {
        return false;
    }
    count = readlink(link, resolved, PATH_BUFFER - 1U);
    if (count <= 0 || (size_t)count >= PATH_BUFFER - 1U) {
        return false;
    }
    resolved[count] = '\0';
    return true;
#else
    (void)fd;
    (void)resolved;
    return false;
#endif
}
#endif

/* Discard a record this process created. It is removed only when the path still
 * names the object the descriptor opened (same device and inode), so a file
 * swapped in at the path is never deleted. A mismatch leaves the file in place
 * and the caller still reports the host error. This is never called for a
 * pre-existing file the tool did not create. */
static void discard_output(const char *path, const struct stat *identity)
{
    struct stat now;

    if (lstat(path, &now) == 0 && now.st_dev == identity->st_dev &&
        now.st_ino == identity->st_ino) {
        (void)remove(path);
    }
}

static void watchdog(int signal_number)
{
    (void)signal_number;
    /* Keep the hard deadline effective even if an output FD is blocked. */
    _Exit(EXIT_BUDGET);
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

/* Cold boot with the seam enabled and, for the control, only the host mask set.
 * Wait for the VCE BG0 enable, then for the first frame completing after that
 * moment, and copy it out. Returns EXIT_RECORDED on success, EXIT_GUEST_STOP
 * on a guest stop and EXIT_BUDGET on a bound. */
static int capture_bg0_frame(struct pcfx_machine *machine, const uint8_t *bytes,
                             bool masked, const struct timespec *start,
                             uint32_t *attempts, uint32_t *pixels,
                             struct pcfx_video_frame_view *view)
{
    uint64_t latch_counter;

    if (!pcfx_machine_reset(machine, bytes, PCFX_ROM_SIZE)) {
        return EXIT_HOST_ERROR;
    }
    machine->video_frame.enabled = true;
    machine->video_frame.bg0_masked = masked;

    while ((machine->video_frame.compositor_control & BG0_ENABLE_BIT) == 0U) {
        if (*attempts >= MAX_ATTEMPTS || elapsed_ms_exceeded(start, MAX_RUN_MS)) {
            return EXIT_BUDGET;
        }
        ++*attempts;
        if (pcfx_machine_step(machine) != PCFX_STEP_OK) {
            return EXIT_GUEST_STOP;
        }
    }
    latch_counter = machine->video_frame.counter;

    while (!(machine->video_frame.valid &&
             machine->video_frame.counter > latch_counter)) {
        if (*attempts >= MAX_ATTEMPTS || elapsed_ms_exceeded(start, MAX_RUN_MS)) {
            return EXIT_BUDGET;
        }
        ++*attempts;
        if (pcfx_machine_step(machine) != PCFX_STEP_OK) {
            return EXIT_GUEST_STOP;
        }
    }
    if (!pcfx_machine_capture_frame(
            machine, pixels, (size_t)PCFX_VIDEO_FRAME_MAX_PIXELS, view)) {
        return EXIT_HOST_ERROR;
    }
    return EXIT_RECORDED;
}

static uint32_t count_nonblack(const uint32_t *pixels, size_t count)
{
    uint32_t nonblack = 0U;
    for (size_t i = 0; i < count; ++i) {
        if (pixels[i] != UINT32_C(0x00000000)) {
            ++nonblack;
        }
    }
    return nonblack;
}

/* Open only after admission: create a missing file with O_EXCL, reopen an
 * existing one without creating or truncating, then re-check the opened
 * descriptor and truncate through it. On any failure a file this process
 * created is removed and a pre-existing file is never deleted. Any failure is
 * a host error with no path or digest in the message. */
static int write_record(const char *path, uint32_t bg0_enabled,
                        uint32_t bg0_draw_priority_nonzero,
                        uint32_t bg0_microprogram_enabled,
                        uint32_t bg0_mode_is_16m_linear,
                        uint32_t bg0_size_valid,
                        uint32_t bg0_vce_priority_visible,
                        uint32_t bg0_simple_eligible,
                        uint32_t nonuniform_pixels,
                        uint32_t frame_equals_backdrop,
                        uint32_t masked_frame_equals_backdrop, size_t width,
                        size_t height, uint32_t non_black_pixels)
{
#if OUTPUT_DESCRIPTOR_PATH_AVAILABLE
    char resolved[PATH_BUFFER];
#endif
    struct stat info;
    bool created = false;
    bool written;
    FILE *out;
    int fd = open(path, OUTPUT_CREATE_FLAGS, 0644);

    if (fd >= 0) {
        created = true;
    } else if (errno == EEXIST) {
        fd = open(path, OUTPUT_OPEN_FLAGS, 0644);
    }
    if (fd < 0) {
        puts("outcome=host-error reason=host");
        return EXIT_HOST_ERROR;
    }
    if (fstat(fd, &info) != 0) {
        (void)close(fd);
        /* No identity to compare, but O_EXCL proves this process created the
         * file, so a created one is removed by path; a pre-existing one is
         * never touched. */
        if (created) {
            (void)remove(path);
        }
        puts("outcome=host-error reason=host");
        return EXIT_HOST_ERROR;
    }
    if (!S_ISREG(info.st_mode)) {
        (void)close(fd);
        if (created) {
            discard_output(path, &info);
        }
        puts("outcome=host-error reason=host");
        return EXIT_HOST_ERROR;
    }
    /* A parent component renamed between admission and open moves the object;
     * nothing is truncated yet, so a refusal leaves existing contents intact
     * and removes only a file this process created. */
#if OUTPUT_DESCRIPTOR_PATH_AVAILABLE
    if (!descriptor_path(fd, resolved) || !path_under_local_root(resolved)) {
        (void)close(fd);
        if (created) {
            discard_output(path, &info);
        }
        puts("outcome=host-error reason=host");
        return EXIT_HOST_ERROR;
    }
#endif
    if (ftruncate(fd, 0) != 0) {
        (void)close(fd);
        if (created) {
            discard_output(path, &info);
        }
        puts("outcome=host-error reason=host");
        return EXIT_HOST_ERROR;
    }
    out = fdopen(fd, "wb");
    if (out == NULL) {
        (void)close(fd);
        if (created) {
            discard_output(path, &info);
        }
        puts("outcome=host-error reason=host");
        return EXIT_HOST_ERROR;
    }
    written = fprintf(out,
                      "bg0_enabled=%" PRIu32 "\n"
                      "bg0_draw_priority_nonzero=%" PRIu32 "\n"
                      "bg0_microprogram_enabled=%" PRIu32 "\n"
                      "bg0_mode_is_16m_linear=%" PRIu32 "\n"
                      "bg0_size_valid=%" PRIu32 "\n"
                      "bg0_vce_priority_visible=%" PRIu32 "\n"
                      "bg0_simple_eligible=%" PRIu32 "\n"
                      "nonuniform_pixels=%" PRIu32 "\n"
                      "frame_equals_backdrop=%" PRIu32 "\n"
                      "masked_frame_equals_backdrop=%" PRIu32 "\n"
                      "frame_width=%zu\n"
                      "frame_height=%zu\n"
                      "non_black_pixels=%" PRIu32 "\n",
                      bg0_enabled, bg0_draw_priority_nonzero,
                      bg0_microprogram_enabled, bg0_mode_is_16m_linear,
                      bg0_size_valid, bg0_vce_priority_visible,
                      bg0_simple_eligible, nonuniform_pixels,
                      frame_equals_backdrop, masked_frame_equals_backdrop,
                      width, height, non_black_pixels) >= 0;
    if (written && fflush(out) == EOF) {
        written = false;
    }
    if (fclose(out) != 0) {
        written = false;
    }
    if (!written) {
        /* A partial write damaged a created file, so remove it; a pre-existing
         * file the tool did not create is left in place. */
        if (created) {
            discard_output(path, &info);
        }
        puts("outcome=host-error reason=host");
        return EXIT_HOST_ERROR;
    }
    return EXIT_RECORDED;
}

/* Exactly one positional firmware path; each flag at most once; any other
 * argument refuses usage. */
static bool parse_options(int argc, char **argv, struct options *options)
{
    bool have_firmware = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--bg0-masked") == 0) {
            if (options->masked) {
                return false;
            }
            options->masked = true;
        } else if (strcmp(argv[i], "--expected-sha256") == 0) {
            if (options->expected_sha256 != NULL || i + 1 >= argc) {
                return false;
            }
            options->expected_sha256 = argv[++i];
        } else if (strcmp(argv[i], "--record") == 0) {
            if (options->record != NULL || i + 1 >= argc) {
                return false;
            }
            options->record = argv[++i];
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            return false;
        } else {
            if (have_firmware) {
                return false;
            }
            options->firmware = argv[i];
            have_firmware = true;
        }
    }
    return have_firmware && options->expected_sha256 != NULL &&
           options->record != NULL;
}

int main(int argc, char **argv)
{
    struct options options = {0};
    struct sigaction action = {.sa_handler = watchdog};
    struct timespec start;
    struct pcfx_machine *machine;
    struct pcfx_video_frame_view primary_view;
    struct pcfx_video_frame_view masked_view;
    uint32_t *primary;
    uint32_t *masked_frame;
    uint8_t *bytes;
    const char *refusal;
    uint32_t attempts = 0;
    uint32_t bg0_enabled;
    uint32_t bg0_draw_priority_nonzero;
    uint32_t bg0_microprogram_enabled;
    uint32_t bg0_mode_is_16m_linear;
    uint32_t bg0_size_valid;
    uint32_t bg0_vce_priority_visible;
    uint32_t bg0_simple_eligible;
    uint32_t nonuniform_pixels = 0U;
    uint32_t non_black_pixels;
    uint32_t frame_equals_backdrop;
    uint32_t masked_frame_equals_backdrop = 1U;
    uint32_t backdrop;
    int status;

    if (!parse_options(argc, argv, &options)) {
        puts("outcome=host-error reason=usage");
        return EXIT_HOST_ERROR;
    }
    if (!digest_is_valid(options.expected_sha256)) {
        puts("outcome=host-error reason=usage");
        return EXIT_HOST_ERROR;
    }
    /* Without O_NOFOLLOW the final component cannot be pinned at open, so no
     * write is attempted at all. */
    if (!OUTPUT_NOFOLLOW_AVAILABLE) {
        puts("outcome=host-error reason=no-nofollow");
        return EXIT_HOST_ERROR;
    }
    /* The record path is admitted before the firmware is read: a refused path
     * consumes no BIOS. */
    if (!output_path_allowed(options.record)) {
        puts("outcome=host-error reason=path");
        return EXIT_HOST_ERROR;
    }
    if (sigemptyset(&action.sa_mask) != 0 ||
        sigaction(SIGALRM, &action, NULL) != 0) {
        puts("outcome=host-error reason=watchdog");
        return EXIT_HOST_ERROR;
    }
    (void)alarm(WATCHDOG_SECONDS);

    bytes = malloc(PCFX_ROM_SIZE);
    machine = malloc(sizeof(*machine));
    primary = malloc((size_t)PCFX_VIDEO_FRAME_MAX_PIXELS * sizeof(uint32_t));
    masked_frame = malloc((size_t)PCFX_VIDEO_FRAME_MAX_PIXELS *
                          sizeof(uint32_t));
    if (bytes == NULL || machine == NULL || primary == NULL ||
        masked_frame == NULL) {
        puts("outcome=host-error reason=allocation");
        return EXIT_HOST_ERROR;
    }
    refusal = read_firmware(options.firmware, bytes);
    if (refusal == NULL &&
        !firmware_identity_matches(bytes, options.expected_sha256)) {
        refusal = "wrong-identity";
    }
    if (refusal != NULL) {
        printf("outcome=rejected-admission reason=%s\n", refusal);
        free(masked_frame);
        free(primary);
        free(bytes);
        free(machine);
        return EXIT_REFUSED;
    }
    if (clock_gettime(CLOCK_MONOTONIC, &start) != 0) {
        puts("outcome=host-error reason=clock");
        return EXIT_HOST_ERROR;
    }

    /* The primary cold boot first, with the mask set only under --bg0-masked,
     * so the seven booleans describe the frame that was captured. */
    status = capture_bg0_frame(machine, bytes, options.masked, &start,
                               &attempts, primary, &primary_view);
    if (status != EXIT_RECORDED) {
        if (status == EXIT_GUEST_STOP) {
            puts("outcome=guest-stop");
        } else if (status == EXIT_BUDGET) {
            puts("outcome=budget-exhausted");
        } else {
            puts("outcome=host-error reason=setup");
        }
        return status;
    }
    bg0_enabled =
        (machine->video_frame.compositor_control & BG0_ENABLE_BIT) != 0U
            ? 1U : 0U;
    bg0_draw_priority_nonzero =
        (machine->king_bg0.priority & UINT32_C(0x7)) != 0U ? 1U : 0U;
    bg0_microprogram_enabled =
        (machine->king_program_control & UINT32_C(1)) != 0U ? 1U : 0U;
    bg0_mode_is_16m_linear =
        ((machine->king_background_mode & UINT32_C(0x7)) == UINT32_C(0x5) &&
         (machine->king_background_mode & UINT32_C(0x8)) == 0U) ? 1U : 0U;
    {
        uint32_t width = (machine->king_bg0.size >> 4) & UINT32_C(0xf);
        uint32_t height = machine->king_bg0.size & UINT32_C(0xf);
        bg0_size_valid =
            (width >= 3U && width <= 10U && height >= 3U && height <= 10U &&
             (machine->king_bg0.size & UINT32_C(0xff)) ==
                 (machine->king_bg0.size >> 8)) ? 1U : 0U;
    }
    bg0_vce_priority_visible =
        (machine->video_frame.compositor_priority[1] & UINT16_C(0xf)) !=
            UINT16_C(0xf) ? 1U : 0U;
    bg0_simple_eligible = pcfx_bg0_simple_eligible(machine) ? 1U : 0U;

    /* A separate masked cold boot is the backdrop oracle. */
    status = capture_bg0_frame(machine, bytes, true, &start, &attempts,
                               masked_frame, &masked_view);
    if (status != EXIT_RECORDED) {
        if (status == EXIT_GUEST_STOP) {
            puts("outcome=guest-stop");
        } else if (status == EXIT_BUDGET) {
            puts("outcome=budget-exhausted");
        } else {
            puts("outcome=host-error reason=setup");
        }
        return status;
    }
    if (primary_view.pixel_count != masked_view.pixel_count) {
        puts("outcome=host-error reason=window");
        return EXIT_HOST_ERROR;
    }
    backdrop = masked_frame[0];
    for (size_t i = 0; i < primary_view.pixel_count; ++i) {
        if (masked_frame[i] != backdrop) {
            masked_frame_equals_backdrop = 0U;
        }
        if (primary[i] != backdrop) {
            ++nonuniform_pixels;
        }
    }
    frame_equals_backdrop = nonuniform_pixels == 0U ? 1U : 0U;
    non_black_pixels = count_nonblack(primary, primary_view.pixel_count);

    status = write_record(options.record, bg0_enabled,
                          bg0_draw_priority_nonzero,
                          bg0_microprogram_enabled, bg0_mode_is_16m_linear,
                          bg0_size_valid, bg0_vce_priority_visible,
                          bg0_simple_eligible, nonuniform_pixels,
                          frame_equals_backdrop, masked_frame_equals_backdrop,
                          primary_view.width, primary_view.height,
                          non_black_pixels);
    if (status != EXIT_RECORDED) {
        free(masked_frame);
        free(primary);
        free(bytes);
        free(machine);
        return status;
    }

    /* One post-write exit contract in both modes, in this order. */
    if (bg0_simple_eligible == 0U) {
        puts("outcome=blocked reason=bg0-not-eligible");
        status = EXIT_BLOCKED;
    } else if (nonuniform_pixels == 0U) {
        puts("outcome=blocked reason=bg0-still-uniform");
        status = EXIT_BLOCKED;
    } else if (masked_frame_equals_backdrop == 0U) {
        puts("outcome=blocked reason=mask-not-backdrop");
        status = EXIT_BLOCKED;
    } else {
        puts("outcome=recorded");
        status = EXIT_RECORDED;
    }
    free(masked_frame);
    free(primary);
    free(bytes);
    free(machine);
    if (fflush(stdout) == EOF) {
        return EXIT_HOST_ERROR;
    }
    return status;
}
