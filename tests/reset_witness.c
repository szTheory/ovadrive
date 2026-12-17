#include "pcfx_machine.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MARKER_ADDRESS UINT32_C(0x00008000)
#define EXPECTED_MARKER UINT32_C(0x1233ffff)
#define ATTEMPT_LIMIT 16U
#define WITNESS_PC UINT32_C(0xffffff00)

enum outcome {
    OUTCOME_SUCCESS,
    OUTCOME_WRONG_RESULT,
    OUTCOME_BUDGET_EXHAUSTED,
    OUTCOME_GUEST_STOP,
    OUTCOME_REJECTED_ADMISSION
};

struct witness_result {
    enum outcome outcome;
    enum pcfx_fault_cause cause;
    uint32_t pc;
    bool has_address;
    uint32_t address;
    unsigned attempts;
    uint32_t marker;
};

struct store_boundary {
    uint32_t address;
    bool accepted;
    uint32_t aligned;
};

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

static bool emit_jr(uint8_t *rom, uint32_t address, uint32_t displacement)
{
    uint16_t first =
        (uint16_t)(UINT16_C(0xa800) |
                   (uint16_t)((displacement >> 16) & UINT32_C(0x03ff)));
    uint16_t second = (uint16_t)(displacement & UINT32_C(0x0000ffff));
    return emit_instruction(rom, address, first, second);
}

static bool build_witness(uint8_t *rom, uint16_t movea_immediate)
{
    /* JR -0xf0 at reset: 0xabff / 0xff10 in little-endian halfwords. */
    return emit_instruction(rom, PCFX_RESET_PC,
                            UINT16_C(0xabff), UINT16_C(0xff10)) &&
           emit_instruction(rom, WITNESS_PC,
                            imm_opcode(UINT16_C(0x2f), 0U, 1U),
                            UINT16_C(0x1234)) &&
           emit_instruction(rom, WITNESS_PC + 4U,
                            imm_opcode(UINT16_C(0x28), 1U, 1U),
                            movea_immediate) &&
           emit_instruction(rom, WITNESS_PC + 8U,
                            imm_opcode(UINT16_C(0x2f), 0U, 2U),
                            UINT16_C(0x0001)) &&
           emit_instruction(rom, WITNESS_PC + 12U,
                            imm_opcode(UINT16_C(0x28), 2U, 2U),
                            UINT16_C(0x8007)) &&
           emit_instruction(rom, WITNESS_PC + 16U,
                            imm_opcode(UINT16_C(0x37), 2U, 1U),
                            UINT16_C(0xfffa)) &&
           emit_instruction(rom, WITNESS_PC + 20U,
                            UINT16_C(0xa800), UINT16_C(0x0000));
}

static const char *outcome_name(enum outcome outcome)
{
    switch (outcome) {
    case OUTCOME_SUCCESS: return "success";
    case OUTCOME_WRONG_RESULT: return "wrong-result";
    case OUTCOME_BUDGET_EXHAUSTED: return "budget-exhausted";
    case OUTCOME_GUEST_STOP: return "guest-stop";
    case OUTCOME_REJECTED_ADMISSION: return "rejected-admission";
    }
    return "invalid";
}

static const char *fault_name(enum pcfx_fault_cause cause)
{
    switch (cause) {
    case PCFX_FAULT_NONE: return "none";
    case PCFX_FAULT_UNALIGNED_FETCH: return "unaligned-fetch";
    case PCFX_FAULT_UNMAPPED_FETCH: return "unmapped-fetch";
    case PCFX_FAULT_UNSUPPORTED_OPCODE: return "unsupported-opcode";
    case PCFX_FAULT_UNMAPPED_STORE: return "unmapped-store";
    case PCFX_FAULT_ZERO_DIVIDE: return "zero-divide";
    case PCFX_FAULT_UNMAPPED_LOAD: return "unmapped-load";
    case PCFX_FAULT_UNMAPPED_IO: return "unmapped-io";
    case PCFX_FAULT_HALT_WITHOUT_WAKE: return "halt-no-wake";
    }
    return "invalid";
}

static void describe_result(char *detail,
                            size_t detail_size,
                            const struct witness_result *result)
{
    if (result->has_address) {
        (void)snprintf(detail, detail_size,
                       "outcome=%s fault=%s pc=0x%08" PRIx32
                       " address=0x%08" PRIx32
                       " attempts=%u marker=0x%08" PRIx32,
                       outcome_name(result->outcome), fault_name(result->cause),
                       result->pc, result->address, result->attempts,
                       result->marker);
    } else {
        (void)snprintf(detail, detail_size,
                       "outcome=%s fault=%s pc=0x%08" PRIx32
                       " attempts=%u marker=0x%08" PRIx32,
                       outcome_name(result->outcome), fault_name(result->cause),
                       result->pc, result->attempts, result->marker);
    }
}

