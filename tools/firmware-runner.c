#define _POSIX_C_SOURCE 200809L

#include "pcfx_machine.h"
#include "ovadrive_sha256.h"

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
#define MAX_PREFIX_ATTEMPTS 8U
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
    bool count_writes;
    uint32_t attempts;
    uint32_t milliseconds;
    uint32_t next_pc;
    uint32_t ram_address;
    uint32_t ram_word;
    unsigned prefix_count;
    uint32_t prefix_pc[MAX_PREFIX_ATTEMPTS];
};

static bool firmware_identity_matches(const uint8_t bytes[PCFX_ROM_SIZE])
{
    char digest[65];

    _Static_assert(PCFX_ROM_SIZE % 64U == 0, "ROM must fill SHA-256 blocks");
    ovadrive_sha256(bytes, PCFX_ROM_SIZE, digest);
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
           spec->milliseconds > 0 && spec->milliseconds <= MAX_RUN_MS &&
           parse_u32(args[2], &spec->next_pc) && spec->next_pc % 2U == 0 &&
           parse_u32(args[3], &spec->ram_address) &&
           spec->ram_address % 4U == 0 && spec->ram_address <= PCFX_RAM_SIZE - 4U &&
           parse_u32(args[4], &spec->ram_word);
}

static bool parse_prefix(int count, char *const args[], struct run_spec *spec)
{
    if (count < 5 || (unsigned)(count - 3) > MAX_PREFIX_ATTEMPTS ||
        !parse_u32(args[0], &spec->attempts) ||
        spec->attempts == 0 || spec->attempts > MAX_PREFIX_ATTEMPTS ||
        !parse_u32(args[1], &spec->milliseconds) ||
        spec->milliseconds == 0 || spec->milliseconds > MAX_RUN_MS ||
        !parse_u32(args[2], &spec->ram_word)) {
        return false;
    }
    spec->prefix_count = (unsigned)(count - 3);
    spec->ram_address = 0;
    for (unsigned i = 0; i < spec->prefix_count; ++i) {
        uint32_t *pc = &spec->prefix_pc[i];
        if (!parse_u32(args[i + 3], pc) || *pc < PCFX_ROM_BASE || *pc % 2U != 0) {
            return false;
        }
    }
    return true;
}

/* Ends a run record, with the discarded-write count when asked for. */
static void end_record(const struct pcfx_machine *machine,
                       const struct run_spec *spec)
{
    if (spec->count_writes) {
        printf(" discarded-writes=%" PRIu64, machine->discarded_writes);
    }
    putchar('\n');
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

static int run_machine(struct pcfx_machine *machine, const uint8_t *bytes,
                       const struct run_spec *spec)
{
    struct timespec start;
    uint32_t attempts = 0;
    const char *limit = "attempts";

    if (clock_gettime(CLOCK_MONOTONIC, &start) != 0 ||
        !pcfx_machine_reset(machine, bytes, PCFX_ROM_SIZE)) {
        puts("outcome=host-error reason=setup");
        return EXIT_HOST_ERROR;
    }
    while (attempts < spec->attempts) {
        struct timespec now;
        int64_t elapsed_ns;
        uint32_t word;
        uint32_t stepped_pc = machine->pc;
        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            puts("outcome=host-error reason=clock");
            return EXIT_HOST_ERROR;
        }
        elapsed_ns = ((int64_t)now.tv_sec - (int64_t)start.tv_sec) * INT64_C(1000000000) +
                     ((int64_t)now.tv_nsec - (int64_t)start.tv_nsec);
        if (elapsed_ns >= (int64_t)spec->milliseconds * INT64_C(1000000)) {
            limit = "runtime";
            break;
        }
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
                           (unsigned)stop->drive_command, (int)stop->drive_atn);
                }
                printf(" attempts=%" PRIu32, attempts);
            } else if (stop->has_address) {
                printf("outcome=guest-stop fault=%s pc=0x%08" PRIx32
                       " address=0x%08" PRIx32 " attempts=%" PRIu32,
                       fault_name(stop->cause), stop->pc, stop->address, attempts);
            } else {
                printf("outcome=guest-stop fault=%s pc=0x%08" PRIx32
                       " attempts=%" PRIu32,
                       fault_name(stop->cause), stop->pc, attempts);
            }
            end_record(machine, spec);
            return EXIT_GUEST_STOP;
        }
        if (spec->prefix_count != 0) {
            uint32_t expected_pc = spec->prefix_pc[attempts - 1U];
            if (machine->pc != expected_pc) {
                printf("outcome=wrong-result reason=prefix-pc pc=0x%08" PRIx32
                       " stepped-pc=0x%08" PRIx32 " expected-pc=0x%08" PRIx32
                       " attempts=%" PRIu32,
                       machine->pc, stepped_pc, expected_pc, attempts);
                end_record(machine, spec);
                return EXIT_WRONG_RESULT;
            }
        }
        if (spec->prefix_count != 0 ? attempts == spec->prefix_count
                                    : machine->pc == spec->next_pc) {
            if (!pcfx_machine_read_ram_word(machine, spec->ram_address, &word)) {
                puts("outcome=host-error reason=ram-read");
                return EXIT_HOST_ERROR;
            }
            bool reached = word == spec->ram_word;
            printf("outcome=%s pc=0x%08" PRIx32 " stepped-pc=0x%08" PRIx32
                   " ram-address=0x%08" PRIx32,
                   reached ? "reached" : "wrong-result", machine->pc, stepped_pc,
                   spec->ram_address);
            /* A guest value is not reportable; only authored images show it. */
#if defined(OVADRIVE_TEST_FIRMWARE_SHA256) && !defined(OVADRIVE_TEST_HIDE_RAM_WORD)
            printf(" word=0x%08" PRIx32, word);
#endif
            printf(" attempts=%" PRIu32, attempts);
            end_record(machine, spec);
            return reached ? EXIT_REACHED : EXIT_WRONG_RESULT;
        }
    }
    printf("outcome=budget-exhausted limit=%s pc=0x%08" PRIx32
           " attempts=%" PRIu32, limit, machine->pc, attempts);
    end_record(machine, spec);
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
    /* --count-writes before --run or --run-prefix adds a count to the record. */
    if (argc > 2 && strcmp(argv[1], "--count-writes") == 0 &&
        strncmp(argv[2], "--run", 5) == 0) {
        spec.count_writes = true;
        ++argv;
        --argc;
    }
    bool qualify = argc == 3 && strcmp(argv[1], "--qualify") == 0;
    bool run = argc == 8 && strcmp(argv[1], "--run") == 0 &&
               parse_run(argv + 3, &spec);
    bool prefix = argc >= 8 && strcmp(argv[1], "--run-prefix") == 0 &&
                  parse_prefix(argc - 3, argv + 3, &spec);
    uint8_t *bytes;
    const char *refusal;
    int status = EXIT_REACHED;

    if (!qualify && !run && !prefix) {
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
            status = run_machine(machine, bytes, &spec);
            free(machine);
        }
    }

    free(bytes);
    if (fflush(stdout) == EOF) {
        return EXIT_HOST_ERROR;
    }
    return status;
}
