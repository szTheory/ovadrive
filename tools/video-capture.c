/* A bounded, derived-only private capture: the same machine the shipped core
 * uses, with the frame seam enabled after a cold reset. It copies out the first
 * completed frame and writes it as PPM or raw below <cwd>/.local/. It never
 * prints a pixel word, a palette word, a hash or a path, and it writes no file
 * unless a frame was captured. */
#define _POSIX_C_SOURCE 200809L
/* Linux's clang does not declare realpath under _POSIX_C_SOURCE alone;
 * _XOPEN_SOURCE 700 implies POSIX.1-2008 and declares it. */
#define _XOPEN_SOURCE 700
#if defined(__APPLE__)
/* Darwin hides the POSIX O_NOFOLLOW under a strict -std=c11 build. */
#define _DARWIN_C_SOURCE 1
#endif

#include "pcfx_machine.h"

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
/* Long enough for every accepted path; anything longer is refused. */
#define PATH_BUFFER 4096U
/* O_NOFOLLOW refuses a final symlink at open. Where the platform does not
 * expose it, the tool refuses to write at all rather than run without it;
 * OVADRIVE_TEST_NO_NOFOLLOW exercises that refusal deterministically.
 * O_TRUNC is deliberately absent: open only creates a missing file, and the
 * existing contents are truncated later through the validated descriptor.
 * The file is created with O_EXCL first so the tool knows whether the object
 * it opened is one it made; a second open without O_CREAT then never creates
 * or replaces anything, so a failure before truncation cannot discard a
 * pre-existing file the tool never created. */
#if defined(O_NOFOLLOW) && !defined(OVADRIVE_TEST_NO_NOFOLLOW)
#define OUTPUT_NOFOLLOW_AVAILABLE 1
#define OUTPUT_CREATE_FLAGS (O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW)
#define OUTPUT_OPEN_FLAGS (O_WRONLY | O_NOFOLLOW)
#else
#define OUTPUT_NOFOLLOW_AVAILABLE 0
#define OUTPUT_CREATE_FLAGS (O_WRONLY | O_CREAT | O_EXCL)
#define OUTPUT_OPEN_FLAGS (O_WRONLY)
#endif

enum exit_status {
    EXIT_REACHED = 0,
    EXIT_REFUSED = 1,
    EXIT_WRONG_RESULT = 2,
    EXIT_GUEST_STOP = 3,
    EXIT_BUDGET = 4,
    EXIT_HOST_ERROR = 5
};

enum output_format {
    FORMAT_PPM,
    FORMAT_RAW
};

/* --run captures the first completed frame, which for a stock boot predates
 * the first VCE layer enable and is honestly black. --run-vce latches on the
 * first non-zero layer field of the retained picture mode and then captures the
 * first completed frame whose composition used a control with a layer bit, so
 * the backdrop the guest enabled is what is written. --run-vce-masked uses the
 * same VCE layer latch and additionally sets the host-only
 * video_frame.bg0_masked field after the cold reset, so the compositor
 * declines the KING BG0 layer and the composed frame is the uniform entry-0
 * backdrop; the attempt and runtime bounds and the two-line record shape are
 * unchanged. A frame that completes
 * after the guest has cleared the layer bits is not written: the wait carries
 * on for the next layer-enabled frame, bounded by the same attempt and runtime
 * ceilings, and ends budget-exhausted with no file if none completes. The
 * bounds, refusal order and record shape are shared. */
struct run_spec {
    uint32_t attempts;
    uint32_t milliseconds;
    const char *output;
    enum output_format format;
    bool wait_for_vce;
    bool mask_bg0;
};

static uint32_t rotate_right(uint32_t word, unsigned count)
{
    return (word >> count) | (word << (32U - count));
}

/* SHA-256 compression per FIPS 180-4 sections 4.2.2 and 6.2.2. Copied from
 * tools/video-probe.c; the capture must not carry a second hash. */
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

