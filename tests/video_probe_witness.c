/* Authored VDC/VCE observation witness: pins the derived observation block's
 * reset, gating and first-event contract without the real firmware. */
#include "pcfx_machine.h"

#include <inttypes.h>
#include <stddef.h>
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
#define KING_SELECT UINT32_C(0x0600)
#define KING_DATA UINT32_C(0x0604)
#define KING_DATA_HIGH UINT32_C(0x0606)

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

/* MOVEA imm16, r0, r1 then OUT.H r1, port; advances *at by 8. */
static bool emit_write(uint8_t *rom,
                       uint32_t *at,
                       uint32_t port,
                       uint16_t value)
{
    if (!emit_movea(rom, *at, 1U, value) ||
        !emit_out_h(rom, *at + 4U, 1U, port)) {
        return false;
    }
    *at += 8U;
    return true;
}

/* Two distinct halfwords at the BG window base, the retained BAT/CG bases for
 * one BG, and that BG enabled through VCE picture mode. second == first makes
 * an identical-content control. */
static bool build_bg(uint8_t *rom, unsigned index, uint16_t second)
{
    uint32_t at = WITNESS_PC;
    uint16_t bat =
        index < 3U ? (uint16_t)(0x20U + index * 4U) : UINT16_C(0x2a);
    uint16_t cg = (uint16_t)(bat + 1U);
    uint16_t enable = (uint16_t)(0x0400U << index);
    /* Bases are retained at 1024 halfwords (2 KiB) per register unit. */
    uint16_t base = index == 3U ? UINT16_C(1) : UINT16_C(0);
    uint16_t address = (uint16_t)(base * 1024U);

    return emit_reset_jump(rom) &&
           emit_write(rom, &at, KING_SELECT, 0x000dU) &&
           emit_write(rom, &at, KING_DATA, address) &&
           emit_write(rom, &at, KING_DATA_HIGH, 0x0004U) &&
           emit_write(rom, &at, KING_SELECT, 0x000eU) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(0x1111)) &&
           emit_write(rom, &at, KING_DATA, second) &&
           emit_write(rom, &at, KING_SELECT, bat) &&
           emit_write(rom, &at, KING_DATA, base) &&
           emit_write(rom, &at, KING_SELECT, cg) &&
           emit_write(rom, &at, KING_DATA, base) &&
           emit_write(rom, &at, VCE_SELECT, 0x0000U) &&
           emit_write(rom, &at, VCE_DATA, enable) &&
           emit_jr_self(rom, at);
}

/* Two distinct halfwords in the base-0 window and two identical halfwords in
 * the base-1 window. The main BG0 bases (0x20/0x21) are written first, then the
 * sub bases (0x22/0x23) point at base 1. The renderer draws the main window, so
 * the observed counts must stay the base-0 window's. */
static bool build_bg_main_then_sub(uint8_t *rom)
{
    uint32_t at = WITNESS_PC;
    return emit_reset_jump(rom) &&
           emit_write(rom, &at, KING_SELECT, 0x000dU) &&
           emit_write(rom, &at, KING_DATA, 0x0000U) &&
           emit_write(rom, &at, KING_DATA_HIGH, 0x0004U) &&
           emit_write(rom, &at, KING_SELECT, 0x000eU) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(0x1111)) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(0x2222)) &&
           emit_write(rom, &at, KING_SELECT, 0x000dU) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(0x0400)) &&
           emit_write(rom, &at, KING_DATA_HIGH, 0x0004U) &&
           emit_write(rom, &at, KING_SELECT, 0x000eU) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(0x3333)) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(0x3333)) &&
           emit_write(rom, &at, KING_SELECT, 0x0020U) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(0)) &&
           emit_write(rom, &at, KING_SELECT, 0x0021U) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(0)) &&
           emit_write(rom, &at, KING_SELECT, 0x0022U) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(1)) &&
           emit_write(rom, &at, KING_SELECT, 0x0023U) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(1)) &&
           emit_write(rom, &at, VCE_SELECT, 0x0000U) &&
           emit_write(rom, &at, VCE_DATA, UINT16_C(0x0400)) &&
           emit_jr_self(rom, at);
}

