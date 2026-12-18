/* Authored machine-frame witness: pins the frame seam's reset, composition and
 * clearing contract without the real firmware. */
#include "pcfx_machine.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WITNESS_PC UINT32_C(0xffffff00)
/* The Phase 7 probe record puts the first raster wrap near attempt 119673 for
 * this authored loop; use a fixed budget past it for one wrap. */
#define ONE_WRAP_BUDGET 200000U
#define TWO_WRAP_BUDGET 300000U

static int failures;
static unsigned test_number;
static bool quiet;

static void report_test(const char *name, bool passed, const char *detail)
{
    ++test_number;
    if (!quiet) {
        printf("%s %u - %s\n", passed ? "ok" : "not ok", test_number, name);
        if (detail != NULL) {
            printf("# %s\n", detail);
        }
    } else if (!passed) {
        fprintf(stderr, "not ok %u - %s\n", test_number, name);
        if (detail != NULL) {
            fprintf(stderr, "# %s\n", detail);
        }
    }
    if (!passed) {
        ++failures;
    }
}

static uint8_t *new_rom(void)
{
    return (uint8_t *)calloc(PCFX_ROM_SIZE, 1U);
}

static struct pcfx_machine *new_machine(void)
{
    return (struct pcfx_machine *)calloc(1U, sizeof(struct pcfx_machine));
}

static bool emit_halfword(uint8_t *rom, uint32_t address, uint16_t value)
{
    size_t offset;
    if (rom == NULL || address < PCFX_ROM_BASE ||
        (uint32_t)(address - PCFX_ROM_BASE) > PCFX_ROM_SIZE - 2U) {
        return false;
    }
    offset = (size_t)(address - PCFX_ROM_BASE);
    rom[offset] = (uint8_t)(value & UINT16_C(0x00ff));
    rom[offset + 1U] = (uint8_t)(value >> 8);
    return true;
}

static bool emit_instruction(uint8_t *rom,
                             uint32_t address,
                             uint16_t first,
                             uint16_t second)
{
    if (address > UINT32_MAX - 3U) {
        return false;
    }
    return emit_halfword(rom, address, first) &&
           emit_halfword(rom, address + 2U, second);
}

static bool emit_reset_jump(uint8_t *rom)
{
    /* JR -0xf0 from reset to WITNESS_PC. */
    return emit_instruction(rom, PCFX_RESET_PC, UINT16_C(0xabff),
                            UINT16_C(0xff10));
}

static bool emit_jr_self(uint8_t *rom, uint32_t address)
{
    return emit_instruction(rom, address, UINT16_C(0xa800), UINT16_C(0x0000));
}

/* A minimal looping guest that stays resident long enough to cross raster
 * wraps. */
static bool build_loop(uint8_t *rom)
{
    return emit_reset_jump(rom) && emit_jr_self(rom, WITNESS_PC);
}

static bool frame_is_clear(const struct pcfx_video_frame *frame)
{
    struct pcfx_video_frame zero;
    memset(&zero, 0, sizeof(zero));
    return memcmp(frame, &zero, sizeof(zero)) == 0;
}

static bool frame_pixels_are_zero(const struct pcfx_video_frame *frame)
{
    for (uint32_t i = 0U; i < PCFX_VIDEO_FRAME_MAX_PIXELS; ++i) {
        if (frame->pixels[i] != UINT32_C(0x00000000)) {
            return false;
        }
    }
    return true;
}

/* Steps until the seam reports a completed frame, or the budget runs out.
 * Returns the attempts used. */
static unsigned run_until_valid(struct pcfx_machine *machine, unsigned budget)
{
    unsigned attempts = 0U;
    while (attempts < budget) {
        ++attempts;
        if (pcfx_machine_step(machine) != PCFX_STEP_OK ||
            machine->video_frame.valid) {
            break;
        }
    }
    return attempts;
}