static bool firmware_identity_matches(const uint8_t bytes[PCFX_ROM_SIZE])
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
    return strcmp(digest, FIRMWARE_SHA256) == 0;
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

/* The extension decides the format, and nothing else does. */
static bool parse_extension(const char *path, enum output_format *format)
{
    const char *base = strrchr(path, '/');
    const char *dot;

    base = base == NULL ? path : base + 1;
    dot = strrchr(base, '.');
    if (dot == NULL) {
        return false;
    }
    if (strcmp(dot, ".ppm") == 0) {
        *format = FORMAT_PPM;
        return true;
    }
    if (strcmp(dot, ".raw") == 0) {
        *format = FORMAT_RAW;
        return true;
    }
    return false;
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

/* The output must be a plain file at or under <cwd>/.local/. The parent must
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
 * names it through F_GETPATH; Linux through /proc/self/fd. Where a mechanism
 * is compiled in, a failure to name the object is a real signal and refuses
 * the write. Only platforms with neither mechanism fall back to the admission
 * check plus O_NOFOLLOW, the documented weaker guard against a concurrent
 * parent-component rename. The test seams report a path outside the root or a
 * failure so both refusals are exercised deterministically. */
#if defined(OVADRIVE_TEST_DESCRIPTOR_ESCAPE) || \
    defined(OVADRIVE_TEST_DESCRIPTOR_PATH_FAIL)
#define OUTPUT_DESCRIPTOR_PATH_AVAILABLE 1
#elif (defined(__APPLE__) && defined(F_GETPATH)) || defined(__linux__)
#define OUTPUT_DESCRIPTOR_PATH_AVAILABLE 1
#else
#define OUTPUT_DESCRIPTOR_PATH_AVAILABLE 0
#endif

#if OUTPUT_DESCRIPTOR_PATH_AVAILABLE
static bool descriptor_path(int fd, char resolved[PATH_BUFFER])
{
#if defined(OVADRIVE_TEST_DESCRIPTOR_ESCAPE)
    (void)fd;
    (void)snprintf(resolved, PATH_BUFFER, "%s", "/");
    return true;
#elif defined(OVADRIVE_TEST_DESCRIPTOR_PATH_FAIL)
    (void)fd;
    (void)resolved;
    return false;
#elif defined(__APPLE__) && defined(F_GETPATH)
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

static void print_guest_stop(const struct pcfx_stop *stop, uint32_t attempts)
{
    /* Every cause past a successful fetch has an opcode. */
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
                   (unsigned)stop->drive_command, (int)stop->drive_atn);
        }
        printf(" attempts=%" PRIu32 "\n", attempts);
    } else if (stop->has_address) {
        printf("outcome=guest-stop fault=%s pc=0x%08" PRIx32
               " address=0x%08" PRIx32 " attempts=%" PRIu32 "\n",
               fault_name(stop->cause), stop->pc, stop->address, attempts);
    } else {
        printf("outcome=guest-stop fault=%s pc=0x%08" PRIx32
               " attempts=%" PRIu32 "\n",
               fault_name(stop->cause), stop->pc, attempts);
    }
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

/* PPM: a P6 header, then R, G and B from pixel bits 16-23, 8-15 and 0-7. */
static bool write_ppm(FILE *out, const uint32_t *pixels, size_t width,
                      size_t height)
{
    char header[64];
    uint8_t row[PCFX_VIDEO_FRAME_MAX_WIDTH * 3U];
    int header_length = snprintf(header, sizeof(header), "P6\n%zu %zu\n255\n",
                                 width, height);

    if (header_length <= 0 || (size_t)header_length >= sizeof(header)) {
        return false;
    }
    if (fwrite(header, 1U, (size_t)header_length, out) !=
        (size_t)header_length) {
        return false;
    }
    for (size_t y = 0; y < height; ++y) {
        for (size_t x = 0; x < width; ++x) {
            uint32_t pixel = pixels[y * width + x];
            row[x * 3U] = (uint8_t)((pixel >> 16) & UINT32_C(0xff));
            row[x * 3U + 1U] = (uint8_t)((pixel >> 8) & UINT32_C(0xff));
            row[x * 3U + 2U] = (uint8_t)(pixel & UINT32_C(0xff));
        }
        if (fwrite(row, 1U, width * 3U, out) != width * 3U) {
            return false;
        }
    }
    return true;
}