static struct witness_result run_witness(struct pcfx_machine *machine,
                                         const uint8_t *rom,
                                         size_t rom_size,
                                         unsigned budget)
{
    struct witness_result result = {OUTCOME_REJECTED_ADMISSION,
                                    PCFX_FAULT_NONE,
                                    machine == NULL ? 0U : machine->pc,
                                    false, 0U, 0U, 0U};
    if (machine != NULL) {
        (void)pcfx_machine_read_ram_word(machine, MARKER_ADDRESS,
                                         &result.marker);
    }
    if (!pcfx_machine_reset(machine, rom, rom_size)) {
        return result;
    }
    result.outcome = OUTCOME_BUDGET_EXHAUSTED;
    result.marker = 0U;
    result.pc = machine->pc;
    while (result.attempts < budget) {
        uint32_t pc_before = machine->pc;
        uint32_t marker = 0U;
        ++result.attempts;
        if (pcfx_machine_step(machine) != PCFX_STEP_OK) {
            result.outcome = OUTCOME_GUEST_STOP;
            result.cause = machine->stop.cause;
            result.pc = machine->stop.pc;
            result.has_address = machine->stop.has_address;
            result.address = machine->stop.address;
            return result;
        }
        if (pcfx_machine_read_ram_word(machine, MARKER_ADDRESS, &marker) &&
            marker != 0U) {
            result.marker = marker;
            result.pc = pc_before;
            result.outcome = marker == EXPECTED_MARKER ? OUTCOME_SUCCESS
                                                       : OUTCOME_WRONG_RESULT;
            return result;
        }
    }
    result.pc = machine->pc;
    return result;
}

static bool same_result(const struct witness_result *left,
                        const struct witness_result *right)
{
    return left->outcome == right->outcome && left->cause == right->cause &&
           left->pc == right->pc && left->has_address == right->has_address &&
           (!left->has_address || left->address == right->address) &&
           left->attempts == right->attempts && left->marker == right->marker;
}

static bool same_stop(const struct pcfx_stop *left,
                      const struct pcfx_stop *right)
{
    return left->cause == right->cause && left->pc == right->pc &&
           left->has_address == right->has_address &&
           (!left->has_address || left->address == right->address) &&
           left->has_king_register == right->has_king_register &&
           left->king_register == right->king_register;
}

static bool stop_is_stable(struct pcfx_machine *machine)
{
    struct pcfx_stop before;
    uint32_t registers[32];
    uint32_t pc;
    uint32_t marker_before = 0U;
    uint32_t marker_after = 0U;
    uint8_t *ram_before;
    bool had_marker;
    if (machine == NULL || !machine->stopped) {
        return false;
    }
    before = machine->stop;
    memcpy(registers, machine->gpr, sizeof(registers));
    ram_before = (uint8_t *)malloc(sizeof(machine->ram));
    if (ram_before == NULL) {
        return false;
    }
    memcpy(ram_before, machine->ram, sizeof(machine->ram));
    pc = machine->pc;
    had_marker = pcfx_machine_read_ram_word(machine, MARKER_ADDRESS,
                                            &marker_before);
    if (pcfx_machine_step(machine) != PCFX_STEP_STOPPED) {
        free(ram_before);
        return false;
    }
    {
        bool stable = same_stop(&before, &machine->stop) && machine->pc == pc &&
                      memcmp(registers, machine->gpr, sizeof(registers)) == 0 &&
                      memcmp(ram_before, machine->ram,
                             sizeof(machine->ram)) == 0 &&
                      pcfx_machine_read_ram_word(machine, MARKER_ADDRESS,
                                                 &marker_after) == had_marker &&
                      (!had_marker || marker_before == marker_after);
        free(ram_before);
        return stable;
    }
}

static struct witness_result direct_guest_stop(struct pcfx_machine *machine,
                                               const uint8_t *rom,
                                               size_t rom_size,
                                               unsigned budget)
{
    return run_witness(machine, rom, rom_size, budget);
}

static void test_positive_witness(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct witness_result result = {OUTCOME_REJECTED_ADMISSION,
                                    PCFX_FAULT_NONE, 0U, false, 0U, 0U, 0U};
    uint32_t marker = 0U;
    bool ready = rom != NULL && machine != NULL &&
                 build_witness(rom, UINT16_C(0xffff));
    bool passed = ready;
    char detail[224];
    if (ready) {
        result = run_witness(machine, rom, PCFX_ROM_SIZE, ATTEMPT_LIMIT);
        passed = result.outcome == OUTCOME_SUCCESS && result.attempts == 6U &&
                 result.pc == WITNESS_PC + 16U &&
                 result.marker == EXPECTED_MARKER &&
                 pcfx_machine_read_ram_word(machine, MARKER_ADDRESS, &marker) &&
                 marker == EXPECTED_MARKER;
    }
    describe_result(detail, sizeof(detail), &result);
    report_test("authored reset reaches independent RAM marker", passed, detail);
    free(machine);
    free(rom);
}