/* Two distinct halfwords in both the base-0 window and the base-1 window,
 * but only the BAT base of BG3 written. The unwritten CG base must not be
 * scanned as an extra default-0 window. */
static bool build_bg_bat_only(uint8_t *rom)
{
    uint32_t at = WITNESS_PC;
    return emit_reset_jump(rom) &&
           emit_write(rom, &at, KING_SELECT, 0x000dU) &&
           emit_write(rom, &at, KING_DATA, 0x0000U) &&
           emit_write(rom, &at, KING_DATA_HIGH, 0x0004U) &&
           emit_write(rom, &at, KING_SELECT, 0x000eU) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(0x3333)) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(0x4444)) &&
           emit_write(rom, &at, KING_SELECT, 0x000dU) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(0x0400)) &&
           emit_write(rom, &at, KING_DATA_HIGH, 0x0004U) &&
           emit_write(rom, &at, KING_SELECT, 0x000eU) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(0x1111)) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(0x2222)) &&
           emit_write(rom, &at, KING_SELECT, 0x002aU) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(1)) &&
           emit_write(rom, &at, VCE_SELECT, 0x0000U) &&
           emit_write(rom, &at, VCE_DATA, UINT16_C(0x2000)) &&
           emit_jr_self(rom, at);
}

/* Two distinct halfwords at the default base-0 window, with no BG base
 * register written at all: the BG the hardware would display from offset 0
 * must still be sampled. */
static bool build_bg_default_base(uint8_t *rom)
{
    uint32_t at = WITNESS_PC;
    return emit_reset_jump(rom) &&
           emit_write(rom, &at, KING_SELECT, 0x000dU) &&
           emit_write(rom, &at, KING_DATA, 0x0000U) &&
           emit_write(rom, &at, KING_DATA_HIGH, 0x0004U) &&
           emit_write(rom, &at, KING_SELECT, 0x000eU) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(0x1111)) &&
           emit_write(rom, &at, KING_DATA, UINT16_C(0x2222)) &&
           emit_write(rom, &at, VCE_SELECT, 0x0000U) &&
           emit_write(rom, &at, VCE_DATA, UINT16_C(0x0400)) &&
           emit_jr_self(rom, at);
}

/* Two distinct KING halfwords, then either RAINBOW enable alone or together. */
static bool build_rainbow(uint8_t *rom, bool transfer, bool layer)
{
    uint32_t at = WITNESS_PC;

    if (!emit_reset_jump(rom) ||
        !emit_write(rom, &at, KING_SELECT, 0x000dU) ||
        !emit_write(rom, &at, KING_DATA, 0x0000U) ||
        !emit_write(rom, &at, KING_DATA_HIGH, 0x0004U) ||
        !emit_write(rom, &at, KING_SELECT, 0x000eU) ||
        !emit_write(rom, &at, KING_DATA, UINT16_C(0x1111)) ||
        !emit_write(rom, &at, KING_DATA, UINT16_C(0x2222))) {
        return false;
    }
    if (transfer &&
        (!emit_write(rom, &at, KING_SELECT, 0x0040U) ||
         !emit_write(rom, &at, KING_DATA, 0x0001U))) {
        return false;
    }
    return emit_write(rom, &at, VCE_SELECT, 0x0000U) &&
           emit_write(rom, &at, VCE_DATA,
                      layer ? UINT16_C(0x4000) : UINT16_C(0x0000)) &&
           emit_jr_self(rom, at);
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
           emit_jr_self(rom, at + 4U);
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
           emit_jr_self(rom, at + 4U);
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
           emit_out_h(rom, at += 4U, 1U, KING_SELECT) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(1)) &&
           emit_out_h(rom, at += 4U, 1U, KING_DATA) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x0d)) &&
           emit_out_h(rom, at += 4U, 1U, KING_SELECT) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0)) &&
           emit_out_h(rom, at += 4U, 1U, KING_DATA) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(4)) &&
           emit_out_h(rom, at += 4U, 1U, KING_DATA_HIGH) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x0e)) &&
           emit_out_h(rom, at += 4U, 1U, KING_SELECT) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x1111)) &&
           emit_out_h(rom, at += 4U, 1U, KING_DATA) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0x20)) &&
           emit_out_h(rom, at += 4U, 1U, KING_SELECT) &&
           emit_movea(rom, at += 4U, 1U, UINT16_C(0)) &&
           emit_out_h(rom, at += 4U, 1U, KING_DATA) &&
           emit_jr_self(rom, at + 4U);
}