/* Raw: four explicit little-endian bytes per pixel, never the native object. */
static bool write_raw(FILE *out, const uint32_t *pixels, size_t width,
                      size_t height)
{
    uint8_t row[PCFX_VIDEO_FRAME_MAX_WIDTH * 4U];

    for (size_t y = 0; y < height; ++y) {
        for (size_t x = 0; x < width; ++x) {
            uint32_t pixel = pixels[y * width + x];
            row[x * 4U] = (uint8_t)(pixel & UINT32_C(0xff));
            row[x * 4U + 1U] = (uint8_t)((pixel >> 8) & UINT32_C(0xff));
            row[x * 4U + 2U] = (uint8_t)((pixel >> 16) & UINT32_C(0xff));
            row[x * 4U + 3U] = (uint8_t)((pixel >> 24) & UINT32_C(0xff));
        }
        if (fwrite(row, 1U, width * 4U, out) != width * 4U) {
            return false;
        }
    }
    return true;
}

/* Discard the partial output only when the path still names the object the
 * descriptor opened (same device and inode). After a parent-component rename
 * the path can resolve to a different file outside the root; unlinking it then
 * would delete a file the tool never wrote. A mismatch leaves the partial file
 * in place and the caller still reports the host error. */
static void discard_output(const char *path, const struct stat *identity)
{
    struct stat now;

    if (lstat(path, &now) == 0 && now.st_dev == identity->st_dev &&
        now.st_ino == identity->st_ino) {
        (void)remove(path);
    }
}

/* Write after the copy-out: the file is opened only once a frame exists. The
 * descriptor is the object written, so it is re-checked after open: a regular
 * file whose resolved path is still under <cwd>/.local. */
static int write_capture(const struct run_spec *spec, const uint32_t *pixels,
                         const struct pcfx_video_frame_view *view,
                         uint32_t nonblack, uint32_t attempts)
{
    char header[64];
#if OUTPUT_DESCRIPTOR_PATH_AVAILABLE
    char resolved[PATH_BUFFER];
#endif
    struct stat info;
    size_t byte_count;
    bool written;
    bool created = false;
    FILE *out;
    int fd = open(spec->output, OUTPUT_CREATE_FLAGS, 0644);

    if (fd >= 0) {
        /* This open made the object, so a later refusal may discard it. */
        created = true;
    } else if (errno == EEXIST) {
        /* The file existed before this run: open it without creating or
         * replacing it, and never discard it before truncation succeeds. */
        fd = open(spec->output, OUTPUT_OPEN_FLAGS, 0644);
    }
    if (fd < 0) {
        puts("outcome=host-error reason=host");
        return EXIT_HOST_ERROR;
    }
    if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) {
        (void)close(fd);
        puts("outcome=host-error reason=host");
        return EXIT_HOST_ERROR;
    }
    /* A parent component renamed between admission and open moves the object.
     * Where the platform exposes a descriptor path, both a failure to name the
     * object and a name outside the root refuse the write. Where it exposes
     * none, the admission check plus O_NOFOLLOW is the documented weaker
     * guard. Do not unlink by path here, which could now name a different
     * file. Nothing has been truncated yet: the file was only created if it
     * was absent, so a refusal leaves any existing contents untouched. */
#if OUTPUT_DESCRIPTOR_PATH_AVAILABLE
    if (!descriptor_path(fd, resolved) || !path_under_local_root(resolved)) {
        (void)close(fd);
        puts("outcome=host-error reason=host");
        return EXIT_HOST_ERROR;
    }