static void test_wrong_result(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct witness_result result = {OUTCOME_REJECTED_ADMISSION,
                                    PCFX_FAULT_NONE, 0U, false, 0U, 0U, 0U};
    bool ready = rom != NULL && machine != NULL &&
                 build_witness(rom, UINT16_C(0xfffe));
    bool passed = false;
    char detail[224];
    if (ready) {
        result = run_witness(machine, rom, PCFX_ROM_SIZE, ATTEMPT_LIMIT);
        passed = result.outcome == OUTCOME_WRONG_RESULT &&
                 result.marker == UINT32_C(0x1233fffe) &&
                 result.pc == WITNESS_PC + 16U && result.attempts == 6U;
    }
    describe_result(detail, sizeof(detail), &result);
    report_test("single operand mutation yields wrong-result", passed, detail);
    free(machine);
    free(rom);
}

static void test_loop_budget(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct witness_result result = {OUTCOME_REJECTED_ADMISSION,
                                    PCFX_FAULT_NONE, 0U, false, 0U, 0U, 0U};
    bool ready = rom != NULL && machine != NULL &&
                 build_witness(rom, UINT16_C(0xffff)) &&
                 emit_instruction(rom, WITNESS_PC,
                                  UINT16_C(0xa800), UINT16_C(0x0000));
    bool passed = false;
    char detail[224];
    if (ready) {
        result = run_witness(machine, rom, PCFX_ROM_SIZE, ATTEMPT_LIMIT);
        passed = result.outcome == OUTCOME_BUDGET_EXHAUSTED &&
                 result.attempts == ATTEMPT_LIMIT && result.marker == 0U &&
                 result.pc == WITNESS_PC;
    }
    describe_result(detail, sizeof(detail), &result);
    report_test("loop-only guest exhausts exact budget", passed, detail);
    free(machine);
    free(rom);
}

static void test_zero_budget(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct witness_result result = {OUTCOME_REJECTED_ADMISSION,
                                    PCFX_FAULT_NONE, 0U, false, 0U, 0U, 0U};
    bool ready = rom != NULL && machine != NULL &&
                 build_witness(rom, UINT16_C(0xffff));
    bool passed = false;
    char detail[224];
    if (ready) {
        result = run_witness(machine, rom, PCFX_ROM_SIZE, 0U);
        passed = result.outcome == OUTCOME_BUDGET_EXHAUSTED &&
                 result.attempts == 0U && result.pc == PCFX_RESET_PC &&
                 !machine->stopped;
    }
    describe_result(detail, sizeof(detail), &result);
    report_test("zero budget performs no fetch", passed, detail);
    free(machine);
    free(rom);
}

static void test_unsupported_opcode_at_budget_edge(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct witness_result result = {OUTCOME_REJECTED_ADMISSION,
                                    PCFX_FAULT_NONE, 0U, false, 0U, 0U, 0U};
    struct pcfx_stop first_stop;
    struct pcfx_stop later_stop;
    uint32_t pc_after;
    bool ready = rom != NULL && machine != NULL &&
                 emit_halfword(rom, PCFX_RESET_PC, UINT16_C(0x6c00));
    bool passed = false;
    char detail[224];
    if (ready) {
        result = direct_guest_stop(machine, rom, PCFX_ROM_SIZE, 1U);
        first_stop = machine->stop;
        pc_after = machine->pc;
        (void)pcfx_machine_step(machine);
        later_stop = machine->stop;
        passed = result.outcome == OUTCOME_GUEST_STOP &&
                 result.cause == PCFX_FAULT_UNSUPPORTED_OPCODE &&
                 result.pc == PCFX_RESET_PC && result.attempts == 1U &&
                 result.has_address && result.address == PCFX_RESET_PC &&
                 machine->pc == pc_after &&
                 same_stop(&first_stop, &later_stop) &&
                 stop_is_stable(machine);
    }
    describe_result(detail, sizeof(detail), &result);
    report_test("unsupported opcode latches first stop at budget edge",
                passed, detail);
    free(machine);
    free(rom);
}

