#include "pcfx_machine.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Instruction controls built from literal halfwords. Expected values are
 * stated here and are never read back from the machine under test. */

/* PSW flag bits. */
#define FLAG_Z 0x1U
#define FLAG_S 0x2U
#define FLAG_OV 0x4U
#define FLAG_CY 0x8U
#define FLAGS_ALL 0xfU

static int failures;
static unsigned test_number;
static bool quiet;
static uint8_t *rom;
static struct pcfx_machine *machine;

static void report_test(const char *name, bool passed)
{
    ++test_number;
    if (!quiet) {
        printf("%s %u - %s\n", passed ? "ok" : "not ok", test_number, name);
    } else if (!passed) {
        fprintf(stderr, "not ok %u - %s\n", test_number, name);
    }
    if (!passed) {
        ++failures;
    }
}

static void put_halfword(uint32_t address, uint16_t value)
{
    size_t offset = (size_t)(address - PCFX_ROM_BASE);
    rom[offset] = (uint8_t)(value & UINT16_C(0x00ff));
    rom[offset + 1U] = (uint8_t)(value >> 8);
}

/* Cold reset with one instruction at the reset PC. */
static void begin(uint16_t first, uint16_t second)
{
    put_halfword(PCFX_RESET_PC, first);
    put_halfword(PCFX_RESET_PC + 2U, second);
    if (!pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE)) {
        abort();
    }
}

static void set_flags(unsigned flags)
{
    machine->flag_zero = (flags & FLAG_Z) != 0U;
    machine->flag_sign = (flags & FLAG_S) != 0U;
    machine->flag_ov = (flags & FLAG_OV) != 0U;
    machine->flag_cy = (flags & FLAG_CY) != 0U;
}

static unsigned get_flags(void)
{
    return (machine->flag_zero ? FLAG_Z : 0U) |
           (machine->flag_sign ? FLAG_S : 0U) |
           (machine->flag_ov ? FLAG_OV : 0U) |
           (machine->flag_cy ? FLAG_CY : 0U);
}

/* One instruction with r1 = source and r2 = destination. Flags named in keep
 * must survive; the others must equal flags. Both presets are tried so a
 * flag that should stay cannot pass by accident. */
struct vector {
    const char *name;
    uint16_t first;
    uint16_t second;
    uint32_t r1;
    uint32_t r2;
    uint32_t result;
    bool has_r30;
    uint32_t r30;
    unsigned flags;
    unsigned keep;
};

static bool run_vector(const struct vector *item)
{
    static const unsigned presets[] = {0U, FLAGS_ALL};
    for (size_t pass = 0U; pass < 2U; ++pass) {
        unsigned expected = item->flags | (presets[pass] & item->keep);
        begin(item->first, item->second);
        machine->gpr[1] = item->r1;
        machine->gpr[2] = item->r2;
        machine->gpr[30] = UINT32_C(0x30303030);
        set_flags(presets[pass]);
        if (pcfx_machine_step(machine) != PCFX_STEP_OK ||
            machine->gpr[2] != item->result || machine->gpr[1] != item->r1 ||
            machine->gpr[30] !=
                (item->has_r30 ? item->r30 : UINT32_C(0x30303030)) ||
            get_flags() != expected || machine->gpr[0] != 0U ||
            machine->pc != PCFX_RESET_PC +
                               (item->first >= UINT16_C(0xa000) ? 4U : 2U)) {
            return false;
        }
    }
    return true;
}