#endif
    /* Only now mutate the validated object: truncate through the descriptor,
     * never through the path. */
    if (ftruncate(fd, 0) != 0) {
        (void)close(fd);
        /* The failed truncation changed nothing. Discard only an empty file
         * this open created; a pre-existing file is left byte-for-byte
         * intact for the caller to inspect. */
        if (created) {
            discard_output(spec->output, &info);
        }
        puts("outcome=host-error reason=host");
        return EXIT_HOST_ERROR;
    }
    out = fdopen(fd, "wb");
    if (out == NULL) {
        (void)close(fd);
        discard_output(spec->output, &info);
        puts("outcome=host-error reason=host");
        return EXIT_HOST_ERROR;
    }
    if (view->pixel_count > (size_t)PCFX_VIDEO_FRAME_MAX_PIXELS) {
        (void)fclose(out);
        discard_output(spec->output, &info);
        puts("outcome=host-error reason=host");
        return EXIT_HOST_ERROR;
    }
    if (spec->format == FORMAT_PPM) {
        int header_length = snprintf(header, sizeof(header),
                                     "P6\n%zu %zu\n255\n", view->width,
                                     view->height);
        if (header_length <= 0 || (size_t)header_length >= sizeof(header)) {
            (void)fclose(out);
            discard_output(spec->output, &info);
            puts("outcome=host-error reason=host");
            return EXIT_HOST_ERROR;
        }
        byte_count = (size_t)header_length + view->pixel_count * 3U;
        written = write_ppm(out, pixels, view->width, view->height);
    } else {
        byte_count = view->pixel_count * 4U;
        written = write_raw(out, pixels, view->width, view->height);
    }
    if (!written) {
        (void)fclose(out);
        discard_output(spec->output, &info);
        puts("outcome=host-error reason=host");
        return EXIT_HOST_ERROR;
    }
    if (fflush(out) == EOF) {
        (void)fclose(out);
        discard_output(spec->output, &info);
        puts("outcome=host-error reason=host");
        return EXIT_HOST_ERROR;
    }
    if (fclose(out) != 0) {
        discard_output(spec->output, &info);
        puts("outcome=host-error reason=host");
        return EXIT_HOST_ERROR;
    }
    printf("frame=captured counter=%" PRIu64 " width=%zu height=%zu"
           " pixels=%zu nonblack=%" PRIu32 "\n",
           view->counter, view->width, view->height, view->pixel_count,
           nonblack);
    printf("outcome=captured format=%s bytes=%zu attempts=%" PRIu32 "\n",
           spec->format == FORMAT_PPM ? "ppm" : "raw", byte_count, attempts);
    return EXIT_REACHED;
}