static void test_unmapped_fetch(void)
{
    const uint32_t target = UINT32_C(0x00200000);
    const uint32_t displacement = target - PCFX_RESET_PC;
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct witness_result result = {OUTCOME_REJECTED_ADMISSION,
                                    PCFX_FAULT_NONE, 0U, false, 0U, 0U, 0U};
    bool ready = rom != NULL && machine != NULL &&
                 emit_jr(rom, PCFX_RESET_PC, displacement);
    bool passed = false;
    char detail[224];
    if (ready) {
        result = direct_guest_stop(machine, rom, PCFX_ROM_SIZE, 2U);
        passed = result.outcome == OUTCOME_GUEST_STOP &&
                 result.cause == PCFX_FAULT_UNMAPPED_FETCH &&
                 result.pc == target && result.has_address &&
                 result.address == target && result.attempts == 2U &&
                 stop_is_stable(machine);
    }
    describe_result(detail, sizeof(detail), &result);
    report_test("branch into unmapped bus range stops on second attempt",
                passed, detail);
    free(machine);
    free(rom);
}

static void test_top_of_rom_extended_fetch(void)
{
    const uint32_t target = UINT32_C(0xfffffffe);
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct witness_result result = {OUTCOME_REJECTED_ADMISSION,
                                    PCFX_FAULT_NONE, 0U, false, 0U, 0U, 0U};
    bool ready = rom != NULL && machine != NULL &&
                 emit_jr(rom, PCFX_RESET_PC, UINT32_C(0x0000000e)) &&
                 emit_halfword(rom, target, imm_opcode(UINT16_C(0x2f), 0U, 1U));
    bool passed = false;
    char detail[224];
    if (ready) {
        result = direct_guest_stop(machine, rom, PCFX_ROM_SIZE, 2U);
        passed = result.outcome == OUTCOME_GUEST_STOP &&
                 result.cause == PCFX_FAULT_UNMAPPED_FETCH &&
                 result.pc == target && result.has_address &&
                 result.address == target && result.attempts == 2U &&
                 machine->pc == target && machine->gpr[1] == 0U &&
                 stop_is_stable(machine);
    }
    describe_result(detail, sizeof(detail), &result);
    report_test("extended fetch at top of ROM stops before wraparound",
                passed, detail);
    free(machine);
    free(rom);
}

static void test_odd_fetch(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = false;
    char detail[224];
    if (rom != NULL && machine != NULL &&
        pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE)) {
        machine->pc = UINT32_C(0xffffff01);
        passed = pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
                 machine->stop.cause == PCFX_FAULT_UNALIGNED_FETCH &&
                 machine->stop.pc == UINT32_C(0xffffff01) &&
                 machine->stop.has_address &&
                 machine->stop.address == UINT32_C(0xffffff01) &&
                 machine->pc == UINT32_C(0xffffff01);
    }
    (void)snprintf(detail, sizeof(detail),
                   "outcome=guest-stop fault=%s pc=0xffffff01 address=0xffffff01 attempts=1 marker=0x00000000",
                   machine == NULL ? "none" : fault_name(machine->stop.cause));
    report_test("odd fetch address stops before reading", passed, detail);
    free(machine);
    free(rom);
}

static void test_store_to_rom(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct witness_result result = {OUTCOME_REJECTED_ADMISSION,
                                    PCFX_FAULT_NONE, 0U, false, 0U, 0U, 0U};
    bool ready = rom != NULL && machine != NULL &&
                 emit_jr(rom, PCFX_RESET_PC, UINT32_C(0x03ffff10)) &&
                 emit_instruction(rom, WITNESS_PC,
                                  imm_opcode(UINT16_C(0x2f), 0U, 3U),
                                  UINT16_C(0xfff0)) &&
                 emit_instruction(rom, WITNESS_PC + 4U,
                                  imm_opcode(UINT16_C(0x37), 3U, 0U),
                                  UINT16_C(0x0000));
    uint32_t gpr_before[32];
    bool passed = false;
    char detail[224];
    if (ready) {
        result = direct_guest_stop(machine, rom, PCFX_ROM_SIZE, 3U);
        memcpy(gpr_before, machine->gpr, sizeof(gpr_before));
        passed = result.outcome == OUTCOME_GUEST_STOP &&
                 result.cause == PCFX_FAULT_UNMAPPED_STORE &&
                 result.pc == WITNESS_PC + 4U && result.has_address &&
                 result.address == PCFX_ROM_BASE && result.attempts == 3U &&
                 machine->pc == result.pc &&
                 memcmp(gpr_before, machine->gpr, sizeof(gpr_before)) == 0 &&
                 rom[0] == 0U &&
                 stop_is_stable(machine);
    }
    describe_result(detail, sizeof(detail), &result);
    report_test("store to ROM faults without changing guest state",
                passed, detail);
    free(machine);
    free(rom);
}