/* Short forms: opcode << 10 | 2 << 5 | reg1 or imm5. */
static const struct vector vectors[] = {
    {"MOV copies and keeps flags", 0x0041U, 0U,
     0x89abcdefU, 5U, 0x89abcdefU, false, 0U, 0U, FLAGS_ALL},
    {"ADD signed overflow", 0x0441U, 0U,
     1U, 0x7fffffffU, 0x80000000U, false, 0U, FLAG_OV | FLAG_S, 0U},
    {"ADD carry to zero", 0x0441U, 0U,
     1U, 0xffffffffU, 0U, false, 0U, FLAG_CY | FLAG_Z, 0U},
    {"SUB borrow", 0x0841U, 0U,
     1U, 0U, 0xffffffffU, false, 0U, FLAG_CY | FLAG_S, 0U},
    {"SUB signed overflow", 0x0841U, 0U,
     1U, 0x80000000U, 0x7fffffffU, false, 0U, FLAG_OV, 0U},
    {"CMP leaves reg2", 0x0c41U, 0U,
     1U, 0U, 0U, false, 0U, FLAG_CY | FLAG_S, 0U},
    {"SHL register by 1", 0x1041U, 0U,
     1U, 0x80000001U, 2U, false, 0U, FLAG_CY, 0U},
    {"SHL register count 32 is zero", 0x1041U, 0U,
     32U, 0x80000001U, 0x80000001U, false, 0U, FLAG_S, 0U},
    {"SHL register by 31", 0x1041U, 0U,
     31U, 3U, 0x80000000U, false, 0U, FLAG_CY | FLAG_S, 0U},
    {"SHR register by 1", 0x1441U, 0U,
     1U, 3U, 1U, false, 0U, FLAG_CY, 0U},
    {"SHR register count 32 is zero", 0x1441U, 0U,
     32U, 0U, 0U, false, 0U, FLAG_Z, 0U},
    {"SAR register by 1", 0x1c41U, 0U,
     1U, 0x80000001U, 0xc0000000U, false, 0U, FLAG_CY | FLAG_S, 0U},
    {"SAR register by 31", 0x1c41U, 0U,
     31U, 0x80000000U, 0xffffffffU, false, 0U, FLAG_S, 0U},
    {"SHL imm5 by 31", 0x505fU, 0U,
     0U, 3U, 0x80000000U, false, 0U, FLAG_CY | FLAG_S, 0U},
    {"SHL imm5 by 0 clears carry", 0x5040U, 0U,
     0U, 5U, 5U, false, 0U, 0U, 0U},
    {"SHR imm5 by 16", 0x5450U, 0U,
     0U, 0x80008000U, 0x00008000U, false, 0U, FLAG_CY, 0U},
    {"SAR imm5 by 16", 0x5c50U, 0U,
     0U, 0x80000000U, 0xffff8000U, false, 0U, FLAG_S, 0U},
    {"SAR imm5 of a positive value", 0x5c41U, 0U,
     0U, 0x40000000U, 0x20000000U, false, 0U, 0U, 0U},
    {"MUL high half", 0x2041U, 0U,
     0x10000U, 0x10000U, 0U, true, 1U, FLAG_OV | FLAG_Z, FLAG_CY},
    {"MUL most negative by minus one", 0x2041U, 0U,
     0xffffffffU, 0x80000000U, 0x80000000U, true, 0U, FLAG_OV | FLAG_S,
     FLAG_CY},
    {"MUL small negative fits", 0x2041U, 0U,
     0xffffffffU, 3U, 0xfffffffdU, true, 0xffffffffU, FLAG_S, FLAG_CY},
    {"MULU full width", 0x2841U, 0U,
     0xffffffffU, 0xffffffffU, 1U, true, 0xfffffffeU, FLAG_OV, FLAG_CY},
    {"DIV truncates toward zero", 0x2441U, 0U,
     2U, 0xfffffff9U, 0xfffffffdU, true, 0xffffffffU, FLAG_S, FLAG_CY},
    {"DIV most negative by minus one", 0x2441U, 0U,
     0xffffffffU, 0x80000000U, 0x80000000U, true, 0U, FLAG_OV | FLAG_S,
     FLAG_CY},
    {"DIVU", 0x2c41U, 0U,
     2U, 7U, 3U, true, 1U, 0U, FLAG_CY},
    {"OR", 0x3041U, 0U,
     0x80000000U, 1U, 0x80000001U, false, 0U, FLAG_S, FLAG_CY},
    {"AND", 0x3441U, 0U,
     0x0fU, 0xf0U, 0U, false, 0U, FLAG_Z, FLAG_CY},
    {"XOR", 0x3841U, 0U,
     0xffffffffU, 0x7fffffffU, 0x80000000U, false, 0U, FLAG_S, FLAG_CY},
    {"NOT", 0x3c41U, 0U,
     0xffffffffU, 5U, 0U, false, 0U, FLAG_Z, FLAG_CY},
    {"MOV imm5 sign-extends", 0x405fU, 0U,
     0U, 5U, 0xffffffffU, false, 0U, 0U, FLAGS_ALL},
    {"ADD imm5 sign-extends", 0x445fU, 0U,
     0U, 1U, 0U, false, 0U, FLAG_CY | FLAG_Z, 0U},
    {"CMP imm5 sign-extends", 0x4c5fU, 0U,
     0U, 0xffffffffU, 0xffffffffU, false, 0U, FLAG_Z, 0U},
    /* Long forms: reg1 = r1, second halfword is the immediate. */
    {"MOVEA sign-extends and keeps flags", 0xa041U, 0xffffU,
     10U, 0U, 9U, false, 0U, 0U, FLAGS_ALL},
    {"ADDI overflow", 0xa441U, 1U,
     0x7fffffffU, 0U, 0x80000000U, false, 0U, FLAG_OV | FLAG_S, 0U},
    {"ADDI sign-extends", 0xa441U, 0xffffU,
     1U, 7U, 0U, false, 0U, FLAG_CY | FLAG_Z, 0U},
    {"ORI zero-extends", 0xb041U, 0x8000U,
     1U, 0U, 0x8001U, false, 0U, 0U, FLAG_CY},
    {"ANDI zero-extends", 0xb441U, 0x8000U,
     0xffffffffU, 0U, 0x8000U, false, 0U, 0U, FLAG_CY},
    {"XORI zero-extends", 0xb841U, 0xffffU,
     0xffff0000U, 0U, 0xffffffffU, false, 0U, FLAG_S, FLAG_CY},
    {"MOVHI keeps flags", 0xbc41U, 0x8000U,
     1U, 0U, 0x80000001U, false, 0U, 0U, FLAGS_ALL},
};