static int run_capture(struct pcfx_machine *machine, const uint8_t *bytes,
                       const struct run_spec *spec)
{
    struct timespec start;
    uint32_t attempts = 0;
    const char *limit = "attempts";
    /* Set once the retained picture mode first names any layer; target is the
     * next frame to complete after that moment. A frame that was already valid
     * when the guest enabled a layer is never the one captured, because its
     * counter is at or below the baseline the latch recorded. */
    bool enabled_seen = false;
    uint64_t target = 0;

    if (clock_gettime(CLOCK_MONOTONIC, &start) != 0 ||
        !pcfx_machine_reset(machine, bytes, PCFX_ROM_SIZE)) {
        puts("outcome=host-error reason=setup");
        return EXIT_HOST_ERROR;
    }
    /* A cold reset leaves the seam disabled; the host enables it again. */
    machine->video_frame.enabled = true;
    if (spec->mask_bg0) {
        machine->video_frame.bg0_masked = true;
    }
    while (attempts < spec->attempts) {
        struct timespec now;
        int64_t elapsed_ns;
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
        ++attempts;
        {
            /* Composition runs at the start of a step with the control the
             * guest had retained before this instruction executed, so remember
             * that value: a frame completing in this step was composed with
             * it, even if the instruction clears the layer bits. */
            uint16_t control_before =
                machine->video_frame.compositor_control;
            uint64_t counter_before = machine->video_frame.counter;
            bool composed;
            if (pcfx_machine_step(machine) != PCFX_STEP_OK) {
                print_guest_stop(&machine->stop, attempts);
                return EXIT_GUEST_STOP;
            }
            composed = machine->video_frame.counter != counter_before;
            if (spec->wait_for_vce && !enabled_seen &&
                (machine->video_frame.compositor_control &
                 PCFX_VCE_LAYER_BITS) != 0U) {
                enabled_seen = true;
                target = machine->video_frame.counter + 1;
            }
            if (spec->wait_for_vce
                    ? enabled_seen && composed &&
                          (control_before & PCFX_VCE_LAYER_BITS) != 0U &&
                          machine->video_frame.counter >= target
                    : machine->video_frame.valid) {
                struct pcfx_video_frame_view view;
                uint32_t *pixels = (uint32_t *)malloc(
                    (size_t)PCFX_VIDEO_FRAME_MAX_PIXELS * sizeof(uint32_t));
                uint32_t nonblack;
                if (pixels == NULL) {
                    puts("outcome=host-error reason=host");
                    return EXIT_HOST_ERROR;
                }
                if (!pcfx_machine_capture_frame(
                        machine, pixels, (size_t)PCFX_VIDEO_FRAME_MAX_PIXELS,
                        &view)) {
                    free(pixels);
                    puts("outcome=host-error reason=host");
                    return EXIT_HOST_ERROR;
                }
                nonblack = count_nonblack(pixels, view.pixel_count);
                {
                    int status = write_capture(spec, pixels, &view, nonblack,
                                               attempts);
                    free(pixels);
                    return status;
                }
            }
        }
    }
    printf("outcome=budget-exhausted limit=%s attempts=%" PRIu32 "\n", limit,
           attempts);
    return EXIT_BUDGET;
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
    bool run = argc == 6 &&
               (strcmp(argv[1], "--run") == 0 ||
                strcmp(argv[1], "--run-vce") == 0 ||
                strcmp(argv[1], "--run-vce-masked") == 0) &&
               parse_run(argv + 3, &spec);
    uint8_t *bytes;
    const char *refusal;
    int status = EXIT_REACHED;

    if (!qualify && !run) {
        puts("outcome=host-error reason=usage");
        return EXIT_HOST_ERROR;
    }
    if (run) {
        spec.output = argv[5];
        spec.mask_bg0 = strcmp(argv[1], "--run-vce-masked") == 0;
        spec.wait_for_vce = spec.mask_bg0 || strcmp(argv[1], "--run-vce") == 0;
        /* The extension and the containment refusal come before admission. */
        if (!parse_extension(spec.output, &spec.format)) {
            puts("outcome=host-error reason=usage");
            return EXIT_HOST_ERROR;
        }
        /* Without O_NOFOLLOW the final component cannot be pinned at open, so
         * no write is attempted at all. */
        if (!OUTPUT_NOFOLLOW_AVAILABLE) {
            puts("outcome=host-error reason=no-nofollow");
            return EXIT_HOST_ERROR;
        }
        if (!output_path_allowed(spec.output)) {
            puts("outcome=host-error reason=path");
            return EXIT_HOST_ERROR;
        }
    }
    if (sigemptyset(&action.sa_mask) != 0 ||
        sigaction(SIGALRM, &action, NULL) != 0) {
        puts("outcome=host-error reason=watchdog");
        return EXIT_HOST_ERROR;
    }
    (void)alarm(WATCHDOG_SECONDS);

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
    } else {
        struct pcfx_machine *machine = malloc(sizeof(*machine));
        if (machine == NULL) {
            puts("outcome=host-error reason=allocation");
            status = EXIT_HOST_ERROR;
        } else {
            status = run_capture(machine, bytes, &spec);
            free(machine);
        }
    }

    free(bytes);
    if (fflush(stdout) == EOF) {
        return EXIT_HOST_ERROR;
    }
    return status;
}