static void test_r0_is_hardwired(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    uint32_t result_word = 0U;
    bool ready = rom != NULL && machine != NULL &&
                 emit_instruction(rom, PCFX_RESET_PC,
                                  UINT16_C(0xabff), UINT16_C(0xff10)) &&
                 emit_instruction(rom, WITNESS_PC,
                                  imm_opcode(UINT16_C(0x2f), 0U, 0U),
                                  UINT16_C(0x1234)) &&
                 emit_instruction(rom, WITNESS_PC + 4U,
                                  imm_opcode(UINT16_C(0x28), 0U, 0U),
                                  UINT16_C(0xffff)) &&
                 emit_instruction(rom, WITNESS_PC + 8U,
                                  imm_opcode(UINT16_C(0x2f), 0U, 5U),
                                  UINT16_C(0x0001)) &&
                 emit_instruction(rom, WITNESS_PC + 12U,
                                  imm_opcode(UINT16_C(0x28), 5U, 5U),
                                  UINT16_C(0x8100)) &&
                 emit_instruction(rom, WITNESS_PC + 16U,
                                  imm_opcode(UINT16_C(0x2f), 0U, 4U),
                                  UINT16_C(0x0000)) &&
                 emit_instruction(rom, WITNESS_PC + 20U,
                                  imm_opcode(UINT16_C(0x28), 0U, 4U),
                                  UINT16_C(0x7fff)) &&
                 emit_instruction(rom, WITNESS_PC + 24U,
                                  imm_opcode(UINT16_C(0x37), 5U, 4U),
                                  UINT16_C(0x0000));
    bool passed = ready;
    char detail[224];
    if (ready) {
        (void)pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
        for (unsigned attempt = 0U; attempt < 8U; ++attempt) {
            if (pcfx_machine_step(machine) != PCFX_STEP_OK) {
                passed = false;
                break;
            }
        }
        passed = passed && machine->gpr[0] == 0U &&
                 pcfx_machine_read_ram_word(machine, UINT32_C(0x8100),
                                            &result_word) &&
                 result_word == UINT32_C(0x00007fff);
    }
    (void)snprintf(detail, sizeof(detail),
                   "outcome=%s pc=0x%08" PRIx32
                   " attempts=8 marker=0x%08" PRIx32,
                   passed ? "success" : "guest-stop", machine == NULL ? 0U : machine->pc,
                   result_word);
    report_test("r0 ignores destination writes and reads as zero", passed, detail);
    free(machine);
    free(rom);
}

static void test_reset_replay_isolation_and_admission(void)
{
    uint8_t *rom = new_rom();
    uint8_t *wrong_rom = new_rom();
    struct pcfx_machine *first = new_machine();
    struct pcfx_machine *second = new_machine();
    struct witness_result initial = {OUTCOME_REJECTED_ADMISSION,
                                     PCFX_FAULT_NONE, 0U, false, 0U, 0U, 0U};
    struct witness_result replay = initial;
    struct witness_result other = initial;
    uint32_t marker = 0U;
    uint32_t first_pc = 0U;
    bool ready = rom != NULL && wrong_rom != NULL && first != NULL &&
                 second != NULL && build_witness(rom, UINT16_C(0xffff)) &&
                 build_witness(wrong_rom, UINT16_C(0xfffe));
    bool passed = false;
    char detail[224];
    if (ready) {
        initial = run_witness(first, rom, PCFX_ROM_SIZE, ATTEMPT_LIMIT);
        first_pc = first->pc;
        if (pcfx_machine_reset(first, rom, PCFX_ROM_SIZE)) {
            uint32_t cleared_marker = UINT32_MAX;
            passed = first->pc == PCFX_RESET_PC &&
                     pcfx_machine_read_ram_word(first, MARKER_ADDRESS,
                                                &cleared_marker) &&
                     cleared_marker == 0U;
        }
        replay = run_witness(first, rom, PCFX_ROM_SIZE, ATTEMPT_LIMIT);
        other = run_witness(second, wrong_rom, PCFX_ROM_SIZE, ATTEMPT_LIMIT);
        passed = passed && initial.outcome == OUTCOME_SUCCESS &&
                 same_result(&initial, &replay) &&
                 other.outcome == OUTCOME_WRONG_RESULT &&
                 first->pc == first_pc &&
                 pcfx_machine_read_ram_word(first, MARKER_ADDRESS, &marker) &&
                 marker == EXPECTED_MARKER;
        if (passed) {
            uint32_t saved_pc = first->pc;
            uint32_t saved_reg = first->gpr[1];
            struct pcfx_stop saved_stop = first->stop;
            passed = !pcfx_machine_reset(first, NULL, PCFX_ROM_SIZE) &&
                     !pcfx_machine_reset(first, rom, PCFX_ROM_SIZE - 1U) &&
                     !pcfx_machine_reset(first, rom, PCFX_ROM_SIZE + 1U) &&
                     first->pc == saved_pc && first->gpr[1] == saved_reg &&
                     same_stop(&saved_stop, &first->stop) &&
                     pcfx_machine_read_ram_word(first, MARKER_ADDRESS, &marker) &&
                     marker == EXPECTED_MARKER;
        }
    }
    describe_result(detail, sizeof(detail), &initial);
    report_test("reset replay is deterministic and instances remain independent",
                passed, detail);
    free(second);
    free(first);
    free(wrong_rom);
    free(rom);
}