/* Steps until the counter reaches at least the target, or the budget ends. */
static unsigned run_until_counter(struct pcfx_machine *machine,
                                  uint64_t target,
                                  unsigned budget)
{
    unsigned attempts = 0U;
    while (attempts < budget) {
        ++attempts;
        if (pcfx_machine_step(machine) != PCFX_STEP_OK ||
            machine->video_frame.counter >= target) {
            break;
        }
    }
    return attempts;
}

static void test_reset_clears_frame(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = rom != NULL && machine != NULL &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE) &&
                  !machine->video_frame.enabled &&
                  !machine->video_frame.valid &&
                  machine->video_frame.counter == 0U &&
                  machine->video_frame.width == 0U &&
                  machine->video_frame.height == 0U &&
                  frame_is_clear(&machine->video_frame);
    report_test("cold reset clears and disables the frame block", passed,
                NULL);
    free(machine);
    free(rom);
}

static void test_first_wrap_composes_black_frame(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = rom != NULL && machine != NULL && build_loop(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        machine->video_frame.enabled = true;
        (void)run_until_valid(machine, ONE_WRAP_BUDGET);
        passed = machine->video_frame.valid &&
                 machine->video_frame.counter == 1U &&
                 machine->video_frame.width == (uint16_t)512U &&
                 machine->video_frame.height == (uint16_t)480U &&
                 frame_pixels_are_zero(&machine->video_frame);
    }
    report_test("the first wrap composes one black 512x480 frame", passed,
                NULL);
    free(machine);
    free(rom);
}

static void test_second_wrap_advances_counter(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = rom != NULL && machine != NULL && build_loop(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        machine->video_frame.enabled = true;
        (void)run_until_valid(machine, ONE_WRAP_BUDGET);
        (void)run_until_counter(machine, 2U, TWO_WRAP_BUDGET);
        passed = machine->video_frame.valid &&
                 machine->video_frame.counter == 2U &&
                 frame_pixels_are_zero(&machine->video_frame);
    }
    report_test("the next wrap advances the counter to 2 and stays valid",
                passed, NULL);
    free(machine);
    free(rom);
}

static void test_second_reset_clears_frame(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = rom != NULL && machine != NULL && build_loop(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        machine->video_frame.enabled = true;
        (void)run_until_valid(machine, ONE_WRAP_BUDGET);
        passed = machine->video_frame.valid &&
                 pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE) &&
                 !machine->video_frame.enabled &&
                 !machine->video_frame.valid &&
                 machine->video_frame.counter == 0U &&
                 frame_is_clear(&machine->video_frame);
    }
    report_test("a second cold reset clears the composed frame block", passed,
                NULL);
    free(machine);
    free(rom);
}

static void test_palette_and_compositor_stay_zero(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = rom != NULL && machine != NULL && build_loop(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        bool zero = true;
        machine->video_frame.enabled = true;
        (void)run_until_valid(machine, ONE_WRAP_BUDGET);
        passed = machine->video_frame.valid;
        if (passed) {
            for (uint32_t i = 0U; i < PCFX_VIDEO_PALETTE_ENTRIES; ++i) {
                if (machine->video_frame.palette[i] != 0U) {
                    zero = false;
                }
            }
        }
        passed = passed && zero &&
                 machine->video_frame.compositor_control == 0U;
    }
    report_test("composition writes no palette or compositor content", passed,
                NULL);
    free(machine);
    free(rom);
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--quiet") == 0) {
        quiet = true;
    } else if (argc != 1) {
        return EXIT_FAILURE;
    }
    if (!quiet) {
        puts("TAP version 13");
    }
    test_reset_clears_frame();
    test_first_wrap_composes_black_frame();
    test_second_wrap_advances_counter();
    test_second_reset_clears_frame();
    test_palette_and_compositor_stay_zero();
    if (!quiet) {
        printf("1..%u\n", test_number);
    }
    /* A run that checked nothing has not passed. */
    return failures == 0 && test_number != 0U ? EXIT_SUCCESS
                                             : EXIT_FAILURE;
}