static bool observation_is_clear(const struct pcfx_video_observation *observed)
{
    struct pcfx_video_observation zero;
    memset(&zero, 0, sizeof(zero));
    return memcmp(observed, &zero, sizeof(zero)) == 0;
}

/* Every guest-visible field and byte except the observation block itself. A
 * reset zeroes the whole machine, so struct padding compares equal too. The
 * observation block is the only state the two runs are meant to differ in;
 * everything before and after it must be byte-identical. */
static bool guest_state_matches(const struct pcfx_machine *a,
                                const struct pcfx_machine *b)
{
    const size_t observation = offsetof(struct pcfx_machine,
                                        video_observation);
    const size_t observation_size = sizeof(struct pcfx_video_observation);
    const unsigned char *a_bytes = (const unsigned char *)a;
    const unsigned char *b_bytes = (const unsigned char *)b;

    return memcmp(a_bytes, b_bytes, observation) == 0 &&
           memcmp(a_bytes + observation + observation_size,
                  b_bytes + observation + observation_size,
                  sizeof(struct pcfx_machine) - observation -
                      observation_size) == 0;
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

static void test_enabled_path_is_guest_invisible(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *baseline = new_machine();
    struct pcfx_machine *observed = new_machine();
    bool passed = rom != NULL && baseline != NULL && observed != NULL &&
                  build_disabled_path(rom) &&
                  pcfx_machine_reset(baseline, rom, PCFX_ROM_SIZE) &&
                  pcfx_machine_reset(observed, rom, PCFX_ROM_SIZE);
    if (passed) {
        /* The same program twice: observation disabled, then enabled. */
        observed->video_observation.enabled = true;
        for (unsigned attempts = 0U; attempts < FRAME_BUDGET; ++attempts) {
            observed->video_observation.attempt = attempts + 1U;
            if (pcfx_machine_step(baseline) != PCFX_STEP_OK ||
                pcfx_machine_step(observed) != PCFX_STEP_OK) {
                passed = false;
                break;
            }
        }
        /* The control is vacuous if the enabled path never observed. */
        passed = passed && observed->video_observation.enable_seen &&
                 guest_state_matches(baseline, observed);
    }
    report_test("enabling observation leaves guest-visible state identical",
                passed, NULL);
    free(observed);
    free(baseline);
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

static void test_bg_window_and_enable(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct pcfx_video_observation *observed =
        machine == NULL ? NULL : &machine->video_observation;
    bool passed = rom != NULL && machine != NULL &&
                  build_bg(rom, 0U, UINT16_C(0x2222)) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        observed->enabled = true;
        (void)run_frame(machine, FRAME_BUDGET);
        passed = observed->enable_seen &&
                 observed->enable_layers == PCFX_OBSERVE_BG0 &&
                 observed->bg_enabled[0] &&
                 observed->king_bg_bat_seen[0] &&
                 observed->king_bg_cg_seen[0] &&
                 observed->bg_nonzero[0] == 2U &&
                 observed->bg_distinct[0] == 1U &&
                 observed->nonuniform_seen &&
                 (observed->nonuniform_layers & PCFX_OBSERVE_BG0) != 0U &&
                 observed->nonuniform_attempt > observed->enable_attempt;
    }
    report_test("VCE bits 10-13 and a retained KING window latch bg0", passed,
                NULL);
    free(machine);
    free(rom);
}

static void test_bg0_sub_base_keeps_main_window(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct pcfx_video_observation *observed =
        machine == NULL ? NULL : &machine->video_observation;
    bool passed = rom != NULL && machine != NULL &&
                  build_bg_main_then_sub(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        observed->enabled = true;
        (void)run_frame(machine, FRAME_BUDGET);
        /* Only the main base-0 window counts: 2/1. The sub bases are retained
         * at 1024 but must not redirect the scan. */
        passed = observed->bg_enabled[0] &&
                 observed->king_bg_bat_seen[0] &&
                 observed->king_bg_cg_seen[0] &&
                 observed->king_bg_bat[0] == 0U &&
                 observed->king_bg_cg[0] == 0U &&
                 observed->king_bg_sub_bat_seen &&
                 observed->king_bg_sub_cg_seen &&
                 observed->king_bg_sub_bat == UINT32_C(1024) &&
                 observed->king_bg_sub_cg == UINT32_C(1024) &&
                 observed->bg_nonzero[0] == 2U &&
                 observed->bg_distinct[0] == 1U;
    }
    report_test("a BG0 sub-base write leaves the observed main window intact",
                passed, NULL);
    free(machine);
    free(rom);
}

static void test_bg3_window_and_second_reset(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct pcfx_video_observation *observed =
        machine == NULL ? NULL : &machine->video_observation;
    bool passed = rom != NULL && machine != NULL &&
                  build_bg(rom, 3U, UINT16_C(0x2222)) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        observed->enabled = true;
        (void)run_frame(machine, FRAME_BUDGET);
        passed = observed->enable_seen &&
                 observed->enable_layers == PCFX_OBSERVE_BG3 &&
                 observed->bg_enabled[3] &&
                 observed->king_bg_bat_seen[3] &&
                 observed->king_bg_cg_seen[3] &&
                 observed->bg_nonzero[3] == 2U &&
                 observed->bg_distinct[3] == 1U &&
                 observed->nonuniform_seen &&
                 (observed->nonuniform_layers & PCFX_OBSERVE_BG3) != 0U;
    }
    report_test("the bg3 budget of VCE bits 10-13 and a distinct window latch "
                "bg3", passed, NULL);

    passed = passed &&
             pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE) &&
             !observed->enabled && observation_is_clear(observed);
    report_test("a second cold reset clears the KING and BG observation",
                passed, NULL);
    free(machine);
    free(rom);
}