static void test_rejected_admission_preserves_active_machine(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct witness_result before = {OUTCOME_REJECTED_ADMISSION,
                                    PCFX_FAULT_NONE, 0U, false, 0U, 0U, 0U};
    struct witness_result rejected = before;
    uint32_t registers[32];
    uint32_t active_pc = 0U;
    uint32_t marker = 0U;
    bool ready = rom != NULL && machine != NULL &&
                 build_witness(rom, UINT16_C(0xffff));
    bool passed = false;
    char detail[224];
    if (ready) {
        before = run_witness(machine, rom, PCFX_ROM_SIZE, ATTEMPT_LIMIT);
        active_pc = machine->pc;
        memcpy(registers, machine->gpr, sizeof(registers));
        rejected = run_witness(machine, rom, PCFX_ROM_SIZE - 1U,
                               ATTEMPT_LIMIT);
        passed = before.outcome == OUTCOME_SUCCESS &&
                 rejected.outcome == OUTCOME_REJECTED_ADMISSION &&
                 rejected.attempts == 0U && rejected.pc == active_pc &&
                 rejected.cause == PCFX_FAULT_NONE &&
                 rejected.marker == EXPECTED_MARKER && machine->pc == active_pc &&
                 memcmp(registers, machine->gpr, sizeof(registers)) == 0 &&
                 pcfx_machine_read_ram_word(machine, MARKER_ADDRESS, &marker) &&
                 marker == EXPECTED_MARKER &&
                 !pcfx_machine_reset(machine, NULL, PCFX_ROM_SIZE) &&
                 machine->pc == active_pc &&
                 pcfx_machine_read_ram_word(machine, MARKER_ADDRESS, &marker) &&
                 marker == EXPECTED_MARKER;
    }
    describe_result(detail, sizeof(detail), &rejected);
    report_test("rejected ROM admission preserves an active instance", passed,
                detail);
    free(machine);
    free(rom);
}

static void test_rom_length_boundaries(void)
{
    static const size_t sizes[] = {
        0U, 1U, PCFX_ROM_SIZE - 1U, PCFX_ROM_SIZE, PCFX_ROM_SIZE + 1U
    };
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = rom != NULL && machine != NULL;
    char detail[224];
    if (passed) {
        passed = build_witness(rom, UINT16_C(0xffff)) &&
                 pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    }
    for (size_t index = 0U; passed && index < sizeof(sizes) / sizeof(sizes[0]);
         ++index) {
        bool accepted = pcfx_machine_reset(machine, rom, sizes[index]);
        passed = accepted == (sizes[index] == PCFX_ROM_SIZE);
        if (sizes[index] == PCFX_ROM_SIZE) {
            passed = passed && accepted && machine->pc == PCFX_RESET_PC;
        }
    }
    (void)snprintf(detail, sizeof(detail),
                   "outcome=%s pc=0x%08" PRIx32 " attempts=0 marker=0x00000000",
                   passed ? "success" : "rejected-admission",
                   machine == NULL ? 0U : machine->pc);
    report_test("ROM admission accepts only exact one-megabyte span",
                passed, detail);
    free(machine);
    free(rom);
}

