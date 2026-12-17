/* Authored VDC/VCE observation witness: pins the derived observation block's
 * reset, gating and first-event contract without the real firmware. */
#include "pcfx_machine.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WITNESS_PC UINT32_C(0xffffff00)
#define FRAME_BUDGET 200000U
#define VDC_A_SELECT UINT32_C(0x0400)
#define VDC_A_DATA UINT32_C(0x0404)
#define VDC_B_SELECT UINT32_C(0x0500)
#define VDC_B_DATA UINT32_C(0x0504)
#define VCE_SELECT UINT32_C(0x0300)
#define VCE_DATA UINT32_C(0x0304)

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

/* NEC V810 formats: opcode[15:10], reg2[9:5], reg1[4:0], imm16 second. */
static uint16_t imm_opcode(uint16_t opcode, unsigned reg1, unsigned reg2)
{
    return (uint16_t)((uint16_t)(opcode << 10) |
                      (uint16_t)((reg2 & 31U) << 5) |
                      (uint16_t)(reg1 & 31U));
}

/* MOVEA imm16, r0, reg. */
static bool emit_movea(uint8_t *rom, uint32_t address, unsigned reg,
                       uint16_t immediate)
{
    return emit_instruction(rom, address, imm_opcode(UINT16_C(0x28), 0U, reg),
                            immediate);
}

/* OUT.H reg, port[r0]. */
static bool emit_out_h(uint8_t *rom, uint32_t address, unsigned reg,
                       uint32_t port)
{
    return emit_instruction(rom, address,
                            imm_opcode(UINT16_C(0x3d), 0U, reg),
                            (uint16_t)port);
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

/* Select register 5, write the display bits, select register 2 and write two
 * distinct non-zero halfwords. */
static bool build_vdc(uint8_t *rom, uint32_t select_port, uint32_t data_port)
{
    uint32_t at = WITNESS_PC;
    return emit_reset_jump(rom) &&
           emit_movea(rom, at, 1U, UINT16_C(0x0005)) &&
           emit_out_h(rom, at += 4U, 1U, select_port) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x00c0)) &&
           emit_out_h(rom, at += 4U, 1U, data_port) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x0002)) &&
           emit_out_h(rom, at += 4U, 1U, select_port) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x1111)) &&
           emit_out_h(rom, at += 4U, 1U, data_port) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x2222)) &&
           emit_out_h(rom, at += 4U, 1U, data_port) &&
           emit_jr_self(rom, at += 4U);
}

/* Picture mode bits 8 and 9, then identical non-zero halfwords in VDC-A with
 * no control write. */
static bool build_vce_and_uniform(uint8_t *rom)
{
    uint32_t at = WITNESS_PC;
    return emit_reset_jump(rom) &&
           emit_movea(rom, at, 1U, UINT16_C(0x0000)) &&
           emit_out_h(rom, at += 4U, 1U, VCE_SELECT) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x0300)) &&
           emit_out_h(rom, at += 4U, 1U, VCE_DATA) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x0002)) &&
           emit_out_h(rom, at += 4U, 1U, VDC_A_SELECT) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x1111)) &&
           emit_out_h(rom, at += 4U, 1U, VDC_A_DATA) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x1111)) &&
           emit_out_h(rom, at += 4U, 1U, VDC_A_DATA) &&
           emit_jr_self(rom, at += 4U);
}

/* One authored write-only program, used to prove the disabled path stays
 * invisible. It touches every seam the observers attach to. */
static bool build_disabled_path(uint8_t *rom)
{
    uint32_t at = WITNESS_PC;
    return emit_reset_jump(rom) &&
           emit_movea(rom, at, 1U, UINT16_C(0x0005)) &&
           emit_out_h(rom, at += 4U, 1U, VDC_A_SELECT) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x00c0)) &&
           emit_out_h(rom, at += 4U, 1U, VDC_A_DATA) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x0002)) &&
           emit_out_h(rom, at += 4U, 1U, VDC_A_SELECT) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x1111)) &&
           emit_out_h(rom, at += 4U, 1U, VDC_A_DATA) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x2222)) &&
           emit_out_h(rom, at += 4U, 1U, VDC_A_DATA) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x0005)) &&
           emit_out_h(rom, at += 4U, 1U, VDC_B_SELECT) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x00c0)) &&
           emit_out_h(rom, at += 4U, 1U, VDC_B_DATA) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x0002)) &&
           emit_out_h(rom, at += 4U, 1U, VDC_B_SELECT) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x1111)) &&
           emit_out_h(rom, at += 4U, 1U, VDC_B_DATA) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x0000)) &&
           emit_out_h(rom, at += 4U, 1U, VCE_SELECT) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x0300)) &&
           emit_out_h(rom, at += 4U, 1U, VCE_DATA) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x40)) &&
           emit_out_h(rom, at += 4U, 1U, UINT32_C(0x0600)) &&
           emit_jr_self(rom, at += 4U);
}