static void test_rainbow_booleans_and_counts(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct pcfx_video_observation *observed =
        machine == NULL ? NULL : &machine->video_observation;
    bool passed = rom != NULL && machine != NULL &&
                  build_rainbow(rom, true, true) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        observed->enabled = true;
        (void)run_frame(machine, FRAME_BUDGET);
        passed = observed->enable_seen &&
                 observed->enable_layers == PCFX_OBSERVE_RAINBOW &&
                 observed->rainbow_transfer_enable &&
                 observed->rainbow_layer_enable &&
                 observed->rainbow_counts_valid &&
                 observed->rainbow_nonzero == 2U &&
                 observed->rainbow_distinct == 1U &&
                 observed->nonuniform_seen &&
                 (observed->nonuniform_layers & PCFX_OBSERVE_RAINBOW) != 0U;
    }
    report_test("VCE bit 14 with the KING 0x40 transfer bit latches rainbow",
                passed, NULL);
    free(machine);
    free(rom);
}

static void test_rainbow_requires_both_enables(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct pcfx_video_observation *observed =
        machine == NULL ? NULL : &machine->video_observation;
    bool passed = rom != NULL && machine != NULL &&
                  build_rainbow(rom, true, false) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        observed->enabled = true;
        (void)run_frame(machine, FRAME_BUDGET);
        passed = observed->rainbow_transfer_enable &&
                 !observed->rainbow_layer_enable && !observed->enable_seen &&
                 !observed->nonuniform_seen &&
                 (observed->nonuniform_layers & PCFX_OBSERVE_RAINBOW) == 0U;
    }
    report_test("the transfer enable alone never attributes rainbow", passed,
                NULL);

    passed = rom != NULL && machine != NULL &&
             build_rainbow(rom, false, true) &&
             pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        observed->enabled = true;
        (void)run_frame(machine, FRAME_BUDGET);
        passed = !observed->rainbow_transfer_enable &&
                 observed->rainbow_layer_enable && !observed->enable_seen &&
                 !observed->nonuniform_seen &&
                 (observed->nonuniform_layers & PCFX_OBSERVE_RAINBOW) == 0U;
    }
    report_test("the VCE layer enable alone never attributes rainbow", passed,
                NULL);
    free(machine);
    free(rom);
}

