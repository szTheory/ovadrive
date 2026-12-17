// SPDX-License-Identifier: Apache-2.0
// Times the machine on an authored load-add-store loop. It says how fast the
// interpreter runs that loop, not how fast a game or firmware runs.
#define _POSIX_C_SOURCE 200809L
#include "pcfx_machine.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TICKS_PER_SECOND 21477270.0
#define MAX_MILLISECONDS 600000UL
#define COUNTER_ADDRESS UINT32_C(0x40)

static void put_halfword(uint8_t *rom, uint32_t address, uint16_t value)
{
    size_t offset = (size_t)(address - PCFX_ROM_BASE);
    rom[offset] = (uint8_t)(value & UINT16_C(0xff));
    rom[offset + 1U] = (uint8_t)(value >> 8);
}

static double seconds(const struct timespec *from, const struct timespec *to)
{
    return (double)(to->tv_sec - from->tv_sec) +
           (double)(to->tv_nsec - from->tv_nsec) / 1e9;
}

int main(int argc, char **argv)
{
    /* LD.W 0x40[r0], r1; ADD 1, r1; ST.W r1, 0x40[r0]; BR back ten bytes. */
    static const uint16_t loop[] = {0xcc20U, 0x0040U, 0x4421U,
                                    0xdc20U, 0x0040U, 0x8bf6U};
    const char *plant = argc == 3 ? argv[2] : "";
    struct pcfx_machine *machine = malloc(sizeof(*machine));
    uint8_t *rom = calloc(1U, PCFX_ROM_SIZE);
    struct timespec start, stop;
    uint64_t instructions = 0U;
    uint64_t target;
    unsigned long milliseconds;
    uint32_t counter = 0U;
    char *end = NULL;
    double guest, host;
    int status = EXIT_FAILURE;

    milliseconds = argc >= 2 ? strtoul(argv[1], &end, 10) : 0UL;
    if (argc < 2 || argc > 3 || argv[1][0] < '0' || argv[1][0] > '9' ||
        *end != '\0' || milliseconds == 0UL ||
        milliseconds > MAX_MILLISECONDS ||
        (argc == 3 && strcmp(plant, "--plant-stop") != 0 &&
         strcmp(plant, "--plant-idle") != 0)) {
        puts("machine-speed=bad-duration");
        goto done;
    }
    if (machine == NULL || rom == NULL) {
        puts("machine-speed=no-memory");
        goto done;
    }
    for (unsigned index = 0U; index < sizeof(loop) / sizeof(loop[0]);
         ++index) {
        put_halfword(rom, PCFX_RESET_PC + 2U * index, loop[index]);
    }
    if (strcmp(plant, "--plant-stop") == 0) {
        put_halfword(rom, PCFX_RESET_PC, 0x6c00U); /* reserved opcode */
    } else if (strcmp(plant, "--plant-idle") == 0) {
        put_halfword(rom, PCFX_RESET_PC, 0x8a00U); /* branch to itself */
    }
    target = (uint64_t)((double)milliseconds * TICKS_PER_SECOND / 1000.0);
    if (!pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE) ||
        clock_gettime(CLOCK_MONOTONIC, &start) != 0) {
        puts("machine-speed=setup-failed");
        goto done;
    }
    while (machine->clock < target) {
        if (pcfx_machine_step(machine) != PCFX_STEP_OK) {
            puts("machine-speed=guest-stopped");
            goto done;
        }
        ++instructions;
    }
    if (clock_gettime(CLOCK_MONOTONIC, &stop) != 0) {
        puts("machine-speed=setup-failed");
        goto done;
    }
    if (!pcfx_machine_read_ram_word(machine, COUNTER_ADDRESS, &counter) ||
        counter == 0U) {
        puts("machine-speed=no-progress");
        goto done;
    }
    guest = (double)machine->clock / TICKS_PER_SECOND;
    host = seconds(&start, &stop);
    printf("machine-speed guest-seconds=%.3f instructions=%" PRIu64
           " host-seconds=%.3f realtime-multiple=%.2f\n",
           guest, instructions, host, host > 0.0 ? guest / host : 0.0);
    status = EXIT_SUCCESS;
done:
    free(rom);
    free(machine);
    return status;
}
