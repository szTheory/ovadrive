/* A bounded, derived-only video probe: the same machine the shipped core uses,
 * with the observation block enabled after a cold reset. It reports the first
 * video-enable event and the first non-uniform frame with guest attempt and PC,
 * or the budget outcome. It never prints a register word, a halfword, a pixel
 * or a hash. */
#define _POSIX_C_SOURCE 200809L

#include "ovadrive_sha256.h"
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

enum exit_status {
    EXIT_REACHED = 0,
    EXIT_REFUSED = 1,
    EXIT_WRONG_RESULT = 2,
    EXIT_GUEST_STOP = 3,
    EXIT_BUDGET = 4,
    EXIT_HOST_ERROR = 5
};

struct run_spec {
    uint32_t attempts;
    uint32_t milliseconds;
};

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

/* The first set layer in the fixed reporting order. */
static const char *layer_name(uint32_t layers)
{
    static const char *const names[7] = {
        "vdc-a", "vdc-b", "bg0", "bg1", "bg2", "bg3", "rainbow"
    };
    for (unsigned i = 0U; i < 7U; ++i) {
        if ((layers & (UINT32_C(1) << i)) != 0U) {
            return names[i];
        }
    }
    return "none";
}

static void print_counts(const struct pcfx_video_observation *observation)
{
    printf("counts=vdc-a=%" PRIu32 "/%" PRIu32
           " vdc-b=%" PRIu32 "/%" PRIu32,
           observation->vdc_nonzero[0], observation->vdc_distinct[0],
           observation->vdc_nonzero[1], observation->vdc_distinct[1]);
    for (unsigned n = 0U; n < 4U; ++n) {
        printf(" bg%u=%" PRIu32 "/%" PRIu32, n, observation->bg_nonzero[n],
               observation->bg_distinct[n]);
    }
    printf(" rainbow=%" PRIu32 "/%" PRIu32 "\n",
           observation->rainbow_nonzero, observation->rainbow_distinct);
}

static void print_layers(const struct pcfx_video_observation *observation)
{
    printf("layers=vdc-a=%u vdc-b=%u", observation->vdc_enabled[0] ? 1U : 0U,
           observation->vdc_enabled[1] ? 1U : 0U);
    for (unsigned n = 0U; n < 4U; ++n) {
        printf(" bg%u=%u", n, observation->bg_enabled[n] ? 1U : 0U);
    }
    printf(" rainbow=%u\n", observation->rainbow_layer_enable ? 1U : 0U);
}

static void print_vce(const struct pcfx_video_observation *observation)
{
    printf("vce=vdc-bg=%u vdc-spr=%u\n",
           observation->vce_vdc_bg_enable ? 1U : 0U,
           observation->vce_vdc_spr_enable ? 1U : 0U);
}

static int run_probe(struct pcfx_machine *machine, const uint8_t *bytes,
                     const struct run_spec *spec)
{
    struct timespec start;
    uint32_t attempts = 0;
    const char *limit = "attempts";
    bool enable_reported = false;

    if (clock_gettime(CLOCK_MONOTONIC, &start) != 0 ||
        !pcfx_machine_reset(machine, bytes, PCFX_ROM_SIZE)) {
        puts("outcome=host-error reason=setup");
        return EXIT_HOST_ERROR;
    }
    machine->video_observation.enabled = true;
    while (attempts < spec->attempts) {
        struct timespec now;
        int64_t elapsed_ns;
        const struct pcfx_video_observation *observation =
            &machine->video_observation;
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
        machine->video_observation.attempt = attempts + 1U;
        ++attempts;
        if (pcfx_machine_step(machine) != PCFX_STEP_OK) {
            const struct pcfx_stop *stop = &machine->stop;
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
                           (unsigned)stop->drive_command,
                           (int)stop->drive_atn);
                }
                printf(" attempts=%" PRIu32 "\n", attempts);
            } else if (stop->has_address) {
                printf("outcome=guest-stop fault=%s pc=0x%08" PRIx32
                       " address=0x%08" PRIx32 " attempts=%" PRIu32 "\n",
                       fault_name(stop->cause), stop->pc, stop->address,
                       attempts);
            } else {
                printf("outcome=guest-stop fault=%s pc=0x%08" PRIx32
                       " attempts=%" PRIu32 "\n",
                       fault_name(stop->cause), stop->pc, attempts);
            }
            return EXIT_GUEST_STOP;
        }
        if (observation->enable_seen && !enable_reported) {
            printf("event=video-enable attempt=%" PRIu32 " pc=0x%08" PRIx32
                   " layer=%s\n",
                   observation->enable_attempt, observation->enable_pc,
                   layer_name(observation->enable_layers));
            enable_reported = true;
        }
        if (observation->nonuniform_seen) {
            /* The predicate scans all retained VRAM gated only by the display
             * enable bits; it does not consult the active display window. The
             * record is therefore named for what it measures: non-uniform VRAM,
             * an upper bound on when content could have become visible. */
            printf("frame=non-uniform-vram attempt=%" PRIu32 " pc=0x%08" PRIx32
                   " layer=%s\n",
                   observation->nonuniform_attempt,
                   observation->nonuniform_pc,
                   layer_name(observation->nonuniform_layers));
            print_counts(observation);
            print_layers(observation);
            print_vce(observation);
            printf("outcome=reached layer=%s\n",
                   layer_name(observation->nonuniform_layers));
            return EXIT_REACHED;
        }
    }
    print_counts(&machine->video_observation);
    print_layers(&machine->video_observation);
    print_vce(&machine->video_observation);
    printf("outcome=budget-exhausted limit=%s pc=0x%08" PRIx32
           " attempts=%" PRIu32 "\n",
           limit, machine->pc, attempts);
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
    bool run = argc == 5 && strcmp(argv[1], "--run") == 0 &&
               parse_run(argv + 3, &spec);
    uint8_t *bytes;
    const char *refusal;
    int status = EXIT_REACHED;

    if (!qualify && !run) {
        puts("outcome=host-error reason=usage");
        return EXIT_HOST_ERROR;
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
            status = run_probe(machine, bytes, &spec);
            free(machine);
        }
    }

    free(bytes);
    if (fflush(stdout) == EOF) {
        return EXIT_HOST_ERROR;
    }
    return status;
}