static void test_bg_identical_content_is_enabled_but_empty(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct pcfx_video_observation *observed =
        machine == NULL ? NULL : &machine->video_observation;
    bool passed = rom != NULL && machine != NULL &&
                  build_bg(rom, 0U, UINT16_C(0x1111)) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        observed->enabled = true;
        (void)run_frame(machine, FRAME_BUDGET);
        passed = observed->enable_seen &&
                 observed->enable_layers == PCFX_OBSERVE_BG0 &&
                 observed->bg_nonzero[0] == 2U &&
                 observed->bg_distinct[0] == 0U &&
                 !observed->nonuniform_seen;
    }
    report_test("an enabled bg0 with identical content never latches a frame",
                passed, NULL);
    free(machine);
    free(rom);
}

static void test_bg_only_written_base_is_scanned(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct pcfx_video_observation *observed =
        machine == NULL ? NULL : &machine->video_observation;
    bool passed = rom != NULL && machine != NULL &&
                  build_bg_bat_only(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        observed->enabled = true;
        (void)run_frame(machine, FRAME_BUDGET);
        /* Only the base-1 BAT window counts: 2/1, not the base-0 window too. */
        passed = observed->bg_enabled[3] &&
                 observed->king_bg_bat_seen[3] &&
                 !observed->king_bg_cg_seen[3] &&
                 observed->bg_nonzero[3] == 2U &&
                 observed->bg_distinct[3] == 1U &&
                 observed->nonuniform_seen &&
                 (observed->nonuniform_layers & PCFX_OBSERVE_BG3) != 0U;
    }
    report_test("an unwritten CG base is not scanned as a default-0 window",
                passed, NULL);
    free(machine);
    free(rom);
}

static void test_bg_default_base_is_sampled(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct pcfx_video_observation *observed =
        machine == NULL ? NULL : &machine->video_observation;
    bool passed = rom != NULL && machine != NULL &&
                  build_bg_default_base(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        observed->enabled = true;
        (void)run_frame(machine, FRAME_BUDGET);
        passed = observed->bg_enabled[0] &&
                 !observed->king_bg_bat_seen[0] &&
                 !observed->king_bg_cg_seen[0] &&
                 observed->bg_nonzero[0] == 2U &&
                 observed->bg_distinct[0] == 1U &&
                 observed->nonuniform_seen &&
                 (observed->nonuniform_layers & PCFX_OBSERVE_BG0) != 0U;
    }
    report_test("a BG relying on the default base is sampled, not skipped",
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
    test_enabled_path_is_guest_invisible();
    test_vdc_a_latches_enable_and_frame();
    test_vdc_b_and_second_reset();
    test_vce_composition_and_uniform_content();
    test_bg_window_and_enable();
    test_bg0_sub_base_keeps_main_window();
    test_bg3_window_and_second_reset();
    test_rainbow_booleans_and_counts();
    test_rainbow_requires_both_enables();
    test_bg_identical_content_is_enabled_but_empty();
    test_bg_only_written_base_is_scanned();
    test_bg_default_base_is_sampled();
    if (!quiet) {
        printf("1..%u\n", test_number);
    }
    /* A run that checked nothing has not passed. */
    return failures == 0 && test_number != 0U ? EXIT_SUCCESS
                                             : EXIT_FAILURE;
}