static void test_bus_region_boundaries(void)
{
    static const struct store_boundary cases[] = {
        {UINT32_C(0x00000000), true, UINT32_C(0x00000000)},
        {UINT32_C(0x00000001), true, UINT32_C(0x00000000)},
        {UINT32_C(0x001ffffb), true, UINT32_C(0x001ffff8)},
        {UINT32_C(0x001ffffc), true, UINT32_C(0x001ffffc)},
        {UINT32_C(0x001fffff), true, UINT32_C(0x001ffffc)},
        {UINT32_C(0x01000000), false, UINT32_C(0x01000000)},
        {UINT32_C(0x01000001), false, UINT32_C(0x01000000)},
        {UINT32_C(0xfff00000), false, UINT32_C(0xfff00000)},
        {UINT32_C(0xfffffffc), false, UINT32_C(0xfffffffc)}
    };
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = rom != NULL && machine != NULL &&
                  emit_instruction(rom, PCFX_RESET_PC,
                                   imm_opcode(UINT16_C(0x37), 1U, 0U),
                                   UINT16_C(0x0000));
    char detail[224];
    for (size_t index = 0U; passed &&
         index < sizeof(cases) / sizeof(cases[0]); ++index) {
        const struct store_boundary *item = &cases[index];
        bool reset_ok = pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
        machine->gpr[0] = UINT32_C(0xfeedface);
        machine->gpr[1] = item->address;
        memset(machine->ram, 0xcc, sizeof(machine->ram));
        if (!reset_ok) {
            passed = false;
            break;
        }
        machine->gpr[0] = UINT32_C(0xfeedface);
        machine->gpr[1] = item->address;
        if (item->accepted) {
            uint32_t word = UINT32_MAX;
            passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
                     pcfx_machine_read_ram_word(machine, item->aligned, &word) &&
                     word == 0U && machine->pc == PCFX_RESET_PC + 4U;
        } else {
            uint32_t expected_address = item->aligned;
            passed = pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
                     machine->stop.cause == PCFX_FAULT_UNMAPPED_STORE &&
                     machine->stop.pc == PCFX_RESET_PC &&
                     machine->stop.has_address &&
                     machine->stop.address == expected_address &&
                     machine->pc == PCFX_RESET_PC;
        }
    }
    if (passed) {
        uint32_t word = UINT32_C(0x12345678);
        passed = pcfx_machine_read_ram_word(machine, 0U, &word) &&
                 word == UINT32_C(0xcccccccc) &&
                 pcfx_machine_read_ram_word(machine, PCFX_RAM_SIZE - 4U,
                                            &word) &&
                 word == UINT32_C(0xcccccccc) &&
                 !pcfx_machine_read_ram_word(machine, PCFX_RAM_SIZE - 3U,
                                             &word) &&
                 !pcfx_machine_read_ram_word(machine, PCFX_RAM_SIZE, &word) &&
                 word == UINT32_C(0xcccccccc);
    }
    (void)snprintf(detail, sizeof(detail),
                   "outcome=%s fault=%s pc=0x%08" PRIx32
                   " attempts=1 marker=0x00000000",
                   passed ? "success" : "guest-stop",
                   machine == NULL ? "none" : fault_name(machine->stop.cause),
                   machine == NULL ? 0U : machine->pc);
    report_test("word accesses obey RAM edges and checked read helper", passed,
                detail);
    free(machine);
    free(rom);
}

static void test_ram_fetch_maps_before_decode(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = rom != NULL && machine != NULL &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        machine->pc = 0U;
        machine->ram[1] = UINT8_C(0x6c);
        passed = pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
                 machine->stop.cause == PCFX_FAULT_UNSUPPORTED_OPCODE &&
                 machine->stop.pc == 0U && machine->stop.has_address &&
                 machine->stop.address == 0U;
    }
    report_test("RAM is mapped for fetch before unsupported decode", passed,
                "outcome=guest-stop fault=unsupported-opcode pc=0x00000000 address=0x00000000 attempts=1 marker=0x00000000");
    free(machine);
    free(rom);
}

/* Reset with one JMP [reg1] halfword at the reset PC. */
static bool load_jmp(struct pcfx_machine *machine,
                     uint8_t *rom,
                     unsigned reg1,
                     unsigned reg2)
{
    return rom != NULL && machine != NULL &&
           emit_halfword(rom, PCFX_RESET_PC,
                         imm_opcode(UINT16_C(0x06), reg1, reg2)) &&
           pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
}

static void test_jmp_register(void)
{
    const uint32_t target = UINT32_C(0xffff6000);
    const uint32_t unmapped = UINT32_C(0x00200000);
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    uint32_t registers[32];
    bool passed = load_jmp(machine, rom, 5U, 0U);

    if (passed) {
        for (unsigned index = 1U; index < 32U; ++index) {
            machine->gpr[index] = UINT32_C(0x01010101) * index;
        }
        machine->gpr[5] = target + 1U;
        machine->flag_cy = true;
        machine->flag_ov = true;
        machine->flag_sign = true;
        machine->flag_zero = true;
        memcpy(registers, machine->gpr, sizeof(registers));
        passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 machine->pc == target &&
                 memcmp(registers, machine->gpr, sizeof(registers)) == 0 &&
                 machine->flag_cy && machine->flag_ov &&
                 machine->flag_sign && machine->flag_zero;
    }
    report_test("JMP clears target bit 0 and keeps registers and flags",
                passed, NULL);

    passed = load_jmp(machine, rom, 5U, 9U);
    if (passed) {
        machine->gpr[5] = target;
        machine->gpr[9] = UINT32_C(0x00001000);
        passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 machine->pc == target;
    }
    report_test("JMP takes its target from the reg1 field", passed, NULL);

    passed = load_jmp(machine, rom, 0U, 0U);
    if (passed) {
        machine->gpr[0] = target;
        passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 machine->pc == 0U;
    }
    report_test("JMP through r0 goes to address zero", passed, NULL);

    passed = load_jmp(machine, rom, 5U, 0U);
    if (passed) {
        machine->gpr[5] = unmapped;
        passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 machine->pc == unmapped &&
                 pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
                 machine->stop.cause == PCFX_FAULT_UNMAPPED_FETCH &&
                 machine->stop.pc == unmapped &&
                 machine->stop.has_address &&
                 machine->stop.address == unmapped;
    }
    report_test("JMP to an unmapped target stops on the next fetch", passed,
                NULL);
    free(machine);
    free(rom);
}