static void test_vectors(void)
{
    for (size_t index = 0U; index < sizeof(vectors) / sizeof(vectors[0]);
         ++index) {
        report_test(vectors[index].name, run_vector(&vectors[index]));
    }
}

static void test_negative_control(void)
{
    struct vector wrong = vectors[1];
    wrong.flags ^= FLAG_OV;
    report_test("a wrong flag expectation is rejected", !run_vector(&wrong));
}

static void test_register_aliases(void)
{
    bool passed;

    /* ADD r1, r0 */
    begin(0x0401U, 0U);
    machine->gpr[1] = 0x80000000U;
    passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->gpr[0] == 0U && get_flags() == FLAG_S;
    report_test("ADD into r0 sets flags and keeps r0 zero", passed);

    /* MUL r1, r30 and MULU r1, r30: the low product remains. */
    begin(0x23c1U, 0U);
    machine->gpr[1] = 0x10000U;
    machine->gpr[30] = 0x10001U;
    passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->gpr[30] == 0x10000U;
    begin(0x2bc1U, 0U);
    machine->gpr[1] = 0x10000U;
    machine->gpr[30] = 0x10001U;
    passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->gpr[30] == 0x10000U;
    report_test("multiply into r30 keeps the low product", passed);

    /* DIV r1, r30 and DIVU r1, r30: the quotient remains. */
    begin(0x27c1U, 0U);
    machine->gpr[1] = 2U;
    machine->gpr[30] = 7U;
    passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->gpr[30] == 3U;
    begin(0x2fc1U, 0U);
    machine->gpr[1] = 2U;
    machine->gpr[30] = 7U;
    passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->gpr[30] == 3U;
    report_test("divide into r30 keeps the quotient", passed);

    /* MUL r30, r2: reg1 is read before r30 is overwritten. */
    begin(0x205eU, 0U);
    machine->gpr[2] = 5U;
    machine->gpr[30] = 7U;
    passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->gpr[2] == 35U && machine->gpr[30] == 0U;
    report_test("multiply reads r30 before writing it", passed);
}

/* Bit n of each mask says whether the condition holds when the PSW flag
 * nibble equals n. */
static const uint16_t condition_truth[16] = {
    0xf0f0U, 0xff00U, 0xaaaaU, 0xffaaU, 0xccccU, 0xffffU, 0x3c3cU, 0xbebeU,
    0x0f0fU, 0x00ffU, 0x5555U, 0x0055U, 0x3333U, 0x0000U, 0xc3c3U, 0x4141U
};