static bool observation_is_clear(const struct pcfx_video_observation *observed)
{
    struct pcfx_video_observation zero;
    memset(&zero, 0, sizeof(zero));
    return memcmp(observed, &zero, sizeof(zero)) == 0;
}

/* Steps with the probe's attempt bookkeeping until the frame latches or the
 * budget runs out. Returns the attempts used. */
static unsigned run_frame(struct pcfx_machine *machine, unsigned budget)
{
    unsigned attempts = 0U;
    while (attempts < budget) {
        machine->video_observation.attempt = attempts + 1U;
        ++attempts;
        if (pcfx_machine_step(machine) != PCFX_STEP_OK ||
            machine->video_observation.nonuniform_seen) {
            break;
        }
    }
    return attempts;
}

static void test_reset_clears_observation(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = rom != NULL && machine != NULL &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE) &&
                  !machine->video_observation.enabled &&
                  observation_is_clear(&machine->video_observation);
    report_test("cold reset clears and disables the observation block", passed,
                NULL);
    free(machine);
    free(rom);
}

static void test_disabled_path_is_invisible(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = rom != NULL && machine != NULL &&
                  build_disabled_path(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    unsigned attempts = 0U;
    if (passed) {
        /* Observation stays disabled: every seam write must leave no trace. */
        for (attempts = 0U; attempts < FRAME_BUDGET; ++attempts) {
            if (pcfx_machine_step(machine) != PCFX_STEP_OK) {
                passed = false;
                break;
            }
        }
        passed = passed && observation_is_clear(&machine->video_observation);
    }
    report_test("disabled observation records nothing from VDC, VCE or KING",
                passed, NULL);
    free(machine);
    free(rom);
}

static void test_vdc_a_latches_enable_and_frame(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct pcfx_video_observation *observed =
        machine == NULL ? NULL : &machine->video_observation;
    bool passed = rom != NULL && machine != NULL &&
                  build_vdc(rom, VDC_A_SELECT, VDC_A_DATA) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        observed->enabled = true;
        (void)run_frame(machine, FRAME_BUDGET);
        passed = observed->enable_seen && observed->enable_attempt == 5U &&
                 observed->enable_pc == WITNESS_PC + 12U &&
                 observed->enable_layers == PCFX_OBSERVE_VDC_A &&
                 observed->vdc_enabled[0] &&
                 observed->nonuniform_seen &&
                 (observed->nonuniform_layers & PCFX_OBSERVE_VDC_A) != 0U &&
                 observed->nonuniform_attempt > observed->enable_attempt &&
                 observed->nonuniform_pc == WITNESS_PC + 40U;
    }
    report_test("VDC-A enable and first non-uniform frame carry attempt and PC",
                passed, NULL);
    free(machine);
    free(rom);
}

static void test_vdc_b_and_second_reset(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct pcfx_video_observation *observed =
        machine == NULL ? NULL : &machine->video_observation;
    bool passed = rom != NULL && machine != NULL &&
                  build_vdc(rom, VDC_B_SELECT, VDC_B_DATA) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        observed->enabled = true;
        (void)run_frame(machine, FRAME_BUDGET);
        passed = observed->enable_seen &&
                 observed->enable_layers == PCFX_OBSERVE_VDC_B &&
                 observed->vdc_enabled[1] &&
                 observed->nonuniform_seen &&
                 (observed->nonuniform_layers & PCFX_OBSERVE_VDC_B) != 0U;
    }
    report_test("VDC-B control bits latch the vdc-b layer", passed, NULL);

    passed = passed &&
             pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE) &&
             !observed->enabled && observation_is_clear(observed);
    report_test("a second cold reset clears the observation block", passed,
                NULL);
    free(machine);
    free(rom);
}

static void test_vce_composition_and_uniform_content(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct pcfx_video_observation *observed =
        machine == NULL ? NULL : &machine->video_observation;
    bool passed = rom != NULL && machine != NULL &&
                  build_vce_and_uniform(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        observed->enabled = true;
        (void)run_frame(machine, FRAME_BUDGET);
        passed = observed->vce_vdc_bg_enable &&
                 observed->vce_vdc_spr_enable &&
                 !observed->rainbow_layer_enable;
    }
    report_test("VCE picture-mode bits 8 and 9 fill the composition booleans",
                passed, NULL);

    passed = passed && !observed->nonuniform_seen &&
             !observed->enable_seen && observed->vdc_nonzero[0] == 2U &&
             observed->vdc_distinct[0] == 0U;
    report_test("identical retained halfwords never latch a non-uniform frame",
                passed, NULL);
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
    test_reset_clears_observation();
    test_disabled_path_is_invisible();
    test_vdc_a_latches_enable_and_frame();
    test_vdc_b_and_second_reset();
    test_vce_composition_and_uniform_content();
    if (!quiet) {
        printf("1..%u\n", test_number);
    }
    /* A run that checked nothing has not passed. */
    return failures == 0 && test_number != 0U ? EXIT_SUCCESS
                                             : EXIT_FAILURE;
}