static uint32_t port_seen;
static uint16_t port_value;

static bool port_read(void *context, uint32_t address, uint16_t *value)
{
    (void)context;
    port_seen = address;
    *value = UINT16_C(0xbeef);
    return true;
}

static bool port_write(void *context, uint32_t address, uint16_t value)
{
    (void)context;
    port_seen = address;
    port_value = value;
    return true;
}

/* Literal halfwords, so the oracle does not share an encoder with the machine. */
static bool step_one(struct pcfx_machine *machine, uint8_t *rom,
                     uint16_t first, uint16_t second)
{
    return machine != NULL && rom != NULL &&
           emit_instruction(rom, PCFX_RESET_PC, first, second) &&
           pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
}

static void test_branch_displacement(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    /* BE +6 with Z set; BNE -4 with Z clear. */
    bool passed = step_one(machine, rom, UINT16_C(0x8406), 0U);

    if (passed) {
        machine->flag_zero = true;
        passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 machine->pc == PCFX_RESET_PC + 6U;
    }
    report_test("conditional branch takes a forward byte offset", passed, NULL);

    passed = step_one(machine, rom, UINT16_C(0x95fc), 0U) &&
             pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->pc == PCFX_RESET_PC - 4U;
    report_test("conditional branch sign-extends nine bits", passed, NULL);
    free(machine);
    free(rom);
}

static void test_port_opcodes(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    /* IN.H 2[r5], r6 and OUT.H r6, 4[r5]. */
    bool passed = step_one(machine, rom, UINT16_C(0xe4c5), 2U);

    if (passed) {
        machine->io_context = machine;
        machine->io_read16 = port_read;
        machine->gpr[5] = UINT32_C(0x100);
        passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 port_seen == UINT32_C(0x102) &&
                 machine->gpr[6] == UINT32_C(0xbeef) &&
                 machine->pc == PCFX_RESET_PC + 4U;
    }
    report_test("IN.H reads a port at opcode 0x39", passed, NULL);

    passed = step_one(machine, rom, UINT16_C(0xf4c5), 4U);
    if (passed) {
        machine->io_context = machine;
        machine->io_write16 = port_write;
        machine->gpr[5] = UINT32_C(0x100);
        machine->gpr[6] = UINT32_C(0x12345678);
        passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 port_seen == UINT32_C(0x104) &&
                 port_value == UINT16_C(0x5678);
    }
    report_test("OUT.H writes a port at opcode 0x3d", passed, NULL);

    passed = step_one(machine, rom, UINT16_C(0x6800), 0U);
    if (passed) {
        port_seen = 0U;
        machine->io_context = machine;
        machine->io_read16 = port_read;
        passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 port_seen == 0U &&
                 pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
                 machine->stop.cause == PCFX_FAULT_HALT_WITHOUT_WAKE &&
                 machine->stop.opcode == 0x1aU;
    }
    report_test("HALT is not decoded as a port read", passed, NULL);

    passed = step_one(machine, rom, UINT16_C(0xe4c5), 2U) &&
             pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
             machine->stop.cause == PCFX_FAULT_UNMAPPED_IO &&
             machine->stop.opcode == 0x39U;
    report_test("an unhandled port read reports its opcode", passed, NULL);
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
    test_positive_witness();
    test_wrong_result();
    test_loop_budget();
    test_zero_budget();
    test_unsupported_opcode_at_budget_edge();
    test_unmapped_fetch();
    test_top_of_rom_extended_fetch();
    test_odd_fetch();
    test_store_to_rom();
    test_r0_is_hardwired();
    test_reset_replay_isolation_and_admission();
    test_rejected_admission_preserves_active_machine();
    test_rom_length_boundaries();
    test_bus_region_boundaries();
    test_ram_fetch_maps_before_decode();
    test_jmp_register();
    test_branch_displacement();
    test_port_opcodes();
    if (!quiet) {
        printf("1..%u\n", test_number);
    }
    /* A run that checked nothing has not passed. */
    return failures == 0 && test_number != 0U ? EXIT_SUCCESS
                                             : EXIT_FAILURE;
}