static void test_conditions(void)
{
    bool branches = true;
    bool sets = true;
    for (unsigned condition = 0U; condition < 16U; ++condition) {
        /* Bcond with a +6 offset. */
        begin((uint16_t)(0x8006U | (condition << 9)), 0U);
        for (unsigned flags = 0U; flags < 16U; ++flags) {
            bool holds = ((condition_truth[condition] >> flags) & 1U) != 0U;
            machine->pc = PCFX_RESET_PC;
            set_flags(flags);
            branches = branches &&
                       pcfx_machine_step(machine) == PCFX_STEP_OK &&
                       machine->pc == PCFX_RESET_PC + (holds ? 6U : 2U) &&
                       get_flags() == flags;
        }
        /* SETF condition, r2. */
        begin((uint16_t)(0x4840U | condition), 0U);
        for (unsigned flags = 0U; flags < 16U; ++flags) {
            uint32_t holds = (uint32_t)((condition_truth[condition] >> flags) &
                                        1U);
            machine->pc = PCFX_RESET_PC;
            machine->gpr[2] = 0xdeadbeefU;
            set_flags(flags);
            sets = sets && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                   machine->gpr[2] == holds && get_flags() == flags;
        }
    }
    report_test("all 16 branch conditions, taken and not taken", branches);
    report_test("all 16 SETF conditions", sets);

    begin(0x4855U, 0U); /* SETF with imm5 bit 4 set: condition 5. */
    report_test("SETF ignores the top immediate bit",
                pcfx_machine_step(machine) == PCFX_STEP_OK &&
                    machine->gpr[2] == 1U);
}

/* Step once and require a stop with this cause and opcode and no change. */
static bool stops_unchanged(enum pcfx_fault_cause cause, unsigned opcode)
{
    uint32_t registers[32];
    uint32_t system_registers[32];
    uint32_t pc = machine->pc;
    unsigned flags = get_flags();
    memcpy(registers, machine->gpr, sizeof(registers));
    memcpy(system_registers, machine->system_register,
           sizeof(system_registers));
    return pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
           machine->stop.cause == cause && machine->stop.opcode == opcode &&
           machine->stop.pc == pc && machine->pc == pc &&
           get_flags() == flags &&
           memcmp(registers, machine->gpr, sizeof(registers)) == 0 &&
           memcmp(system_registers, machine->system_register,
                  sizeof(system_registers)) == 0;
}

static void test_zero_divide(void)
{
    static const struct {
        const char *name;
        uint16_t first;
        unsigned opcode;
    } cases[] = {
        {"DIV by zero stops with its own cause", 0x2441U, 0x09U},
        {"DIVU by zero stops with its own cause", 0x2c41U, 0x0bU},
        {"DIV by r0 stops with its own cause", 0x2440U, 0x09U}
    };
    for (size_t index = 0U; index < 3U; ++index) {
        begin(cases[index].first, 0U);
        machine->gpr[2] = 7U;
        machine->gpr[30] = 9U;
        set_flags(FLAGS_ALL);
        report_test(cases[index].name,
                    stops_unchanged(PCFX_FAULT_ZERO_DIVIDE,
                                    cases[index].opcode));
    }
}

static void test_excluded_opcodes(void)
{
    static const struct {
        const char *name;
        uint16_t first;
        unsigned opcode;
    } cases[] = {
        {"reserved halfword 0x6c00 is unsupported", 0x6c00U, 0x1bU},
        {"EI is unsupported", 0x5800U, 0x16U},
        {"DI is unsupported", 0x7800U, 0x1eU},
        {"TRAP is unsupported", 0x6000U, 0x18U},
        {"HALT is unsupported", 0x6800U, 0x1aU},
        {"floating point is unsupported", 0xf800U, 0x3eU},
        {"CAXI is unsupported", 0xe800U, 0x3aU},
        {"bit strings are unsupported", 0x7c00U, 0x1fU}
    };
    for (size_t index = 0U; index < sizeof(cases) / sizeof(cases[0]);
         ++index) {
        begin(cases[index].first, 0U);
        report_test(cases[index].name,
                    stops_unchanged(PCFX_FAULT_UNSUPPORTED_OPCODE,
                                    cases[index].opcode));
    }
}

/* LDSR r1 into a system register, then STSR it into r2. */
static bool transfer(unsigned number, uint32_t value, uint32_t expected)
{
    put_halfword(PCFX_RESET_PC + 2U, (uint16_t)(0x7440U + number));
    put_halfword(PCFX_RESET_PC, (uint16_t)(0x7020U + number));
    if (!pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE)) {
        return false;
    }
    machine->gpr[1] = value;
    machine->gpr[2] = 0xdeadbeefU;
    return pcfx_machine_step(machine) == PCFX_STEP_OK &&
           pcfx_machine_step(machine) == PCFX_STEP_OK &&
           machine->gpr[2] == expected &&
           machine->pc == PCFX_RESET_PC + 4U;
}

static void test_system_registers(void)
{
    static const uint32_t reset_values[32] = {
        0U, 0U, 0U, 0U, 0x0000fff0U, 0x00008000U, 0x00008100U, 0x000000e0U
    };
    bool passed;

    begin(0x0000U, 0U);
    passed = true;
    for (unsigned number = 0U; number < 32U; ++number) {
        passed = passed && pcfx_machine_read_system_register(machine, number) ==
                               reset_values[number];
    }
    passed = passed &&
             pcfx_machine_read_system_register(machine, 32U + 4U) ==
                 0x0000fff0U &&
             pcfx_machine_read_system_register(NULL, 4U) == 0U;
    report_test("system registers reset to their stated values", passed);

    passed = transfer(5U, 0xffffffffU, 0x000ff3ffU) && get_flags() == FLAGS_ALL;
    report_test("PSW write is masked and sets all four flags", passed);

    begin(0x7025U, 0U);
    machine->gpr[1] = 5U;
    set_flags(FLAGS_ALL);
    passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
             get_flags() == (FLAG_Z | FLAG_OV);
    report_test("PSW write sets Z and OV and clears CY and S", passed);

    begin(0x7445U, 0U);
    set_flags(FLAG_CY | FLAG_S);
    passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->gpr[2] == (0x00008000U | FLAG_CY | FLAG_S) &&
             get_flags() == (FLAG_CY | FLAG_S);
    report_test("STSR PSW reports the live flags", passed);

    report_test("EIPC drops bit 0", transfer(0U, 0xffffffffU, 0xfffffffeU));
    report_test("FEPC drops bit 0", transfer(2U, 0xffffffffU, 0xfffffffeU));
    report_test("EIPSW is masked", transfer(1U, 0xffffffffU, 0x000ff3ffU));
    report_test("FEPSW is masked", transfer(3U, 0xffffffffU, 0x000ff3ffU));
    report_test("ADDTRE drops bit 0", transfer(25U, 0xffffffffU, 0xfffffffeU));
    report_test("ECR ignores writes", transfer(4U, 0xffffffffU, 0x0000fff0U));
    report_test("PIR ignores writes", transfer(6U, 0xffffffffU, 0x00008100U));
    report_test("TKCW ignores writes", transfer(7U, 0xffffffffU, 0x000000e0U));
    report_test("reserved register 8 reads zero",
                transfer(8U, 0xffffffffU, 0U));
    report_test("reserved register 31 reads zero",
                transfer(31U, 0xffffffffU, 0U));

    report_test("CHCW keeps the enable bit", transfer(24U, 0x2U, 0x2U));
    report_test("CHCW clear command does not stop", transfer(24U, 0x1U, 0U));

    {
        static const uint32_t commands[3] = {0x10U, 0x20U, 0x12U};
        passed = true;
        for (size_t index = 0U; index < 3U; ++index) {
            begin(0x7038U, 0U);
            machine->gpr[1] = commands[index];
            machine->system_register[24] = 0x2U;
            passed = passed &&
                     stops_unchanged(PCFX_FAULT_UNSUPPORTED_OPCODE, 0x1cU);
        }
        report_test("CHCW dump and restore stop without a change", passed);
    }
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--quiet") == 0) {
        quiet = true;
    } else if (argc != 1) {
        return EXIT_FAILURE;
    }
    rom = (uint8_t *)calloc(PCFX_ROM_SIZE, 1U);
    machine = (struct pcfx_machine *)calloc(1U, sizeof(*machine));
    if (rom == NULL || machine == NULL) {
        free(machine);
        free(rom);
        return EXIT_FAILURE;
    }
    if (!quiet) {
        puts("TAP version 13");
    }
    test_vectors();
    test_negative_control();
    test_register_aliases();
    test_conditions();
    test_zero_divide();
    test_excluded_opcodes();
    test_system_registers();
    if (!quiet) {
        printf("1..%u\n", test_number);
    }
    free(machine);
    free(rom);
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
