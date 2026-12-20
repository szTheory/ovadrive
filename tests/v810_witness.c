#include "pcfx_machine.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vbrecomp_cases.h"

/* Instruction controls built from literal halfwords. Expected values are
 * stated here and are never read back from the machine under test. */

/* PSW flag bits. */
#define FLAG_Z 0x1U
#define FLAG_S 0x2U
#define FLAG_OV 0x4U
#define FLAG_CY 0x8U
#define FLAGS_ALL 0xfU

#define SR_EIPC 0U
#define SR_EIPSW 1U
#define SR_FEPC 2U
#define SR_FEPSW 3U
#define SR_ECR 4U
#define SR_PSW 5U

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
        {"DIV by zero with NP set stops", 0x2441U, 0x09U},
        {"DIVU by zero with NP set stops", 0x2c41U, 0x0bU},
        {"DIV by r0 with NP set stops", 0x2440U, 0x09U}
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

/* LDSR r3, PSW at the reset PC, then one divide. The PSW written sets all four
 * flags, AE and level 5 and clears NP and EP. */
#define DIVIDE_PSW UINT32_C(0x0005200f)

static bool begin_divide(uint16_t divide, uint32_t divisor, uint32_t psw)
{
    begin(0x7065U, divide);
    machine->gpr[1] = divisor;
    machine->gpr[2] = 17U;
    machine->gpr[3] = psw;
    machine->gpr[30] = 9U;
    machine->system_register[SR_ECR] = UINT32_C(0x12340000);
    machine->system_register[SR_EIPC] = UINT32_C(0x11111110);
    machine->system_register[SR_FEPC] = UINT32_C(0x22222220);
    return pcfx_machine_step(machine) == PCFX_STEP_OK;
}

static uint32_t sysreg(unsigned index)
{
    return pcfx_machine_read_system_register(machine, index);
}

static void test_divide_exception(void)
{
    static const uint16_t divides[] = {0x2441U, 0x2c41U};
    static const char *names[] = {"DIV", "DIVU"};
    const uint32_t divide_pc = PCFX_RESET_PC + 2U;

    /* MOVEA 2, r0, r1 then RETI. */
    put_halfword(UINT32_C(0xffffff80), 0xa020U);
    put_halfword(UINT32_C(0xffffff82), 0x0002U);
    put_halfword(UINT32_C(0xffffff84), 0x6400U);
    for (size_t index = 0U; index < 2U; ++index) {
        char name[96];
        uint64_t ticks;
        bool passed = begin_divide(divides[index], 0U, DIVIDE_PSW);

        ticks = machine->clock;
        passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 machine->pc == UINT32_C(0xffffff80) &&
                 sysreg(SR_EIPC) == divide_pc &&
                 sysreg(SR_EIPSW) == DIVIDE_PSW &&
                 sysreg(SR_PSW) == UINT32_C(0x0005500f) &&
                 sysreg(SR_ECR) == UINT32_C(0x1234ff80) &&
                 machine->gpr[2] == 17U && machine->gpr[30] == 9U &&
                 /* The divide's own cost; entry adds nothing. */
                 machine->clock == ticks + (index == 0U ? 38U : 36U);
        snprintf(name, sizeof(name), "%s by zero enters the handler",
                 names[index]);
        report_test(name, passed);

        for (unsigned step = 0U; step < 3U; ++step) {
            passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK;
        }
        passed = passed && machine->gpr[2] == 8U && machine->gpr[30] == 1U;
        snprintf(name, sizeof(name), "%s retries after RETI", names[index]);
        report_test(name, passed);

        passed = begin_divide(divides[index], 3U, DIVIDE_PSW) &&
                 pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 machine->pc == divide_pc + 2U &&
                 sysreg(SR_EIPC) == UINT32_C(0x11111110) &&
                 sysreg(SR_ECR) == UINT32_C(0x12340000);
        snprintf(name, sizeof(name), "%s by non-zero takes no exception",
                 names[index]);
        report_test(name, passed);
    }
    /* EP already set: the duplexed exception, at 0xFFFFFFD0. */
    put_halfword(UINT32_C(0xffffffd0), 0x6400U);
    {
        const uint32_t psw = DIVIDE_PSW | UINT32_C(0x4000);
        bool passed = begin_divide(0x2441U, 0U, psw);

        /* A lower half that the duplexed entry must keep. */
        machine->system_register[SR_ECR] = UINT32_C(0x12345678);
        passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                      machine->pc == UINT32_C(0xffffffd0) &&
                      sysreg(SR_FEPC) == divide_pc &&
                      sysreg(SR_FEPSW) == psw &&
                      sysreg(SR_PSW) == UINT32_C(0x0005d00f) &&
                      sysreg(SR_ECR) == UINT32_C(0xff805678) &&
                      sysreg(SR_EIPC) == UINT32_C(0x11111110) &&
                      machine->gpr[2] == 17U && machine->gpr[30] == 9U;

        report_test("a zero divide with EP set is duplexed", passed);
        passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 machine->pc == divide_pc && sysreg(SR_PSW) == psw;
        report_test("RETI returns from it through FEPC", passed);
    }
    for (unsigned index = 0U; index < 2U; ++index) {
        bool passed = begin_divide(0x2441U, 0U,
                                   DIVIDE_PSW | UINT32_C(0x8000) |
                                       (index == 0U ? 0U : UINT32_C(0x4000)));

        report_test(index == 0U ? "NP set stops at a zero divide"
                                : "NP and EP set stop at a zero divide",
                    passed && stops_unchanged(PCFX_FAULT_ZERO_DIVIDE, 0x09U));
    }
    put_halfword(UINT32_C(0xffffffd0), 0U);
    put_halfword(UINT32_C(0xffffff80), 0U);
    put_halfword(UINT32_C(0xffffff82), 0U);
    put_halfword(UINT32_C(0xffffff84), 0U);
}

/* Cold reset, run a borrowed body from the ROM base to its end, compare. */
static bool vbrecomp_passes(const struct vbrecomp_case *test)
{
    const uint32_t end = PCFX_ROM_BASE + 2U * test->halfwords;
    unsigned steps = 0U;
    bool passed = true;

    for (unsigned index = 0U; index < test->halfwords; ++index) {
        put_halfword(PCFX_ROM_BASE + 2U * index, test->code[index]);
    }
    /* The callee: ADD 5, r7 then JMP [r31]. */
    put_halfword(PCFX_ROM_BASE + 0x40U, 0x44e5U);
    put_halfword(PCFX_ROM_BASE + 0x42U, 0x181fU);
    if (!pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE)) {
        abort();
    }
    machine->pc = PCFX_ROM_BASE;
    set_flags(0U);
    for (unsigned index = 0U; index < test->setup_count; ++index) {
        machine->gpr[test->setup[index].reg] = test->setup[index].value;
    }
    while (passed && machine->pc != end && steps++ < 64U) {
        passed = pcfx_machine_step(machine) == PCFX_STEP_OK;
    }
    passed = passed && machine->pc == end;
    for (unsigned index = 0U; index < test->expect_count; ++index) {
        passed = passed && machine->gpr[test->expect[index].reg] ==
                               test->expect[index].value;
    }
    passed = passed &&
             (test->flags < 0 || get_flags() == (unsigned)test->flags);
    for (unsigned index = 0U; index < 0x22U; ++index) {
        put_halfword(PCFX_ROM_BASE + 2U * index, 0U);
    }
    return passed;
}

static void test_vbrecomp_cases(void)
{
    struct vbrecomp_case wrong = vbrecomp_cases[0];

    _Static_assert(sizeof(vbrecomp_cases) / sizeof(vbrecomp_cases[0]) ==
                       VBRECOMP_CASE_COUNT,
                   "the borrowed table is complete");
    for (size_t index = 0U; index < VBRECOMP_CASE_COUNT; ++index) {
        char name[96];

        snprintf(name, sizeof(name), "vbrecomp %s",
                 vbrecomp_cases[index].name);
        report_test(name, vbrecomp_passes(&vbrecomp_cases[index]));
    }
    wrong.flags ^= (int)FLAG_Z;
    report_test("a borrowed case with one flag flipped is rejected",
                !vbrecomp_passes(&wrong));
    wrong = vbrecomp_cases[0];
    wrong.expect[0].value ^= 1U;
    report_test("a borrowed case with one register changed is rejected",
                !vbrecomp_passes(&wrong));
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

/* A port device that logs each access and can refuse one of them. */
struct port_log {
    unsigned count;
    unsigned refuse; /* 1-based access to refuse; 0 refuses none. */
    uint32_t address[2];
    uint32_t value[2];
    unsigned width[2];
};

static struct port_log ports;

static bool log_port(uint32_t address, uint32_t value, unsigned width)
{
    if (ports.count < 2U) {
        ports.address[ports.count] = address;
        ports.value[ports.count] = value;
        ports.width[ports.count] = width;
    }
    ++ports.count;
    return ports.count != ports.refuse;
}

static bool read_port8(void *context, uint32_t address, uint8_t *value)
{
    (void)context;
    *value = UINT8_C(0x80);
    return log_port(address, 0U, 1U);
}

static bool write_port8(void *context, uint32_t address, uint8_t value)
{
    (void)context;
    return log_port(address, value, 1U);
}

/* The halfword read from a port depends on address bit 1. */
static bool read_port16(void *context, uint32_t address, uint16_t *value)
{
    (void)context;
    *value = (address & 2U) != 0U ? UINT16_C(0x9abc) : UINT16_C(0x8001);
    return log_port(address, 0U, 2U);
}

static bool write_port16(void *context, uint32_t address, uint16_t value)
{
    (void)context;
    return log_port(address, value, 2U);
}

static void attach_ports(unsigned refuse)
{
    memset(&ports, 0, sizeof(ports));
    ports.refuse = refuse;
    machine->io_context = &ports;
    machine->io_read8 = read_port8;
    machine->io_write8 = write_port8;
    machine->io_read16 = read_port16;
    machine->io_write16 = write_port16;
}

static uint32_t ram_word(uint32_t address)
{
    uint32_t value = 0xffffffffU;
    if (!pcfx_machine_read_ram_word(machine, address, &value)) {
        abort();
    }
    return value;
}

/* Little-endian bytes 80 ff 34 92 at RAM address 0x100. */
static void fill_ram_pattern(void)
{
    machine->ram[0x100] = UINT8_C(0x80);
    machine->ram[0x101] = UINT8_C(0xff);
    machine->ram[0x102] = UINT8_C(0x34);
    machine->ram[0x103] = UINT8_C(0x92);
}

static void test_loads(void)
{
    static const struct {
        const char *name;
        uint16_t first;
        uint16_t displacement;
        uint32_t base;
        uint32_t expected;
    } cases[] = {
        {"LD.B sign-extends", 0xc041U, 0U, 0x100U, 0xffffff80U},
        {"LD.B reads an odd address", 0xc041U, 3U, 0x100U, 0xffffff92U},
        {"LD.H sign-extends", 0xc441U, 2U, 0x100U, 0xffff9234U},
        {"LD.H masks address bit 0", 0xc441U, 0U, 0x101U, 0xffffff80U},
        {"LD.W masks two address bits", 0xcc41U, 0U, 0x103U, 0x9234ff80U},
        {"a load sign-extends its displacement", 0xcc41U, 0xfffcU, 0x104U,
         0x9234ff80U},
        {"LD.W reads ROM", 0xcc41U, 0U, 0xfff00000U, 0x04030201U},
        {"LD.B reads the last ROM byte", 0xc041U, 0U, 0xffffffffU, 0x7fU}
    };
    rom[0] = 1U;
    rom[1] = 2U;
    rom[2] = 3U;
    rom[3] = 4U;
    rom[PCFX_ROM_SIZE - 1U] = 0x7fU;
    for (size_t index = 0U; index < sizeof(cases) / sizeof(cases[0]);
         ++index) {
        begin(cases[index].first, cases[index].displacement);
        fill_ram_pattern();
        machine->gpr[1] = cases[index].base;
        set_flags(FLAGS_ALL);
        report_test(cases[index].name,
                    pcfx_machine_step(machine) == PCFX_STEP_OK &&
                        machine->gpr[2] == cases[index].expected &&
                        machine->gpr[1] == cases[index].base &&
                        get_flags() == FLAGS_ALL &&
                        machine->pc == PCFX_RESET_PC + 4U);
    }
    {
        /* The high half of an LD.H value with bit 15 set. */
        begin(0xc441U, 0U);
        machine->ram[1] = UINT8_C(0x80);
        report_test("LD.H of 0x8000",
                    pcfx_machine_step(machine) == PCFX_STEP_OK &&
                        machine->gpr[2] == 0xffff8000U);
    }
}

static void test_stores(void)
{
    static const struct {
        const char *name;
        uint16_t first;
        uint32_t address;
        uint32_t expected;
    } cases[] = {
        {"ST.B changes one byte", 0xd041U, 0x101U, 0xcccc78ccU},
        {"ST.H changes two bytes and masks bit 0", 0xd441U, 0x103U,
         0x5678ccccU},
        {"ST.W masks two address bits", 0xdc41U, 0x103U, 0x12345678U}
    };
    for (size_t index = 0U; index < 3U; ++index) {
        begin(cases[index].first, 0U);
        memset(&machine->ram[0x0fc], 0xcc, 12U);
        machine->gpr[1] = cases[index].address;
        machine->gpr[2] = 0x12345678U;
        report_test(cases[index].name,
                    pcfx_machine_step(machine) == PCFX_STEP_OK &&
                        ram_word(0x100U) == cases[index].expected &&
                        ram_word(0x0fcU) == 0xccccccccU &&
                        ram_word(0x104U) == 0xccccccccU);
    }
}

static void test_ports(void)
{
    static const struct {
        const char *name;
        uint16_t first;
        uint32_t expected;
        uint32_t port;
        unsigned width;
        unsigned accesses;
    } inputs[] = {
        {"IN.B zero-extends", 0xe041U, 0x80U, 0x207U, 1U, 1U},
        {"IN.H zero-extends and masks bit 0", 0xe441U, 0x9abcU, 0x206U, 2U,
         1U},
        {"IN.W reads two halfwords, low first", 0xec41U, 0x9abc8001U, 0x204U,
         2U, 2U}
    };
    static const struct {
        const char *name;
        uint16_t first;
        uint32_t port;
        uint32_t value;
        unsigned width;
        unsigned accesses;
    } outputs[] = {
        {"OUT.B writes the low byte", 0xf041U, 0x207U, 0x78U, 1U, 1U},
        {"OUT.H writes the low half and masks bit 0", 0xf441U, 0x206U,
         0x5678U, 2U, 1U},
        {"OUT.W writes two halfwords, low first", 0xfc41U, 0x204U, 0x5678U,
         2U, 2U}
    };
    for (size_t index = 0U; index < 3U; ++index) {
        /* 3[r1] with r1 = 0x204: the address register is bits 4..0. */
        begin(inputs[index].first, 3U);
        attach_ports(0U);
        machine->gpr[1] = 0x204U;
        report_test(inputs[index].name,
                    pcfx_machine_step(machine) == PCFX_STEP_OK &&
                        machine->gpr[2] == inputs[index].expected &&
                        machine->gpr[1] == 0x204U &&
                        ports.count == inputs[index].accesses &&
                        ports.address[0] == inputs[index].port &&
                        ports.width[0] == inputs[index].width &&
                        (inputs[index].accesses == 1U ||
                         ports.address[1] == 0x206U));

        begin(outputs[index].first, 3U);
        attach_ports(0U);
        machine->gpr[1] = 0x204U;
        machine->gpr[2] = 0x12345678U;
        report_test(outputs[index].name,
                    pcfx_machine_step(machine) == PCFX_STEP_OK &&
                        machine->gpr[2] == 0x12345678U &&
                        ports.count == outputs[index].accesses &&
                        ports.address[0] == outputs[index].port &&
                        ports.value[0] == outputs[index].value &&
                        ports.width[0] == outputs[index].width &&
                        (outputs[index].accesses == 1U ||
                         (ports.address[1] == 0x206U &&
                          ports.value[1] == 0x1234U)));
    }

    begin(0xe001U, 0U); /* IN.B 0[r1], r0 */
    attach_ports(0U);
    report_test("a port read into r0 still reads the port",
                pcfx_machine_step(machine) == PCFX_STEP_OK &&
                    ports.count == 1U && machine->gpr[0] == 0U);
}

static bool stops_at_address(enum pcfx_fault_cause cause,
                             unsigned opcode,
                             uint32_t address)
{
    return stops_unchanged(cause, opcode) && machine->stop.has_address &&
           machine->stop.address == address;
}

/* 0xf8000000 to 0xffefffff takes data stores and keeps nothing. */
static void test_ignored_window(void)
{
    static const struct {
        uint16_t first;
        uint32_t address;
    } ignored[] = {
        {0xd041U, 0xf8000000U}, {0xd441U, 0xf8000000U},
        {0xdc41U, 0xf8000000U}, {0xd041U, 0xffefffffU},
        {0xd441U, 0xffeffffeU}, {0xdc41U, 0xffeffffcU}
    };
    static const struct {
        uint16_t first;
        uint16_t opcode;
        uint32_t address;
    } stopped[] = {
        {0xd041U, 0x34U, 0xf7ffffffU}, {0xd441U, 0x35U, 0xf7fffffeU},
        {0xdc41U, 0x37U, 0xf7fffffcU}, {0xd041U, 0x34U, 0xfff00000U},
        {0xd441U, 0x35U, 0xfff00000U}, {0xdc41U, 0x37U, 0xfff00000U}
    };
    bool passed = true;

    for (size_t index = 0U; index < 6U; ++index) {
        uint32_t registers[32];
        begin(ignored[index].first, 0U);
        fill_ram_pattern();
        machine->gpr[1] = ignored[index].address;
        machine->gpr[2] = 0x12345678U;
        set_flags(FLAGS_ALL);
        memcpy(registers, machine->gpr, sizeof(registers));
        passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 machine->pc == PCFX_RESET_PC + 4U &&
                 get_flags() == FLAGS_ALL &&
                 memcmp(registers, machine->gpr, sizeof(registers)) == 0 &&
                 ram_word(0U) == 0U && ram_word(0x100U) == 0x9234ff80U;
    }
    report_test("stores of each width to the ignored window keep nothing",
                passed);

    passed = true;
    for (size_t index = 0U; index < 6U; ++index) {
        begin(stopped[index].first, 0U);
        machine->gpr[1] = stopped[index].address;
        machine->gpr[2] = 0x12345678U;
        passed = passed && stops_at_address(PCFX_FAULT_UNMAPPED_STORE,
                                            stopped[index].opcode,
                                            stopped[index].address);
    }
    report_test("stores below the ignored window and to ROM still stop",
                passed);
}

/* Data loads from 0x00200000 to 0x00ffffff read all ones. */
static void test_open_range_loads(void)
{
    static const uint16_t loads[3] = {0xc041U, 0xc441U, 0xcc41U};
    static const uint32_t last[3] = {
        0x00ffffffU, 0x00fffffeU, 0x00fffffcU
    };
    bool passed = true;

    for (size_t index = 0U; index < 3U; ++index) {
        uint32_t address = 0x00200000U;
        for (unsigned end = 0U; end < 2U; ++end) {
            begin(loads[index], 0U);
            machine->gpr[1] = address;
            set_flags(FLAGS_ALL);
            passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                     machine->gpr[2] == 0xffffffffU &&
                     get_flags() == FLAGS_ALL;
            address = last[index];
        }
    }
    report_test("loads above RAM read all ones", passed);

    {
        static const uint16_t stores[3] = {0xd041U, 0xd441U, 0xdc41U};
        passed = true;
        for (size_t index = 0U; index < 3U; ++index) {
            uint32_t address = 0x00200000U;
            for (unsigned end = 0U; end < 2U; ++end) {
                begin(stores[index], 0U);
                fill_ram_pattern();
                machine->gpr[1] = address;
                machine->gpr[2] = 0x12345678U;
                passed = passed &&
                         pcfx_machine_step(machine) == PCFX_STEP_OK &&
                         ram_word(0U) == 0U &&
                         ram_word(0x100U) == 0x9234ff80U &&
                         ram_word(0x1ffffcU) == 0U;
                address = last[index];
            }
        }
        report_test("stores above RAM keep nothing", passed);
    }

    begin(0xcc41U, 0U);
    machine->gpr[1] = 0x01000000U;
    passed = stops_at_address(PCFX_FAULT_UNMAPPED_LOAD, 0x33U, 0x01000000U);
    begin(0xdc41U, 0U);
    machine->gpr[1] = 0x01000000U;
    passed = passed && stops_at_address(PCFX_FAULT_UNMAPPED_STORE, 0x37U,
                                        0x01000000U);
    report_test("accesses past the range above RAM still stop", passed);
}

static void test_access_stops(void)
{
    static const uint16_t port_words[6] = {
        0xe041U, 0xe441U, 0xec41U, 0xf041U, 0xf441U, 0xfc41U
    };
    static const unsigned port_opcodes[6] = {
        0x38U, 0x39U, 0x3bU, 0x3cU, 0x3dU, 0x3fU
    };
    static const uint32_t port_addresses[6] = {
        0x807U, 0x806U, 0x804U, 0x807U, 0x806U, 0x804U
    };
    bool missing = true;
    bool refused = true;
    bool passed;

    begin(0xcc41U, 0U);
    machine->gpr[1] = 0x01000002U;
    machine->gpr[2] = 7U;
    report_test("an unmapped load stops with its own cause",
                stops_at_address(PCFX_FAULT_UNMAPPED_LOAD, 0x33U,
                                 0x01000000U));
    begin(0xc001U, 0U); /* LD.B 0[r1], r0 */
    machine->gpr[1] = 0x01000001U;
    report_test("a load into r0 still accesses memory",
                stops_at_address(PCFX_FAULT_UNMAPPED_LOAD, 0x30U,
                                 0x01000001U));

    begin(0xd041U, 0U);
    machine->gpr[1] = 0xfff00003U;
    machine->gpr[2] = 0xffU;
    passed = stops_at_address(PCFX_FAULT_UNMAPPED_STORE, 0x34U, 0xfff00003U);
    begin(0xd441U, 0U);
    machine->gpr[1] = 0x01000001U;
    passed = passed && stops_at_address(PCFX_FAULT_UNMAPPED_STORE, 0x35U,
                                        0x01000000U);
    report_test("byte and halfword stores outside RAM stop", passed);

    for (size_t index = 0U; index < 6U; ++index) {
        begin(port_words[index], 3U);
        machine->gpr[1] = 0x804U;
        missing = missing && stops_at_address(PCFX_FAULT_UNMAPPED_IO,
                                              port_opcodes[index],
                                              port_addresses[index]);
        begin(port_words[index], 3U);
        attach_ports(1U);
        machine->gpr[1] = 0x804U;
        refused = refused && stops_at_address(PCFX_FAULT_UNMAPPED_IO,
                                              port_opcodes[index],
                                              port_addresses[index]) &&
                  ports.count == 1U;
    }
    report_test("every port instruction stops without a callback", missing);
    report_test("every port instruction stops on a refusal", refused);

    begin(0xec41U, 0U);
    attach_ports(2U);
    machine->gpr[1] = 0x804U;
    machine->gpr[2] = 7U;
    report_test("a refused second half leaves the IN.W destination",
                stops_at_address(PCFX_FAULT_UNMAPPED_IO, 0x3bU, 0x806U));
    begin(0xfc41U, 0U);
    attach_ports(2U);
    machine->gpr[1] = 0x804U;
    machine->gpr[2] = 0x12345678U;
    report_test("a refused second half keeps the first OUT.W write",
                stops_at_address(PCFX_FAULT_UNMAPPED_IO, 0x3fU, 0x806U) &&
                    ports.count == 2U && ports.value[0] == 0x5678U);

    begin(0xe441U, 0U);
    attach_ports(0U);
    machine->io_context = NULL;
    machine->gpr[1] = 0x804U;
    report_test("a port callback without a context is not called",
                stops_at_address(PCFX_FAULT_UNMAPPED_IO, 0x39U, 0x804U) &&
                    ports.count == 0U);

    begin(0U, 0U);
    attach_ports(0U);
    passed = pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE) &&
             machine->io_read8 == NULL && machine->io_write8 == NULL &&
             machine->io_read16 == NULL && machine->io_write16 == NULL;
    report_test("reset detaches every port callback", passed);
}

/* Runs one port instruction, 0[r1] with data in r2, keeping earlier state. */
static enum pcfx_step_result port_step(uint16_t first,
                                       uint32_t port,
                                       uint32_t value)
{
    put_halfword(PCFX_RESET_PC, first);
    put_halfword(PCFX_RESET_PC + 2U, 0U);
    machine->pc = PCFX_RESET_PC;
    machine->gpr[1] = port;
    machine->gpr[2] = value;
    return pcfx_machine_step(machine);
}

/* A port instruction on a fresh machine that must stop at its port. */
static bool port_stops(uint16_t first, uint32_t port, uint32_t address)
{
    begin(first, 0U);
    machine->gpr[1] = port;
    machine->gpr[2] = 0x5aU;
    return stops_at_address(PCFX_FAULT_UNMAPPED_IO, first >> 10, address);
}

static void test_king_select(void)
{
    bool passed;

    begin(0U, 0U);
    passed = machine->king_select == 0U &&
             port_step(0xf441U, 0x600U, 0x0000ffa5U) == PCFX_STEP_OK &&
             machine->king_select == 0x25U &&
             port_step(0xf041U, 0x600U, 0x93U) == PCFX_STEP_OK &&
             machine->king_select == 0x13U;
    report_test("the KING select latch keeps seven bits", passed);

    begin(0U, 0U);
    report_test("reset clears the KING select latch",
                machine->king_select == 0U);

    passed = port_stops(0xf441U, 0x602U, 0x602U) &&
             port_stops(0xf041U, 0x601U, 0x601U) &&
             port_stops(0xe041U, 0x600U, 0x600U) &&
             port_stops(0xe441U, 0x608U, 0x608U);
    report_test("KING select neighbours and reads still stop", passed);

    begin(0xf441U, 0U);
    attach_ports(0U);
    machine->gpr[1] = 0x600U;
    machine->gpr[2] = 0x25U;
    report_test("an attached port device takes precedence",
                pcfx_machine_step(machine) == PCFX_STEP_OK &&
                    ports.count == 1U && machine->king_select == 0U);
}

/* Data writes are accepted only for registers that merely keep the value. */
static void test_king_data(void)
{
    /* One bit per register number 0x00 to 0x7f. */
    static const uint64_t latch_only[2] = {
        /* 07 09 0A 0C-10 12-16 20-25 28-3D */
        UINT64_C(0x3fffff3f007df680),
        /* 40-44 50-52 58-5A 5C-5E 61 */
        UINT64_C(0x000000027707001f)
    };
    /* Register 0B is the DMA start and status register: every low-half value
     * is accepted, and a start bit drains the current FIFO sector. */
    bool passed = true;
    bool refused = true;

    for (unsigned select = 0U; select < 128U; ++select) {
        bool latch = ((latch_only[select / 64U] >> (select % 64U)) & 1U) != 0U;
        if (latch) {
            begin(0U, 0U);
            passed = passed &&
                     port_step(0xf441U, 0x600U, select) == PCFX_STEP_OK &&
                     port_step(0xf441U, 0x604U, 0xffffU) == PCFX_STEP_OK &&
                     port_step(0xf441U, 0x606U, 0xffffU) == PCFX_STEP_OK &&
                     port_step(0xf041U, 0x604U, 0xffU) == PCFX_STEP_OK &&
                     port_step(0xfc41U, 0x604U, 0xffffffffU) == PCFX_STEP_OK &&
                     machine->king_select == select;
        } else if (select == 0x0bU) {
            begin(0U, 0U);
            passed = passed &&
                     port_step(0xf441U, 0x600U, select) == PCFX_STEP_OK &&
                     port_step(0xf441U, 0x604U, 3U) == PCFX_STEP_OK &&
                     port_step(0xf441U, 0x606U, 0xffffU) == PCFX_STEP_OK;
        } else if (select > 3U && select != 0x08U) {
            /* 00 to 03 are the drive's; 08 is gated in both halves. */
            begin(0U, 0U);
            refused = refused &&
                      port_step(0xf441U, 0x600U, select) == PCFX_STEP_OK &&
                      port_step(0xf441U, 0x604U, 0U) == PCFX_STEP_STOPPED &&
                      machine->stop.cause == PCFX_FAULT_UNMAPPED_IO &&
                      machine->stop.address == 0x604U;
        }
    }
    report_test("KING latch-only registers take data writes", passed);
    report_test("every other KING register and enabling value stops",
                refused);

    /* Register 0x12 is latch-only, so only the port differs for the writes.
     * The reads use KRAM data, since 0x12 has nothing to report. */
    passed = true;
    for (size_t index = 0U; index < 4U; ++index) {
        static const struct {
            uint16_t first;
            uint32_t port;
        } stops[] = {
            {0xf041U, 0x605U}, {0xf441U, 0x608U},
            {0xe041U, 0x606U}, {0xe041U, 0x604U}
        };
        begin(0U, 0U);
        passed = passed &&
                 port_step(0xf441U, 0x600U, index < 2U ? 0x12U : 0x0eU) ==
                     PCFX_STEP_OK &&
                 port_step(stops[index].first, stops[index].port, 0U) ==
                     PCFX_STEP_STOPPED &&
                 machine->stop.cause == PCFX_FAULT_UNMAPPED_IO &&
                 machine->stop.address == stops[index].port;
    }
    report_test("KING data neighbours and reads still stop", passed);
}

/* Sub-channel control takes its two enable bits from either half. */
static void test_king_subchannel(void)
{
    bool passed;

    begin(0U, 0U);
    passed = port_step(0xf441U, 0x600U, 0x08U) == PCFX_STEP_OK &&
             port_step(0xf441U, 0x604U, 0xfffcU) == PCFX_STEP_OK &&
             port_step(0xf441U, 0x606U, 0xfffcU) == PCFX_STEP_OK &&
             port_step(0xf041U, 0x604U, 0U) == PCFX_STEP_OK;
    report_test("idle sub-channel control writes are accepted", passed);

    passed = true;
    for (uint32_t port = 0x604U; port <= 0x606U; port += 2U) {
        for (uint32_t bit = 1U; bit <= 2U; ++bit) {
            begin(0U, 0U);
            passed = passed &&
                     port_step(0xf441U, 0x600U, 0x08U) == PCFX_STEP_OK &&
                     port_step(0xf441U, port, bit) == PCFX_STEP_STOPPED &&
                     machine->stop.address == port;
        }
    }
    report_test("sub-channel start and interrupt bits stop", passed);
}

/* No medium delivers sub-channel data, so register 0x08 reads as empty. */
static void test_king_subchannel_read(void)
{
    static const struct {
        uint16_t first;
        uint32_t port;
    } reads[] = {
        {0xe441U, 0x604U}, {0xe441U, 0x606U},
        {0xec41U, 0x604U}, {0xe041U, 0x604U}
    };
    bool passed = true;

    for (size_t index = 0U; index < 4U; ++index) {
        begin(0U, 0U);
        passed = passed &&
                 port_step(0xf441U, 0x600U, 0x08U) == PCFX_STEP_OK &&
                 port_step(reads[index].first, reads[index].port,
                           0x5a5a5a5aU) == PCFX_STEP_OK &&
                 machine->gpr[2] == 0U &&
                 port_step(0xf441U, 0x604U, 0xfffcU) == PCFX_STEP_OK &&
                 port_step(reads[index].first, reads[index].port,
                           0x5a5a5a5aU) == PCFX_STEP_OK &&
                 machine->gpr[2] == 0U;
        begin(0U, 0U);
        passed = passed &&
                 port_step(0xf441U, 0x600U, 0x08U) == PCFX_STEP_OK &&
                 port_step(reads[index].first, reads[index].port,
                           0x5a5a5a5aU) == PCFX_STEP_OK &&
                 machine->gpr[2] == 0U;
    }
    report_test("sub-channel data reads as empty", passed);

    passed = true;
    for (size_t index = 0U; index < 4U; ++index) {
        static const struct {
            uint32_t select;
            uint16_t first;
            uint32_t port;
        } stops[] = {
            {0x08U, 0xe041U, 0x605U}, {0x08U, 0xe041U, 0x607U},
            {0x08U, 0xe441U, 0x608U}, {0x0eU, 0xe041U, 0x604U}
        };
        begin(0U, 0U);
        passed = passed &&
                 port_step(0xf441U, 0x600U, stops[index].select) ==
                     PCFX_STEP_OK &&
                 port_step(stops[index].first, stops[index].port, 0U) ==
                     PCFX_STEP_STOPPED &&
                 machine->stop.cause == PCFX_FAULT_UNMAPPED_IO &&
                 machine->stop.address == stops[index].port;
    }
    report_test("sub-channel read neighbours still stop", passed);
}

/* Every KING interrupt source needs an enable, a transfer or a disc, all of
 * which stop, so the status is the selected register number alone. */
static void test_king_status(void)
{
    bool passed;

    begin(0U, 0U);
    passed = port_step(0xe441U, 0x600U, 0x5a5a5a5aU) == PCFX_STEP_OK &&
             machine->gpr[2] == 0U &&
             port_step(0xf441U, 0x600U, 0xffa5U) == PCFX_STEP_OK &&
             port_step(0xe441U, 0x600U, 0x5a5a5a5aU) == PCFX_STEP_OK &&
             machine->gpr[2] == 0x25U;
    begin(0U, 0U);
    passed = passed &&
             port_step(0xe441U, 0x600U, 0x5a5a5a5aU) == PCFX_STEP_OK &&
             machine->gpr[2] == 0U;
    report_test("KING status reads the selection with nothing pending",
                passed);
    report_test("KING status neighbours still stop",
                port_stops(0xe041U, 0x600U, 0x600U) &&
                    port_stops(0xe441U, 0x608U, 0x608U) &&
                    port_stops(0xec41U, 0x608U, 0x608U));
}

static bool king_reads(unsigned select, uint32_t port, uint32_t expected)
{
    return port_step(0xf441U, 0x600U, select) == PCFX_STEP_OK &&
           port_step(0xe441U, port, 0x5a5aU) == PCFX_STEP_OK &&
           machine->gpr[2] == expected;
}

static void test_king_read_back(void)
{
    static const struct {
        unsigned select;
        uint32_t low;
        uint32_t high;
    } kept[] = {
        {0x0cU, 0xffffU, 0xffffU},
        {0x0dU, 0xffffU, 0xffffU},
        {0x0fU, 0xffffU, 0xffffU}, /* either port reads the low half */
        {0x10U, 0xffffU, 0U},      /* 16 bits */
        {0x15U, 1U, 1U}            /* one bit, either port */
    };
    static struct pcfx_machine other;
    bool passed = true;
    bool zero = true;

    for (size_t index = 0U; index < 5U; ++index) {
        unsigned select = kept[index].select;
        begin(0U, 0U);
        zero = zero && king_reads(select, 0x604U, 0U) &&
               king_reads(select, 0x606U, 0U);
        passed = passed &&
                 port_step(0xfc41U, 0x604U, 0xffffffffU) == PCFX_STEP_OK &&
                 king_reads(select, 0x604U,
                            select == 0x0fU || select == 0x15U
                                ? kept[index].high
                                : kept[index].low) &&
                 king_reads(select, 0x606U, kept[index].high);
    }
    report_test("kept KING registers read zero after reset", zero);
    report_test("kept KING registers read back", passed);

    begin(0U, 0U);
    passed = port_step(0xf441U, 0x600U, 0x0dU) == PCFX_STEP_OK &&
             port_step(0xf441U, 0x606U, 0x1234U) == PCFX_STEP_OK &&
             king_reads(0x0dU, 0x604U, 0U) &&
             king_reads(0x0dU, 0x606U, 0x1234U) &&
             king_reads(0x0cU, 0x606U, 0U);
    report_test("one half of a kept KING register is replaced alone", passed);

    if (!pcfx_machine_reset(&other, rom, PCFX_ROM_SIZE)) {
        abort();
    }
    passed = other.king_write_address == 0U;
    begin(0U, 0U);
    report_test("kept KING registers are per instance and reset to zero",
                passed && king_reads(0x0dU, 0x606U, 0U));

    begin(0U, 0U);
    passed = port_step(0xf441U, 0x600U, 0x0eU) == PCFX_STEP_OK &&
             port_step(0xe041U, 0x604U, 0U) == PCFX_STEP_STOPPED &&
             machine->stop.cause == PCFX_FAULT_UNMAPPED_IO &&
             machine->stop.address == 0x604U;
    report_test("neighbouring KING data reads stop", passed);
}

/* Register 0x53 with no sound running, and numbers with no readable register,
 * have nothing to report. */
static void test_king_nothing_to_report(void)
{
    static const unsigned selects[] = {0x53U, 0x11U, 0x40U, 0x7fU};
    bool passed = true;
    bool bytes = true;

    for (size_t index = 0U; index < 4U; ++index) {
        unsigned select = selects[index];
        begin(0U, 0U);
        passed = passed && king_reads(select, 0x604U, 0U) &&
                 king_reads(select, 0x606U, 0U);
        if (!pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE)) {
            abort();
        }
        passed = passed && king_reads(select, 0x604U, 0U) &&
                 king_reads(select, 0x606U, 0U);
    }
    report_test("KING reads with nothing to report are zero", passed);

    for (size_t index = 0U; index < 4U; ++index) {
        begin(0U, 0U);
        bytes = bytes &&
                port_step(0xf441U, 0x600U, selects[index]) == PCFX_STEP_OK &&
                port_step(0xe041U, 0x604U, 0U) == PCFX_STEP_STOPPED &&
                machine->stop.cause == PCFX_FAULT_UNMAPPED_IO &&
                machine->stop.king_register == selects[index];
    }
    report_test("byte KING reads with nothing to report stop", bytes);

    begin(0U, 0U);
    passed = port_step(0xf441U, 0x600U, 0x0eU) == PCFX_STEP_OK &&
             port_step(0xe041U, 0x606U, 0U) == PCFX_STEP_STOPPED &&
             machine->stop.has_king_register &&
             machine->stop.king_register == 0x0eU;
    report_test("a KING memory byte read stops and names it", passed);

    begin(0U, 0U);
    attach_ports(0U);
    machine->king_select = 0x53U;
    report_test("an attached device owns a read with nothing to report",
                port_step(0xe441U, 0x604U, 0U) == PCFX_STEP_OK &&
                    ports.count == 1U && machine->gpr[2] != 0U);
}

static void test_king_dma_reads(void)
{
    static struct pcfx_machine other;
    bool passed;

    begin(0U, 0U);
    passed = king_reads(0x09U, 0x604U, 0U) && king_reads(0x0aU, 0x604U, 0U) &&
             king_reads(0x0bU, 0x604U, 0U);
    report_test("DMA registers read zero after reset", passed);

    passed = port_step(0xf441U, 0x600U, 0x09U) == PCFX_STEP_OK &&
             port_step(0xfc41U, 0x604U, 0xffffffffU) == PCFX_STEP_OK &&
             king_reads(0x09U, 0x604U, 0xffffU) &&
             king_reads(0x09U, 0x606U, 3U) &&
             port_step(0xf441U, 0x600U, 0x0aU) == PCFX_STEP_OK &&
             port_step(0xfc41U, 0x604U, 0xffffffffU) == PCFX_STEP_OK &&
             king_reads(0x0aU, 0x604U, 0xfffeU) &&
             king_reads(0x0aU, 0x606U, 3U);
    report_test("the DMA address and size read back masked", passed);

    passed = port_step(0xf441U, 0x604U, 0x1234U) == PCFX_STEP_OK &&
             king_reads(0x0aU, 0x604U, 0x1234U) &&
             king_reads(0x0aU, 0x606U, 3U) && king_reads(0x0bU, 0x606U, 0U);
    report_test("one half of the DMA size is replaced alone", passed);

    if (!pcfx_machine_reset(&other, rom, PCFX_ROM_SIZE)) {
        abort();
    }
    passed = other.king_dma_address == 0U && other.king_dma_size == 0U;
    begin(0U, 0U);
    report_test("DMA registers are per instance and reset to zero",
                passed && king_reads(0x09U, 0x604U, 0U) &&
                    king_reads(0x0aU, 0x604U, 0U));

    begin(0U, 0U);
    passed = port_step(0xf441U, 0x600U, 0x0bU) == PCFX_STEP_OK &&
             port_step(0xe041U, 0x604U, 0U) == PCFX_STEP_STOPPED &&
             machine->stop.king_register == 0x0bU;
    begin(0U, 0U);
    passed = passed &&
             port_step(0xf441U, 0x600U, 0x0bU) == PCFX_STEP_OK &&
             port_step(0xf441U, 0x604U, 1U) == PCFX_STEP_OK;
    report_test("byte DMA reads stop and a transfer start is accepted", passed);

    begin(0U, 0U);
    attach_ports(0U);
    machine->king_select = 0x0bU;
    report_test("an attached device owns the DMA status read",
                port_step(0xe441U, 0x604U, 0U) == PCFX_STEP_OK &&
                    ports.count == 1U && machine->gpr[2] != 0U);
}

/* A refused access at the built-in KING data port names the selected register.
 * No other stop does. */
static void test_king_register_report(void)
{
    /* Register 0x0B now accepts a low-half write, so the refused accesses use
     * the sub-channel control, which takes enables in either half, and the
     * KING memory read, which has no byte path. */
    static const struct {
        uint16_t first;
        uint32_t port;
        uint8_t select;
    } named[] = {
        {0xe041U, 0x604U, 0x0eU},
        {0xf441U, 0x606U, 0x08U}, {0xe041U, 0x606U, 0x0eU}
    };
    static const struct {
        uint16_t first;
        uint32_t address;
        enum pcfx_fault_cause cause;
    } unnamed[] = {
        {0xe441U, 0xe02U, PCFX_FAULT_UNMAPPED_IO},
        {0xc441U, 0x01000000U, PCFX_FAULT_UNMAPPED_LOAD},
        {0x6c00U, 0x604U, PCFX_FAULT_UNSUPPORTED_OPCODE}
    };
    bool passed = true;

    for (size_t index = 0U; index < 3U; ++index) {
        begin(0U, 0U);
        passed = passed &&
                 port_step(0xf441U, 0x600U, named[index].select) ==
                     PCFX_STEP_OK &&
                 port_step(named[index].first, named[index].port, 2U) ==
                     PCFX_STEP_STOPPED &&
                 machine->stop.has_king_register &&
                 machine->stop.king_register == named[index].select;
    }
    report_test("a refused KING data access names the register", passed);

    passed = port_step(0xf441U, 0x600U, 0x13U) == PCFX_STEP_STOPPED &&
             port_step(0xe441U, 0xe02U, 0U) == PCFX_STEP_STOPPED &&
             machine->stop.has_king_register &&
             machine->stop.king_register == 0x0eU &&
             machine->stop.address == 0x606U;
    report_test("a later step keeps the first named register", passed);

    begin(0U, 0U);
    report_test("reset clears the named register",
                !machine->stop.has_king_register &&
                    machine->stop.king_register == 0U);

    passed = true;
    for (size_t index = 0U; index < 3U; ++index) {
        begin(0U, 0U);
        passed = passed &&
                 port_step(0xf441U, 0x600U, 0x51U) == PCFX_STEP_OK &&
                 port_step(unnamed[index].first, unnamed[index].address, 0U) ==
                     PCFX_STEP_STOPPED &&
                 machine->stop.cause == unnamed[index].cause &&
                 !machine->stop.has_king_register;
    }
    report_test("other stops name no KING register", passed);

    begin(0U, 0U);
    attach_ports(1U);
    machine->king_select = 0x51U;
    report_test("a device refusal names no KING register",
                port_step(0xf441U, 0x604U, 0U) == PCFX_STEP_STOPPED &&
                    machine->stop.cause == PCFX_FAULT_UNMAPPED_IO &&
                    !machine->stop.has_king_register);
}

static bool drive_reads(unsigned select, uint32_t port, uint32_t expected)
{
    return king_reads(select, port, expected);
}

/* Selects the KING register, then writes a halfword to its data port. */
static bool drive_write(unsigned select, uint32_t value)
{
    return port_step(0xf441U, 0x600U, select) == PCFX_STEP_OK &&
           port_step(0xf441U, 0x604U, value) == PCFX_STEP_OK;
}

/* IN.H of the drive lines at port 0x602. */
static bool drive_lines(uint32_t lines)
{
    return port_step(0xe441U, 0x602U, 0x5a5aU) == PCFX_STEP_OK &&
           machine->gpr[2] == lines;
}

static bool drive_data(uint32_t byte)
{
    return port_step(0xf441U, 0x600U, 0x00U) == PCFX_STEP_OK &&
           port_step(0xe441U, 0x604U, 0x5a5aU) == PCFX_STEP_OK &&
           machine->gpr[2] == byte;
}

static bool drive_select(void)
{
    return drive_write(0x01U, 0x04U) && drive_write(0x01U, 0U);
}

/* One command byte: data lines, then an ACK pulse, checking the lines. */
static bool drive_send(uint32_t byte, uint32_t after)
{
    return drive_write(0x00U, byte) && drive_write(0x01U, 0x10U) &&
           drive_lines(0x48U) && drive_write(0x01U, 0U) && drive_lines(after);
}

/* Selects the drive and sends a block, expecting REQ between bytes and the
 * given lines after the last one. */
static bool drive_command(uint32_t operation, unsigned length, uint32_t after)
{
    bool passed = drive_select() && drive_lines(0x68U) &&
                  drive_send(operation, 0x68U);
    for (unsigned index = 1U; index + 1U < length; ++index) {
        passed = passed && drive_send(0U, 0x68U);
    }
    return passed && drive_send(0U, after);
}

/* Status byte, message byte zero, then bus free. */
static bool drive_finish(uint32_t status)
{
    return drive_lines(0x6cU) && drive_data(status) &&
           drive_write(0x01U, 0x10U) && drive_lines(0x4cU) &&
           drive_write(0x01U, 0U) && drive_lines(0x7cU) && drive_data(0U) &&
           drive_write(0x01U, 0x10U) && drive_lines(0x5cU) &&
           drive_write(0x01U, 0U) && drive_lines(0U);
}

/* Request sense: 18 bytes of data in, then good status. */
static bool drive_sense(uint8_t key, uint8_t code)
{
    bool passed = drive_command(0x03U, 6U, 0x64U);
    for (unsigned index = 0U; index < 18U; ++index) {
        uint8_t expected = index == 0U   ? 0x70U
                           : index == 2U ? key
                           : index == 7U ? 0x0aU
                           : index == 12U ? code
                                          : 0U;
        passed = passed && drive_lines(0x64U) && drive_data(expected) &&
                 drive_write(0x01U, 0x10U) && drive_lines(0x44U) &&
                 drive_write(0x01U, 0U);
    }
    return passed && drive_finish(0U);
}

/* The stop an OUT.H to port 0x604 must give with a register selected. */
static bool drive_refuses(unsigned select, uint32_t value)
{
    return port_step(0xf441U, 0x600U, select) == PCFX_STEP_OK &&
           port_step(0xf441U, 0x604U, value) == PCFX_STEP_STOPPED &&
           machine->stop.cause == PCFX_FAULT_UNMAPPED_IO &&
           machine->stop.address == 0x604U;
}

static bool port_reads(uint32_t port, uint32_t expected);

/* Request sense in transfer mode, expecting data in, with the receive
 * started. */
static bool drive_start_receive(void)
{
    return drive_command(0x00U, 6U, 0x6cU) && drive_finish(0x02U) &&
           drive_command(0x03U, 6U, 0x64U) && drive_write(0x03U, 1U) &&
           drive_write(0x02U, 2U) && drive_write(0x07U, 0U);
}

/* The received byte, taken at the high half of register 0x05. */
static bool drive_takes(uint32_t byte)
{
    return drive_reads(0x05U, 0x604U, 0x48U) &&
           drive_reads(0x05U, 0x606U, byte);
}

static void test_drive_receive(void)
{
    bool passed;

    begin(0U, 0U);
    passed = drive_start_receive() && port_reads(0xe00U, 0U);
    for (unsigned index = 0U; index < 18U; ++index) {
        uint8_t expected = index == 0U    ? 0x70U
                           : index == 2U  ? 0x02U
                           : index == 7U  ? 0x0aU
                           : index == 12U ? 0x0bU
                                          : 0U;
        passed = passed && drive_takes(expected);
    }
    /* Status is outside the expected phase, so its request interrupts. */
    passed = passed && drive_reads(0x05U, 0x604U, 0x10U) &&
             drive_reads(0x06U, 0x604U, 0U) && drive_lines(0x6cU) &&
             port_reads(0xe00U, 0x04U) &&
             port_step(0xf441U, 0x600U, 0x07U) == PCFX_STEP_OK &&
             port_reads(0x600U, 0x4007U) && port_reads(0x604U, 0xffU) &&
             port_reads(0xe00U, 0U) && drive_finish(0U);
    report_test("transfer mode receives the sense bytes and interrupts at "
                "status", passed);

    begin(0U, 0U);
    passed = drive_start_receive() && drive_takes(0x70U) &&
             drive_write(0x02U, 0U) && drive_reads(0x05U, 0x604U, 8U) &&
             drive_reads(0x05U, 0x606U, 0U) && drive_lines(0x64U);
    report_test("leaving transfer mode ends the receive", passed);

    begin(0U, 0U);
    passed = drive_command(0x03U, 6U, 0x64U) && drive_write(0x07U, 0U) &&
             drive_reads(0x05U, 0x604U, 0U) && drive_reads(0x05U, 0x606U, 0U) &&
             drive_lines(0x64U) && port_reads(0xe00U, 0U);
    report_test("without transfer mode a start receives nothing", passed);

    begin(0U, 0U);
    passed = drive_write(0x02U, 2U) && drive_write(0x07U, 0U) &&
             port_step(0xf441U, 0x600U, 0x05U) == PCFX_STEP_OK &&
             port_step(0xe441U, 0x606U, 0U) == PCFX_STEP_STOPPED &&
             machine->stop.cause == PCFX_FAULT_UNMAPPED_IO;
    report_test("taking a byte that is not there stops", passed);

    begin(0U, 0U);
    passed = drive_start_receive() && drive_write(0x01U, 0x80U) &&
             !machine->drive.receiving && !machine->drive.byte_ready &&
             !machine->drive.interrupt && machine->drive.received == 0U;
    report_test("a drive reset drops the receive", passed);

    begin(0U, 0U);
    passed = drive_write(0x03U, 1U) && drive_write(0x02U, 2U) &&
             drive_select() && port_reads(0xe00U, 0x04U);
    report_test("a request outside the expected phase interrupts", passed);
}

static void test_drive_refusal_report(void)
{
    bool passed;

    begin(0U, 0U);
    passed = drive_refuses(0x01U, 0x02U) && machine->stop.has_drive_refusal &&
             machine->stop.drive_atn && machine->stop.drive_command == 0U;
    report_test("a refused ATN write reports ATN", passed);

    begin(0U, 0U);
    passed = drive_command(0x01U, 6U, 0x6cU) && drive_finish(0x02U) &&
             drive_sense(0x05U, 0x20U);
    report_test("an unknown drive command reports 0x05/0x20", passed);

    begin(0U, 0U);
    passed = drive_refuses(0x04U, 0x02U) && !machine->stop.has_drive_refusal;
    report_test("other refused KING writes report no drive command", passed);
}

static void test_drive(void)
{
    static const struct {
        uint8_t operation;
        uint8_t length;
    } medium[] = {
        {0x00U, 6U}, {0x08U, 6U}, {0x0bU, 6U}, {0x1bU, 6U},
        {0x28U, 10U}, {0x2bU, 10U}, {0x43U, 10U}, {0x44U, 10U}
    };
    static const struct {
        uint8_t operation;
        uint8_t length;
    } unknown[] = {
        {0x25U, 10U}, {0x34U, 10U}, {0x42U, 10U}, {0x45U, 10U}, {0x47U, 10U},
        {0x48U, 10U}, {0x49U, 10U}, {0x4bU, 10U}, {0xa5U, 12U}, {0xa8U, 12U},
        {0xa9U, 12U}, {0xd2U, 10U}, {0xd8U, 10U}, {0xd9U, 10U}, {0xdaU, 10U},
        {0xdbU, 10U}, {0xdcU, 10U}, {0xddU, 10U}, {0xdeU, 10U}
    };
    static struct pcfx_machine other;
    bool passed;

    begin(0U, 0U);
    report_test("the drive bus is free after reset",
                drive_lines(0U) && drive_data(0U));

    begin(0U, 0U);
    passed = drive_write(0x00U, 0x80U) && drive_write(0x01U, 0x10U) &&
             drive_write(0x01U, 0U) && drive_write(0x03U, 2U) &&
             drive_lines(0U);
    report_test("without SEL the drive bus stays free", passed);

    begin(0U, 0U);
    passed = true;
    for (size_t index = 0U; index < sizeof(medium) / sizeof(medium[0]);
         ++index) {
        passed = passed &&
                 drive_command(medium[index].operation, medium[index].length,
                               0x6cU) &&
                 drive_finish(0x02U) && drive_sense(0x02U, 0x0bU);
    }
    report_test("medium commands report no disc through sense", passed);

    begin(0U, 0U);
    passed = true;
    for (size_t index = 0U; index < sizeof(unknown) / sizeof(unknown[0]);
         ++index) {
        passed = passed &&
                 drive_command(unknown[index].operation, unknown[index].length,
                               0x6cU) &&
                 drive_finish(0x02U) && drive_sense(0x05U, 0x20U);
    }
    report_test("commands outside the subset report 0x05/0x20", passed);

    passed = drive_sense(0U, 0U);
    report_test("request sense clears the pending sense", passed);

    begin(0U, 0U);
    passed = drive_command(0x1eU, 6U, 0x6cU) && drive_finish(0x02U) &&
             drive_sense(0x05U, 0x27U) && drive_sense(0U, 0U);
    report_test("prevent or allow removal is an illegal request", passed);

    begin(0U, 0U);
    passed = drive_select() &&
             port_step(0xf441U, 0x600U, 0x04U) == PCFX_STEP_OK &&
             port_step(0xe441U, 0x604U, 0x5a5aU) == PCFX_STEP_OK &&
             machine->gpr[2] == 0x68U &&
             port_step(0xe041U, 0x602U, 0x5a5aU) == PCFX_STEP_OK &&
             machine->gpr[2] == 0x68U;
    report_test("the lines read at register 4 and by byte", passed);

    begin(0U, 0U);
    passed = drive_select() && drive_write(0x01U, 0x80U) &&
             drive_lines(0x80U) && drive_write(0x00U, 0x55U) &&
             drive_data(0U) && drive_write(0x02U, 2U) &&
             drive_write(0x01U, 0U) && drive_lines(0U);
    report_test("a drive reset frees the bus and ignores writes", passed);

    begin(0U, 0U);
    passed = drive_write(0x00U, 0x33U) &&
             port_step(0xf441U, 0x606U, 0xffffU) == PCFX_STEP_OK &&
             drive_data(0x33U) && drive_write(0x02U, 1U) &&
             drive_write(0x03U, 7U);
    report_test("drive high halves and idle mode values are ignored", passed);

    if (!pcfx_machine_reset(&other, rom, PCFX_ROM_SIZE)) {
        abort();
    }
    begin(0U, 0U);
    passed = drive_select() && other.drive.phase == PCFX_DRIVE_BUS_FREE &&
             !other.drive.req;
    begin(0U, 0U);
    report_test("the drive is per instance and reset frees its bus",
                passed && drive_lines(0U));

    begin(0U, 0U);
    passed = drive_refuses(0x01U, 0x02U);
    for (unsigned select = 0x04U; select <= 0x06U; ++select) {
        begin(0U, 0U);
        passed = passed && drive_refuses(select, 0U);
    }
    report_test("ATN and writes of registers 04 to 06 stop", passed);

    passed = true;
    for (size_t index = 0U; index < 3U; ++index) {
        static const struct {
            uint8_t operation;
            uint8_t length;
        } unmodeled[] = {{0x25U, 10U}, {0xd8U, 10U}, {0xffU, 10U}};
        begin(0U, 0U);
        passed = passed &&
                 drive_command(unmodeled[index].operation,
                               unmodeled[index].length, 0x6cU) &&
                 drive_finish(0x02U) && drive_sense(0x05U, 0x20U);
    }
    report_test("an unmodeled drive command reports 0x05/0x20", passed);

    /* Registers 01 to 03 read back; 05 and 06 follow the bus. */
    begin(0U, 0U);
    passed = drive_reads(0x01U, 0x604U, 0U) && drive_reads(0x02U, 0x604U, 0U) &&
             drive_reads(0x03U, 0x604U, 0U) && drive_reads(0x05U, 0x604U, 8U) &&
             drive_reads(0x05U, 0x606U, 0U) && drive_reads(0x06U, 0x604U, 0U) &&
             drive_reads(0x07U, 0x604U, 0xffU) &&
             drive_reads(0x07U, 0x606U, 0xffU);
    report_test("an untouched drive reads its idle values", passed);

    begin(0U, 0U);
    passed = drive_write(0x01U, 0x7dU) && drive_reads(0x01U, 0x604U, 0x15U) &&
             drive_reads(0x01U, 0x606U, 0U) && drive_write(0x02U, 0xf5U) &&
             drive_reads(0x02U, 0x604U, 0xf5U) && drive_write(0x03U, 0xffU) &&
             drive_reads(0x03U, 0x604U, 7U) && drive_write(0x00U, 0x5aU) &&
             drive_reads(0x00U, 0x606U, 0x5aU);
    report_test("drive console, mode and expected phase read back", passed);

    begin(0U, 0U);
    passed = drive_select() && drive_reads(0x05U, 0x604U, 0U) &&
             drive_write(0x03U, 2U) && drive_reads(0x05U, 0x604U, 8U) &&
             drive_write(0x01U, 0x10U) && drive_reads(0x05U, 0x604U, 9U);
    report_test("register 05 reports ACK and a phase match", passed);

    passed = drive_write(0x02U, 1U) && drive_write(0x01U, 0x80U) &&
             drive_reads(0x01U, 0x604U, 0x80U) &&
             drive_reads(0x02U, 0x604U, 0U) && drive_reads(0x03U, 0x604U, 0U) &&
             drive_reads(0x05U, 0x604U, 0U);
    report_test("a drive reset clears what the registers read", passed);

    begin(0U, 0U);
    passed = drive_select();
    for (unsigned index = 0U; index < 6U; ++index) {
        passed = passed && drive_write(0x00U, 0U) &&
                 drive_write(0x01U, 0x10U) &&
                 (index == 5U || drive_write(0x01U, 0U));
    }
    passed = passed && drive_write(0x01U, 0x80U) &&
             drive_write(0x01U, 0U) && machine->drive.command_length == 0U &&
             drive_command(0x00U, 6U, 0x6cU) && drive_finish(0x02U);
    report_test("a drive reset drops a partial command", passed);

    begin(0xe441U, 0U);
    attach_ports(0U);
    machine->gpr[1] = 0x602U;
    report_test("an attached port device owns the drive lines",
                pcfx_machine_step(machine) == PCFX_STEP_OK &&
                    ports.count == 1U);
}

/* OUT.W of the KING memory write address, leaving the data register selected. */
static bool king_write_at(uint32_t address)
{
    return port_step(0xf441U, 0x600U, 0x0dU) == PCFX_STEP_OK &&
           port_step(0xfc41U, 0x604U, address) == PCFX_STEP_OK &&
           port_step(0xf441U, 0x600U, 0x0eU) == PCFX_STEP_OK;
}

static void test_king_memory(void)
{
    static struct pcfx_machine other;
    bool passed;

    begin(0U, 0U);
    passed = king_write_at(UINT32_C(0x00040000)) &&
             port_step(0xf441U, 0x604U, 0x1234U) == PCFX_STEP_OK &&
             port_step(0xf441U, 0x606U, 0x5678U) == PCFX_STEP_OK &&
             machine->king_memory[0][0] == 0x1234U &&
             machine->king_memory[0][1] == 0x5678U &&
             machine->king_write_address == UINT32_C(0x00040002);
    report_test("KING memory halfword writes advance by the step", passed);

    passed = port_step(0xfc41U, 0x604U, 0xbeefcafeU) == PCFX_STEP_OK &&
             machine->king_memory[0][2] == 0xcafeU &&
             machine->king_memory[0][3] == 0xbeefU &&
             machine->king_write_address == UINT32_C(0x00040004);
    report_test("a KING memory word write stores two halfwords", passed);

    begin(0U, 0U);
    passed = king_write_at(UINT32_C(0x80040000)) &&
             port_step(0xf441U, 0x604U, 0x2222U) == PCFX_STEP_OK &&
             machine->king_memory[1][0] == 0x2222U &&
             machine->king_memory[0][0] == 0U &&
             machine->king_write_address == UINT32_C(0x80040001);
    report_test("write address bit 31 picks the KING memory page", passed);

    begin(0U, 0U);
    passed = king_write_at(UINT32_C(0x0ffc0000)) &&
             port_step(0xf441U, 0x604U, 0x3333U) == PCFX_STEP_OK &&
             machine->king_memory[0][0] == 0x3333U &&
             machine->king_write_address == UINT32_C(0x0ffdffff);
    report_test("a negative step wraps inside 17 bits", passed);

    begin(0U, 0U);
    passed = king_write_at(UINT32_C(0x0007ffff)) &&
             port_step(0xf441U, 0x604U, 0x4444U) == PCFX_STEP_OK &&
             machine->king_memory[0][0x3ffff] == 0x4444U &&
             machine->king_write_address == UINT32_C(0x00060000);
    report_test("the last KING memory index keeps the upper bits", passed);

    begin(0U, 0U);
    passed = king_write_at(0U) &&
             port_step(0xf441U, 0x604U, 0x5555U) == PCFX_STEP_OK &&
             port_step(0xf441U, 0x604U, 0x6666U) == PCFX_STEP_OK &&
             machine->king_memory[0][0] == 0x6666U &&
             machine->king_write_address == 0U;
    report_test("a zero step rewrites one halfword", passed);

    passed = port_step(0xf041U, 0x604U, 0xabcdU) == PCFX_STEP_OK &&
             machine->king_memory[0][0] == 0x00cdU;
    report_test("a KING memory byte write is zero extended", passed);

    if (!pcfx_machine_reset(&other, rom, PCFX_ROM_SIZE)) {
        abort();
    }
    report_test("another instance keeps its own KING memory",
                other.king_memory[0][0] == 0U && other.king_write_address == 0U);

    passed = king_write_at(UINT32_C(0x80040000)) &&
             port_step(0xf441U, 0x604U, 0x7777U) == PCFX_STEP_OK;
    begin(0U, 0U);
    report_test("reset blanks KING memory and its write address",
                passed && machine->king_write_address == 0U &&
                    machine->king_memory[0][0] == 0U &&
                    machine->king_memory[1][0] == 0U);

    passed = true;
    for (size_t index = 0U; index < 3U; ++index) {
        static const struct {
            uint16_t first;
            uint32_t port;
        } stops[] = {{0xf041U, 0x605U}, {0xe041U, 0x604U}, {0xe041U, 0x606U}};
        begin(0U, 0U);
        passed = passed && king_write_at(0U) &&
                 port_step(stops[index].first, stops[index].port, 0U) ==
                     PCFX_STEP_STOPPED &&
                 machine->stop.cause == PCFX_FAULT_UNMAPPED_IO &&
                 machine->stop.address == stops[index].port &&
                 machine->king_write_address == 0U &&
                 machine->king_read_address == 0U;
    }
    report_test("KING memory byte reads and odd byte writes stop", passed);
}

/* The port carries only the access width. */
static void test_king_write_width(void)
{
    begin(0U, 0U);
    report_test("a halfword port write keeps only its halfword",
                port_step(0xf441U, 0x600U, 0x0dU) == PCFX_STEP_OK &&
                    port_step(0xf441U, 0x604U, 0xffff1234U) == PCFX_STEP_OK &&
                    machine->king_write_address == 0x1234U);
}

/* OUT.W of the KING memory read address, leaving the data register selected. */
static bool king_read_at(uint32_t address)
{
    return port_step(0xf441U, 0x600U, 0x0cU) == PCFX_STEP_OK &&
           port_step(0xfc41U, 0x604U, address) == PCFX_STEP_OK &&
           port_step(0xf441U, 0x600U, 0x0eU) == PCFX_STEP_OK;
}

static bool king_memory_reads(uint32_t port, uint32_t expected)
{
    return port_step(0xe441U, port, 0x5a5a5a5aU) == PCFX_STEP_OK &&
           machine->gpr[2] == expected;
}

static void test_king_memory_reads(void)
{
    bool passed;

    begin(0U, 0U);
    passed = port_step(0xf441U, 0x600U, 0x0eU) == PCFX_STEP_OK &&
             king_memory_reads(0x604U, 0U) && machine->king_read_address == 0U;
    report_test("fresh KING memory reads zero", passed);

    /* Written through 0x0D and read back through 0x0C, at step 1. */
    passed = king_write_at(UINT32_C(0x00040000)) &&
             port_step(0xfc41U, 0x604U, 0xbeefcafeU) == PCFX_STEP_OK &&
             king_read_at(UINT32_C(0x00040000)) &&
             king_memory_reads(0x604U, 0xcafeU) && king_memory_reads(0x606U, 0xbeefU) &&
             machine->king_read_address == UINT32_C(0x00040002) &&
             machine->king_write_address == UINT32_C(0x00040002);
    report_test("KING memory reads what was written, by either port", passed);

    passed = king_read_at(UINT32_C(0x00040000)) &&
             port_step(0xec41U, 0x604U, 0x5a5a5a5aU) == PCFX_STEP_OK &&
             machine->gpr[2] == 0xbeefcafeU;
    report_test("a KING memory word read takes two halfwords", passed);

    begin(0U, 0U);
    passed = king_write_at(UINT32_C(0x80000001)) &&
             port_step(0xf441U, 0x604U, 0x1111U) == PCFX_STEP_OK &&
             king_read_at(UINT32_C(0x00000001)) && king_memory_reads(0x604U, 0U) &&
             king_read_at(UINT32_C(0x80000001)) && king_memory_reads(0x604U, 0x1111U);
    report_test("read address bit 31 picks the KING memory page", passed);

    begin(0U, 0U);
    passed = king_read_at(UINT32_C(0x0ffc0000)) && king_memory_reads(0x604U, 0U) &&
             machine->king_read_address == UINT32_C(0x0ffdffff) &&
             king_read_at(UINT32_C(0x0007ffff)) && king_memory_reads(0x604U, 0U) &&
             machine->king_read_address == UINT32_C(0x00060000);
    report_test("the KING read step is signed and wraps inside 17 bits",
                passed);

    begin(0U, 0U);
    report_test("reset clears the KING read address",
                machine->king_read_address == 0U);
}

static void test_bus_reset_port(void)
{
    begin(0U, 0U);
    report_test("the external bus reset port takes writes",
                port_step(0xf441U, 0x700U, 0xffffU) == PCFX_STEP_OK &&
                    port_step(0xf041U, 0x700U, 1U) == PCFX_STEP_OK);
    report_test("bus reset neighbours and reads still stop",
                port_stops(0xf041U, 0x701U, 0x701U) &&
                    port_stops(0xf441U, 0x702U, 0x702U) &&
                    port_stops(0xe441U, 0x700U, 0x700U) &&
                    port_stops(0xe041U, 0x700U, 0x700U));
}

static void test_backup_control_port(void)
{
    begin(0U, 0U);
    report_test("the backup memory control port takes writes",
                port_step(0xf441U, 0xc80U, 0xffffU) == PCFX_STEP_OK &&
                    port_step(0xf041U, 0xc80U, 1U) == PCFX_STEP_OK);
    report_test("backup control neighbours and reads still stop",
                port_stops(0xf041U, 0xc81U, 0xc81U) &&
                    port_stops(0xf441U, 0xc82U, 0xc82U) &&
                    port_stops(0xf441U, 0xc00U, 0xc00U) &&
                    port_stops(0xe441U, 0xc80U, 0xc80U) &&
                    port_stops(0xe041U, 0xc80U, 0xc80U));
}

static bool all_bytes(const uint8_t *bytes, uint8_t value)
{
    for (size_t index = 0U; index < PCFX_BACKUP_SIZE; ++index) {
        if (bytes[index] != value) {
            return false;
        }
    }
    return true;
}

/* A load that must succeed and leave the expected word in r2. */
static bool loads(uint16_t first, uint32_t address, uint32_t expected)
{
    return port_step(first, address, 0U) == PCFX_STEP_OK &&
           machine->gpr[2] == expected;
}

static bool stores(uint16_t first, uint32_t address, uint32_t value)
{
    return port_step(first, address, value) == PCFX_STEP_OK;
}

static void test_backup_blank(void)
{
    struct pcfx_machine *other =
        (struct pcfx_machine *)calloc(1U, sizeof(*other));
    bool passed;

    if (other == NULL) {
        abort();
    }
    begin(0U, 0U);
    memset(machine->backup_internal, 0xa5, PCFX_BACKUP_SIZE);
    memset(machine->backup_external, 0xa5, PCFX_BACKUP_SIZE);
    machine->backup_control = 3U;
    begin(0U, 0U);
    report_test("every backup memory byte is zero after reset",
                all_bytes(machine->backup_internal, 0U) &&
                    all_bytes(machine->backup_external, 0U) &&
                    machine->backup_control == 0U);

    passed = pcfx_machine_reset(other, rom, PCFX_ROM_SIZE) &&
             stores(0xf441U, 0xc80U, 3U) &&
             stores(0xd441U, 0xe0000000U, 0x5aU) &&
             stores(0xd441U, 0xe8000000U, 0x5aU) &&
             machine->backup_internal[0] == 0x5aU &&
             all_bytes(other->backup_internal, 0U) &&
             all_bytes(other->backup_external, 0U) &&
             other->backup_control == 0U;
    report_test("backup memory belongs to one instance", passed);
    free(other);
}

/* Port 0xC80 bit 0 enables internal writes and bit 1 external ones. */
static void test_backup_gating(void)
{
    static const uint16_t widths[3] = {0xd041U, 0xd441U, 0xdc41U};
    bool passed = true;

    for (uint32_t enabled = 0U; enabled < 4U; ++enabled) {
        for (size_t index = 0U; index < 3U; ++index) {
            begin(0U, 0U);
            passed = passed && stores(0xf441U, 0xc80U, 0xfffcU | enabled) &&
                     machine->backup_control == enabled &&
                     stores(widths[index], 0xe0000000U, 0x5aU) &&
                     stores(widths[index], 0xe8000000U, 0x5aU) &&
                     machine->backup_internal[0] ==
                         ((enabled & 1U) != 0U ? 0x5aU : 0U) &&
                     machine->backup_external[0] ==
                         ((enabled & 2U) != 0U ? 0x5aU : 0U);
        }
    }
    report_test("only an enabled backup memory changes", passed);

    begin(0U, 0U);
    machine->backup_internal[0] = 0x11U;
    machine->backup_external[0] = 0x22U;
    report_test("disabled backup memory still reads",
                loads(0xc441U, 0xe0000000U, 0x11U) &&
                    loads(0xc441U, 0xe8000000U, 0x22U));
}

static void test_backup_access(void)
{
    static const uint32_t bases[2] = {0xe0000000U, 0xe8000000U};
    static const uint32_t ends[2] = {0xe7fffffcU, 0xe9fffffcU};
    bool passed = true;

    for (size_t index = 0U; index < 2U; ++index) {
        uint32_t base = bases[index];
        uint32_t end = ends[index];
        uint8_t *bytes;
        begin(0U, 0U);
        bytes = index == 0U ? machine->backup_internal
                            : machine->backup_external;
        passed = passed && stores(0xf441U, 0xc80U, 3U) &&
                 /* Byte */
                 stores(0xd041U, base + 4U, 0x181U) && bytes[2] == 0x81U &&
                 loads(0xc041U, base + 4U, 0xffffff81U) &&
                 /* Halfword keeps the low byte and reads a zero upper one. */
                 stores(0xd441U, base + 6U, 0x12b4U) && bytes[3] == 0xb4U &&
                 loads(0xc441U, base + 6U, 0x000000b4U) &&
                 /* Word is two halfwords. */
                 stores(0xdc41U, base + 8U, 0x12345678U) &&
                 bytes[4] == 0x78U && bytes[5] == 0x34U &&
                 loads(0xcc41U, base + 8U, 0x00340078U) &&
                 /* Mirrors every 0x10000. */
                 loads(0xc441U, base + 0x10006U, 0x000000b4U) &&
                 stores(0xd441U, base + 0x20000U, 0x66U) &&
                 bytes[0] == 0x66U &&
                 /* The last word of the range. */
                 stores(0xdc41U, end, 0x009a0078U) &&
                 bytes[PCFX_BACKUP_SIZE - 2U] == 0x78U &&
                 bytes[PCFX_BACKUP_SIZE - 1U] == 0x9aU &&
                 loads(0xcc41U, end, 0x009a0078U) &&
                 loads(0xc441U, end + 2U, 0x0000009aU);
    }
    report_test("backup memory round trips at each width", passed);

    begin(0U, 0U);
    passed = stores(0xf441U, 0xc80U, 3U) &&
             stores(0xd041U, 0xe0000004U, 0x21U) &&
             stores(0xd041U, 0xe0000005U, 0x42U) &&
             machine->backup_internal[2] == 0x21U &&
             loads(0xc041U, 0xe0000005U, 0xffffffffU) &&
             loads(0xc041U, 0xe7ffffffU, 0xffffffffU);
    report_test("odd internal backup bytes read ones and keep nothing",
                passed);

    passed = stores(0xd041U, 0xe8000005U, 0x42U) &&
             machine->backup_external[2] == 0x42U &&
             loads(0xc041U, 0xe8000004U, 0x42U) &&
             loads(0xc041U, 0xe8000005U, 0x42U) &&
             stores(0xd041U, 0xe9ffffffU, 0x17U) &&
             machine->backup_external[PCFX_BACKUP_SIZE - 1U] == 0x17U &&
             loads(0xc041U, 0xe9ffffffU, 0x17U);
    report_test("odd external backup bytes reach the even byte", passed);
}

static void test_backup_bounds(void)
{
    static const uint32_t outside[2] = {0xdffffffeU, 0xf0000000U};
    bool passed = true;

    for (size_t index = 0U; index < 2U; ++index) {
        begin(0xc441U, 0U);
        machine->backup_control = 3U;
        machine->gpr[1] = outside[index];
        passed = passed && stops_at_address(PCFX_FAULT_UNMAPPED_LOAD, 0x31U,
                                            outside[index]);
        begin(0xd441U, 0U);
        machine->backup_control = 3U;
        machine->gpr[1] = outside[index];
        machine->gpr[2] = 0x5aU;
        passed = passed &&
                 stops_at_address(PCFX_FAULT_UNMAPPED_STORE, 0x35U,
                                  outside[index]) &&
                 all_bytes(machine->backup_internal, 0U) &&
                 all_bytes(machine->backup_external, 0U);
    }
    report_test("accesses beside backup memory still stop", passed);

    begin(0U, 0U);
    machine->pc = 0xe0000000U;
    report_test("a fetch from backup memory stops",
                pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
                    machine->stop.cause == PCFX_FAULT_UNMAPPED_FETCH &&
                    machine->stop.address == 0xe0000000U);
}

/* Data loads from 0xea000000 to 0xefffffff read all ones. */
static void test_unused_range_loads(void)
{
    static const uint16_t widths[3] = {0xc041U, 0xc441U, 0xcc41U};
    static const uint32_t last[3] = {
        0xefffffffU, 0xeffffffeU, 0xeffffffcU
    };
    static const uint16_t stored[3] = {0xd041U, 0xd441U, 0xdc41U};
    static const uint16_t store_opcodes[3] = {0x34U, 0x35U, 0x37U};
    bool passed = true;
    bool stopped = true;

    for (size_t index = 0U; index < 3U; ++index) {
        begin(0U, 0U);
        passed = passed && loads(widths[index], 0xea000000U, 0xffffffffU) &&
                 loads(widths[index], last[index], 0xffffffffU);
        begin(stored[index], 0U);
        machine->gpr[1] = 0xea000000U;
        stopped = stopped &&
                  stops_at_address(PCFX_FAULT_UNMAPPED_STORE,
                                   store_opcodes[index], 0xea000000U);
    }
    report_test("loads above backup memory read all ones", passed);
    begin(0xc041U, 0U);
    machine->gpr[1] = 0xf0000000U;
    stopped = stopped && stops_at_address(PCFX_FAULT_UNMAPPED_LOAD, 0x30U,
                                          0xf0000000U);
    report_test("stores there and loads past it still stop", stopped);
}

/* Ports 0x400 and 0x500 latch a video controller register number. */
static void test_vdc_select(void)
{
    bool passed = true;

    for (unsigned chip = 0U; chip < 2U; ++chip) {
        uint32_t port = 0x400U + chip * 0x100U;
        begin(0U, 0U);
        passed = passed && machine->vdc_select[chip] == 0U &&
                 stores(0xf441U, port, 0x0000ffffU) &&
                 machine->vdc_select[chip] == 0x1fU &&
                 stores(0xf041U, port, 0x25U) &&
                 machine->vdc_select[chip] == 0x05U &&
                 machine->vdc_select[chip ^ 1U] == 0U;
        begin(0U, 0U);
        passed = passed && machine->vdc_select[chip] == 0U;
    }
    report_test("each video controller keeps a five-bit register select",
                passed);
    report_test("video controller neighbours and reads still stop",
                port_stops(0xf441U, 0x402U, 0x402U) &&
                    port_stops(0xf041U, 0x401U, 0x401U) &&
                    port_stops(0xf441U, 0x408U, 0x408U) &&
                    port_stops(0xe441U, 0x402U, 0x402U) &&
                    port_stops(0xe041U, 0x501U, 0x501U));
    begin(0xf441U, 0U);
    attach_ports(0U);
    machine->gpr[1] = 0x400U;
    machine->gpr[2] = 5U;
    report_test("an attached port device owns the video controller ports",
                pcfx_machine_step(machine) == PCFX_STEP_OK &&
                    ports.count == 1U && machine->vdc_select[0] == 0U);
}

/* Data writes are accepted only for registers that merely keep the value. */
static void test_vdc_data(void)
{
    bool passed = true;
    bool refused = true;

    for (unsigned chip = 0U; chip < 2U; ++chip) {
        uint32_t select_port = 0x400U + chip * 0x100U;
        uint32_t data_port = select_port + 4U;
        for (unsigned select = 0U; select < 32U; ++select) {
            /* 00 02 05-13: address, video memory data, control, scroll,
             * timing, transfer control, addresses and copy length. */
            bool latch = select == 0U || select == 2U ||
                         (select >= 5U && select <= 0x13U);
            uint32_t enabling = select == 0x05U ? 0x07U : 0U;
            begin(0U, 0U);
            passed = stores(0xf441U, select_port, select) && passed;
            if (latch) {
                passed = passed &&
                         stores(0xf441U, data_port, 0xffffU & ~enabling) &&
                         stores(0xf041U, data_port, 0U) &&
                         machine->vdc_select[chip] == select;
            } else {
                refused = refused &&
                          port_step(0xf441U, data_port, 0U) ==
                              PCFX_STEP_STOPPED &&
                          machine->stop.cause == PCFX_FAULT_UNMAPPED_IO &&
                          machine->stop.address == data_port;
            }
            for (uint32_t bit = 1U; bit < 32U; bit <<= 1) {
                if ((enabling & bit) != 0U) {
                    begin(0U, 0U);
                    refused = refused &&
                              stores(0xf441U, select_port, select) &&
                              port_step(0xf441U, data_port, bit) ==
                                  PCFX_STEP_STOPPED &&
                              machine->stop.address == data_port;
                }
            }
        }
    }
    report_test("video controller latch-only registers take data writes",
                passed);
    report_test("every other video register and enabling value stops",
                refused);

    passed = true;
    {
        static const struct {
            uint16_t first;
            uint32_t port;
        } stops[] = {
            {0xf041U, 0x405U}, {0xf441U, 0x406U},
            {0xe441U, 0x404U}, {0xe041U, 0x504U}
        };
        for (size_t index = 0U; index < 4U; ++index) {
            passed = passed && port_stops(stops[index].first,
                                          stops[index].port,
                                          stops[index].port);
        }
    }
    report_test("video data neighbours and reads still stop", passed);
}

/* With every enable clear and no transfer or VRAM access, a video controller status read is zero. */
static void test_vdc_status(void)
{
    static const uint16_t reads[2] = {0xe041U, 0xe441U};
    static const uint16_t enables[2][2] = {{0x05U, 0x04U}, {0x05U, 0x01U}};
    bool passed = true;
    bool refused = true;

    for (uint32_t port = 0x400U; port <= 0x500U; port += 0x100U) {
        for (size_t index = 0U; index < 2U; ++index) {
            begin(0U, 0U);
            /* An accepted control write does not change the status. */
            passed = passed && stores(0xf441U, port, 5U) &&
                     stores(0xf441U, port + 4U, 0xfff0U) &&
                     port_step(reads[index], port, 0x5aU) == PCFX_STEP_OK &&
                     machine->gpr[2] == 0U &&
                     port_step(reads[index], port, 0x5aU) == PCFX_STEP_OK &&
                     machine->gpr[2] == 0U;
        }
        for (size_t index = 0U; index < 2U; ++index) {
            begin(0U, 0U);
            refused = refused && stores(0xf441U, port, enables[index][0]) &&
                      port_step(0xf441U, port + 4U, enables[index][1]) ==
                          PCFX_STEP_STOPPED;
        }
    }
    report_test("video controller status reads zero", passed);
    report_test("an event enable stops before the status could change",
                refused);
    report_test("video status neighbours still stop",
                port_stops(0xe441U, 0x402U, 0x402U) &&
                    port_stops(0xe041U, 0x401U, 0x401U) &&
                    port_stops(0xe441U, 0x608U, 0x608U) &&
                    port_stops(0xec41U, 0x400U, 0x402U));
    begin(0xe441U, 0U);
    attach_ports(1U);
    machine->gpr[1] = 0x400U;
    report_test("an attached port device owns the video status read",
                stops_at_address(PCFX_FAULT_UNMAPPED_IO, 0x39U, 0x400U) &&
                    ports.count == 1U);
}

/* The RAINBOW registers only keep values for the decoder. */
static void test_rainbow_ports(void)
{
    bool passed = true;

    for (uint32_t port = 0x200U; port <= 0x216U; port += 2U) {
        begin(0U, 0U);
        passed = passed && stores(0xf441U, port, 0xffffU) &&
                 stores(0xf041U, port, 0xffU);
    }
    report_test("the decoder register ports take writes", passed);
    report_test("decoder neighbours, mirrors and reads still stop",
                port_stops(0xf041U, 0x201U, 0x201U) &&
                    port_stops(0xf441U, 0x1feU, 0x1feU) &&
                    port_stops(0xf441U, 0x218U, 0x218U) &&
                    port_stops(0xf441U, 0x220U, 0x220U) &&
                    port_stops(0xe441U, 0x204U, 0x204U) &&
                    port_stops(0xe041U, 0x200U, 0x200U));
    begin(0xf441U, 0U);
    attach_ports(1U);
    machine->gpr[1] = 0x204U;
    report_test("an attached port device owns the decoder ports",
                stops_at_address(PCFX_FAULT_UNMAPPED_IO, 0x3dU, 0x204U) &&
                    ports.count == 1U);
}

/* Sound register writes change only what is heard. */
static void test_sound_ports(void)
{
    bool passed = true;

    begin(0U, 0U);
    for (uint32_t port = 0x100U; port < 0x140U; port += 2U) {
        passed = passed &&
                 port_step(0xf441U, port, 0xffffU) == PCFX_STEP_OK &&
                 port_step(0xf041U, port, 0xffU) == PCFX_STEP_OK;
    }
    report_test("sound register writes are accepted", passed);
    report_test("sound port neighbours and reads still stop",
                port_stops(0xf041U, 0x101U, 0x101U) &&
                    port_stops(0xf441U, 0x0feU, 0x0feU) &&
                    port_stops(0xf441U, 0x140U, 0x140U) &&
                    port_stops(0xe441U, 0x100U, 0x100U) &&
                    port_stops(0xe041U, 0x120U, 0x120U));

    begin(0xf041U, 0U);
    attach_ports(1U);
    machine->gpr[1] = 0x102U;
    report_test("an attached port device owns the sound write",
                pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
                    ports.count == 1U);
}

static void test_jal_and_reti(void)
{
    bool passed;

    begin(0xafffU, 0xff00U); /* JAL -0x100 */
    set_flags(FLAGS_ALL);
    report_test("JAL links r31 and jumps",
                pcfx_machine_step(machine) == PCFX_STEP_OK &&
                    machine->gpr[31] == PCFX_RESET_PC + 4U &&
                    machine->pc == PCFX_RESET_PC - 0x100U &&
                    get_flags() == FLAGS_ALL);

    begin(0x6400U, 0U); /* Reset leaves PSW NP set. */
    machine->system_register[0] = 0x2000U;
    machine->system_register[1] = 0U;
    machine->system_register[2] = 0x1001U;
    machine->system_register[3] = 0x0004000fU;
    passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->pc == 0x1000U && get_flags() == FLAGS_ALL &&
             pcfx_machine_read_system_register(machine, 5U) == 0x0004000fU;
    report_test("RETI with NP set restores FEPC and FEPSW", passed);

    begin(0x6400U, 0U);
    machine->system_register[5] = 0U;
    machine->system_register[0] = 0x2000U;
    machine->system_register[1] = 0x5U;
    machine->system_register[2] = 0x1000U;
    machine->system_register[3] = 0xaU;
    set_flags(FLAG_CY | FLAG_S);
    passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->pc == 0x2000U && get_flags() == (FLAG_Z | FLAG_OV) &&
             pcfx_machine_read_system_register(machine, 5U) == 0x5U;
    report_test("RETI with NP clear restores EIPC and EIPSW", passed);
}

/* Every first halfword, with a zero second halfword, either steps or stops
 * for a stated reason without changing state. */
static void test_halfword_sweep(void)
{
    uint32_t registers[32];
    uint32_t system_registers[32];
    bool passed = true;

    begin(0U, 0U);
    memcpy(system_registers, machine->system_register,
           sizeof(system_registers));
    /* Non-zero multiples of 0x40 in RAM: valid addresses, non-zero divisors
     * and no CHCW dump or restore command. */
    registers[0] = 0U;
    for (unsigned index = 1U; index < 32U; ++index) {
        registers[index] = 0x40U * index;
    }
    for (uint32_t first = 0U; passed && first <= 0xffffU; ++first) {
        unsigned opcode = (unsigned)(first >> 10);
        unsigned reg1 = (unsigned)(first & 31U);
        bool excluded = opcode == 0x16U || opcode == 0x18U ||
                        opcode == 0x1bU ||
                        opcode == 0x1eU || opcode == 0x1fU ||
                        opcode == 0x32U || opcode == 0x36U ||
                        opcode == 0x3aU || opcode == 0x3eU;
        bool zero_divide =
            (opcode == 0x09U || opcode == 0x0bU) && reg1 == 0U;

        put_halfword(PCFX_RESET_PC, (uint16_t)first);
        machine->pc = PCFX_RESET_PC;
        memcpy(machine->gpr, registers, sizeof(registers));
        memcpy(machine->system_register, system_registers,
               sizeof(system_registers));
        set_flags(0U);
        machine->stopped = false;
        machine->halted = false;
        memset(&machine->stop, 0, sizeof(machine->stop));
        attach_ports(0U);

        if (excluded || zero_divide) {
            passed = stops_unchanged(zero_divide
                                         ? PCFX_FAULT_ZERO_DIVIDE
                                         : PCFX_FAULT_UNSUPPORTED_OPCODE,
                                     opcode);
        } else {
            passed = pcfx_machine_step(machine) == PCFX_STEP_OK;
        }
        passed = passed && machine->gpr[0] == 0U;
        if (!passed) {
            fprintf(stderr, "# halfword 0x%04" PRIx32 "\n", first);
        }
    }
    report_test("all 65536 first halfwords step or stop cleanly", passed);
}

struct cost_vector {
    uint16_t first;
    uint16_t second;
    uint32_t base;  /* r1 */
    unsigned flags;
    bool ports;
    uint32_t ticks;
};

/* Every row of the declared cost table, one literal halfword each. */
static void test_instruction_costs(void)
{
    static const struct cost_vector costs[] = {
        {0x0041U, 0U, 1U, 0U, false, 1U},          /* MOV */
        {0xa041U, 0U, 1U, 0U, false, 1U},          /* MOVEA */
        {0x2041U, 0U, 1U, 0U, false, 13U},         /* MUL */
        {0x2841U, 0U, 1U, 0U, false, 13U},         /* MULU */
        {0x2441U, 0U, 1U, 0U, false, 38U},         /* DIV */
        {0x2c41U, 0U, 1U, 0U, false, 36U},         /* DIVU */
        {0x1801U, 0U, 0U, 0U, false, 3U},          /* JMP */
        {0x6400U, 0U, 0U, 0U, false, 10U},         /* RETI */
        {0x7040U, 0U, 0U, 0U, false, 1U},          /* LDSR */
        {0x7440U, 0U, 0U, 0U, false, 1U},          /* STSR */
        {0xa800U, 0x0010U, 0U, 0U, false, 3U},     /* JR */
        {0xac00U, 0x0010U, 0U, 0U, false, 3U},     /* JAL */
        {0x6800U, 0U, 0U, 0U, false, 1U},          /* HALT */
        {0x8404U, 0U, 0U, FLAG_Z, false, 3U},      /* BE taken */
        {0x8404U, 0U, 0U, 0U, false, 1U},          /* BE not taken */
        {0x8a04U, 0U, 0U, 0U, false, 3U},          /* BR */
        {0x9a00U, 0U, 0U, 0U, false, 1U},          /* never */
        {0xc041U, 0U, 0x100U, 0U, false, 3U},      /* LD.B */
        {0xc441U, 0U, 0x100U, 0U, false, 3U},      /* LD.H */
        {0xcc41U, 0U, 0x100U, 0U, false, 3U},      /* LD.W from RAM */
        {0xcc41U, 0U, 0xfff00000U, 0U, false, 5U}, /* LD.W from ROM */
        {0xd041U, 0U, 0x100U, 0U, false, 1U},      /* ST.B */
        {0xd441U, 0U, 0x100U, 0U, false, 1U},      /* ST.H */
        {0xdc41U, 0U, 0x100U, 0U, false, 1U},      /* ST.W */
        {0xe041U, 0U, 0x100U, 0U, true, 3U},       /* IN.B */
        {0xe441U, 0U, 0x100U, 0U, true, 3U},       /* IN.H */
        {0xec41U, 0U, 0x100U, 0U, true, 5U},       /* IN.W */
        {0xf041U, 0U, 0x100U, 0U, true, 1U},       /* OUT.B */
        {0xf441U, 0U, 0x100U, 0U, true, 1U},       /* OUT.H */
        {0xfc41U, 0U, 0x100U, 0U, true, 1U}        /* OUT.W */
    };
    for (size_t index = 0U; index < sizeof(costs) / sizeof(costs[0]);
         ++index) {
        const struct cost_vector *item = &costs[index];
        char name[64];
        begin(item->first, item->second);
        machine->gpr[1] = item->base;
        set_flags(item->flags);
        if (item->ports) {
            attach_ports(0U);
        }
        machine->clock = 100U;
        (void)snprintf(name, sizeof(name), "cost %zu, halfword 0x%04x", index,
                       (unsigned)item->first);
        report_test(name, pcfx_machine_step(machine) == PCFX_STEP_OK &&
                              machine->clock == 100U + item->ticks);
    }
}

/* A software-raised timer request at level 8, with PSW clear and RETI at the
 * level 8 vector. */
static void raise_timer(uint16_t mask)
{
    put_halfword(0xfffffe80U, 0x6400U);
    begin(0x0000U, 0U); /* MOV r0, r0 */
    machine->system_register[5] = 0U;
    machine->irq_mask = mask;
    machine->timer_control = 4U;
}

static void test_interrupt_entry(void)
{
    bool passed;

    raise_timer(0x3fU);
    set_flags(FLAG_CY);
    passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->pc == 0xfffffe80U && machine->clock == 0U &&
             machine->system_register[0] == PCFX_RESET_PC &&
             machine->system_register[1] == 0x8U &&
             (machine->system_register[4] & 0xffffU) == 0xfe80U;
    machine->timer_control = 0U;
    passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->pc == PCFX_RESET_PC &&
             pcfx_machine_read_system_register(machine, 5U) == 0x8U;
    report_test("a timer interrupt enters its handler and RETI returns",
                passed);

    raise_timer(0x7fU);
    report_test("a masked timer interrupt is not taken",
                pcfx_machine_step(machine) == PCFX_STEP_OK &&
                    machine->pc == PCFX_RESET_PC + 2U &&
                    machine->system_register[0] == 0U);
}

/* Halfword port access on the current machine. */
static bool port_write(uint32_t port, uint32_t value)
{
    return port_step(0xf441U, port, value) == PCFX_STEP_OK;
}

static bool port_reads(uint32_t port, uint32_t expected)
{
    return port_step(0xe441U, port, 0x5a5aU) == PCFX_STEP_OK &&
           machine->gpr[2] == expected;
}

/* Programs the timer on a fresh machine, whose PSW NP refuses every
 * interrupt, and returns the clock the first period runs from. */
static uint64_t start_timer(uint16_t period, uint16_t control)
{
    uint64_t start;
    begin(0U, 0U);
    if (!port_write(0xf80U, period)) {
        abort();
    }
    start = machine->clock;
    if (!port_write(0xf00U, control)) {
        abort();
    }
    return start;
}

/* Steps one MOV r0, r0 at a clock value and returns the request bit. */
static bool requested_at(uint64_t clock)
{
    put_halfword(PCFX_RESET_PC, 0x0000U);
    machine->pc = PCFX_RESET_PC;
    machine->clock = clock;
    return pcfx_machine_step(machine) == PCFX_STEP_OK &&
           (machine->timer_control & 4U) != 0U;
}

static void test_timer(void)
{
    uint64_t start;
    bool passed;

    start = start_timer(4U, 3U);
    passed = !requested_at(start + 59U) && requested_at(start + 60U);
    report_test("the request appears after period times 15 clocks", passed);

    start = start_timer(0U, 3U);
    passed = !requested_at(start + 983039U) && requested_at(start + 983040U);
    report_test("period 0 counts 65536 ticks", passed);

    start = start_timer(4U, 2U);
    passed = !requested_at(start + 615U) && port_reads(0xfc0U, 3U);
    report_test("with the interrupt disabled the timer only counts", passed);

    start = start_timer(4U, 3U);
    machine->clock = start + 15U;
    passed = port_write(0xf00U, 0U);
    machine->clock = start + 1000U;
    passed = passed && port_reads(0xfc0U, 3U) &&
             (machine->timer_control & 4U) == 0U;
    report_test("a cleared run bit freezes the count", passed);
    report_test("restarting loads a full period",
                port_write(0xf00U, 2U) && port_reads(0xfc0U, 4U));

    start = start_timer(4U, 3U);
    passed = port_write(0xf80U, 10U) && !requested_at(start + 59U) &&
             requested_at(start + 60U) && port_write(0xf00U, 3U) &&
             !requested_at(start + 209U) && requested_at(start + 210U);
    report_test("a new period applies at the next reload", passed);

    begin(0U, 0U);
    passed = port_write(0xf00U, 0xfffcU) && port_reads(0xf00U, 4U) &&
             port_reads(0xe00U, 0x40U) && port_write(0xf00U, 0U) &&
             port_reads(0xf00U, 0U) && port_reads(0xe00U, 0U);
    report_test("the request bit is raised and acknowledged by writes",
                passed);

    passed = true;
    {
        static const uint32_t left[4] = {1U, 15U, 16U, 983040U};
        static const uint32_t read[4] = {1U, 1U, 2U, 0U};
        for (size_t index = 0U; index < 4U; ++index) {
            begin(0U, 0U);
            machine->timer_counter = left[index];
            passed = passed && port_reads(0xfc0U, read[index]);
        }
    }
    report_test("the counter reads in ticks rounded up, low 16 bits", passed);
}

static void test_interrupt_controller(void)
{
    static const uint32_t ports_modeled[7] = {
        0xe00U, 0xe40U, 0xe80U, 0xec0U, 0xf00U, 0xf80U, 0xfc0U
    };
    bool passed = true;

    begin(0U, 0U);
    for (size_t index = 0U; index < 7U; ++index) {
        passed = passed && port_reads(ports_modeled[index],
                                      index == 1U ? 0xffffU : 0U);
    }
    report_test("controller and timer reset values", passed);

    begin(0U, 0U);
    passed = port_write(0xe80U, 0xffffU) && port_write(0xec0U, 0xffffU) &&
             port_write(0xe40U, 0x3fU) && port_write(0xe80U, 0xffffU) &&
             port_write(0xec0U, 0xffffU) && port_reads(0xe80U, 0U) &&
             port_reads(0xec0U, 0U);
    report_test("priorities are ignored unless every source is masked",
                passed);
    passed = port_write(0xe40U, 0xffffU) && port_reads(0xe40U, 0x7fU) &&
             port_write(0xe80U, 0xffffU) && port_write(0xec0U, 0xffffU) &&
             port_reads(0xe80U, 0xfffU) && port_reads(0xec0U, 0x1ffU);
    report_test("mask and priorities keep their widths", passed);
    report_test("pending shows a masked request",
                port_write(0xf00U, 4U) && port_reads(0xe00U, 0x40U));

    passed = true;
    for (size_t index = 0U; index < 7U; ++index) {
        uint32_t port = ports_modeled[index];
        passed = passed && port_stops(0xe041U, port, port) &&
                 port_stops(0xf041U, port, port);
    }
    report_test("byte accesses to controller and timer ports stop", passed);
    report_test("unmodeled neighbours and read-only registers stop",
                port_stops(0xe441U, 0xe02U, 0xe02U) &&
                    port_stops(0xf441U, 0xe02U, 0xe02U) &&
                    port_stops(0xe441U, 0xf02U, 0xf02U) &&
                    port_stops(0xf441U, 0xf02U, 0xf02U) &&
                    port_stops(0xf441U, 0xe00U, 0xe00U) &&
                    port_stops(0xf441U, 0xfc0U, 0xfc0U));
}

/* One step must run the NOP and take nothing. */
static bool refuses(void)
{
    return pcfx_machine_step(machine) == PCFX_STEP_OK &&
           machine->pc == PCFX_RESET_PC + 2U &&
           machine->system_register[0] == 0U;
}

static bool takes(uint32_t vector)
{
    return pcfx_machine_step(machine) == PCFX_STEP_OK &&
           machine->pc == vector &&
           machine->system_register[0] == PCFX_RESET_PC;
}

static void test_interrupt_gates(void)
{
    static const uint32_t disables[3] = {0x8000U, 0x4000U, 0x1000U};
    bool passed = true;

    for (size_t index = 0U; index < 3U; ++index) {
        raise_timer(0x3fU);
        machine->system_register[5] = disables[index];
        passed = passed && refuses();
    }
    report_test("NP, EP and ID each refuse the interrupt", passed);

    raise_timer(0x3fU);
    machine->system_register[5] = 9U << 16;
    passed = refuses();
    raise_timer(0x3fU);
    machine->system_register[5] = 8U << 16;
    passed = passed && takes(0xfffffe80U);
    report_test("a level below I is refused and an equal one taken", passed);

    raise_timer(0x3fU);
    machine->irq_priority[1] = 0x40U;
    report_test("the priority register selects the level",
                takes(0xfffffe90U));

    raise_timer(0x3fU);
    set_flags(FLAGS_ALL);
    machine->system_register[4] = 0xabcd1234U;
    machine->system_register[5] = 0x2000U;
    machine->clock = 100U;
    passed = takes(0xfffffe80U) && machine->clock == 100U &&
             get_flags() == FLAGS_ALL &&
             machine->system_register[1] == 0x200fU &&
             machine->system_register[4] == 0xabcdfe80U &&
             pcfx_machine_read_system_register(machine, 5U) == 0x9500fU;
    report_test("entry saves PC and PSW and sets ECR, EP, ID and I", passed);

    raise_timer(0x3fU);
    machine->irq_priority[1] = 0x1c0U;
    machine->system_register[5] = 15U << 16;
    report_test("level 15 leaves I at 15",
                takes(0xfffffef0U) &&
                    machine->system_register[5] == 0xf5000U);

    raise_timer(0x3fU);
    put_halfword(0xfffffe80U, 0x0000U);
    passed = takes(0xfffffe80U) &&
             pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->pc == 0xfffffe82U;
    report_test("a pending request does not nest while EP is set", passed);

    raise_timer(0x3fU);
    passed = takes(0xfffffe80U) &&
             pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->pc == PCFX_RESET_PC;
    machine->system_register[0] = 0U;
    passed = passed && takes(0xfffffe80U);
    report_test("an unacknowledged request is taken again after RETI",
                passed);
}

/* Loop with the timer interrupting and its handler not acknowledging. */
static void test_interrupt_replay(void)
{
    uint64_t clock[2];
    uint32_t pc[2];
    uint32_t registers[2][32];
    uint32_t system_registers[2][32];
    bool passed = true;

    put_halfword(0xfffffe80U, 0x6400U);
    for (unsigned run = 0U; run < 2U; ++run) {
        begin(0x8a00U, 0U); /* BR to itself */
        machine->system_register[5] = 0U;
        machine->irq_mask = 0x3fU;
        machine->timer_period = 2U;
        machine->timer_counter = 30U;
        machine->timer_control = 3U;
        for (unsigned step = 0U; step < 100U; ++step) {
            passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK;
        }
        clock[run] = machine->clock;
        pc[run] = machine->pc;
        memcpy(registers[run], machine->gpr, sizeof(registers[run]));
        memcpy(system_registers[run], machine->system_register,
               sizeof(system_registers[run]));
    }
    passed = passed && clock[0] == clock[1] && pc[0] == pc[1] &&
             (system_registers[0][4] & 0xffffU) == 0xfe80U &&
             memcmp(registers[0], registers[1], sizeof(registers[0])) == 0 &&
             memcmp(system_registers[0], system_registers[1],
                    sizeof(system_registers[0])) == 0;
    report_test("equal interrupted runs give equal state", passed);
}

/* A fresh machine holding one HALT, with PSW clear and only the timer
 * unmasked. */
static void begin_halt(uint16_t control, uint32_t counter)
{
    put_halfword(0xfffffe80U, 0x6400U);
    begin(0x6800U, 0U);
    machine->system_register[5] = 0U;
    machine->irq_mask = 0x3fU;
    machine->timer_period = 4U;
    machine->timer_counter = counter;
    machine->timer_control = (uint8_t)control;
}

static bool halts(void)
{
    return pcfx_machine_step(machine) == PCFX_STEP_OK && machine->halted &&
           machine->clock == 1U && machine->pc == PCFX_RESET_PC + 2U;
}

static bool wakes_at(uint64_t clock)
{
    return pcfx_machine_step(machine) == PCFX_STEP_OK && !machine->halted &&
           machine->clock == clock && machine->pc == 0xfffffe80U &&
           machine->system_register[0] == PCFX_RESET_PC + 2U;
}

static bool halt_stops(void)
{
    return pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
           machine->stop.cause == PCFX_FAULT_HALT_WITHOUT_WAKE &&
           machine->stop.pc == PCFX_RESET_PC && machine->stop.has_address &&
           machine->stop.address == PCFX_RESET_PC &&
           machine->stop.opcode == 0x1aU && machine->clock == 1U &&
           pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
           machine->clock == 1U;
}

static void test_halt(void)
{
    static const struct {
        const char *name;
        uint16_t control;
        uint16_t mask;
        uint32_t psw;
    } dead[] = {
        {"HALT with the timer stopped stops", 1U, 0x3fU, 0U},
        {"HALT with the timer interrupt disabled stops", 2U, 0x3fU, 0U},
        {"HALT with the source masked stops", 3U, 0x7fU, 0U},
        {"HALT with a masked pending request stops", 4U, 0x7fU, 0U},
        {"HALT with ID set stops", 7U, 0x3fU, 0x1000U},
        {"HALT with I above the level stops", 7U, 0x3fU, 9U << 16}
    };

    begin_halt(3U, 60U);
    report_test("HALT waits to the next expiry and is interrupted",
                halts() && wakes_at(60U));

    begin_halt(3U, 1U);
    report_test("a request raised during HALT wakes with no clock change",
                halts() && wakes_at(1U));

    begin_halt(0U, 0U);
    report_test("HALT itself costs one clock and moves on", halts());
    machine->timer_control = 4U;
    report_test("an already pending request wakes a halted machine",
                wakes_at(1U));

    for (size_t index = 0U; index < sizeof(dead) / sizeof(dead[0]);
         ++index) {
        begin_halt(dead[index].control, 60U);
        machine->irq_mask = dead[index].mask;
        machine->system_register[5] = dead[index].psw;
        report_test(dead[index].name, halts() && halt_stops());
    }
}

/* Writes one video controller register of one chip. */
static bool vdc_set(unsigned chip, uint32_t select, uint32_t value)
{
    uint32_t port = 0x400U + chip * 0x100U;
    return port_write(port, select) && port_write(port + 4U, value);
}

/* Sync width 2, display start 5 and display height register 99: the window
 * opens after 2 + 5 + 2 lines and the blank begins on line 110. */
static bool vdc_program(unsigned chip, uint32_t control)
{
    return vdc_set(chip, 0x0cU, 0x0502U) && vdc_set(chip, 0x0dU, 99U) &&
           vdc_set(chip, 0x05U, control);
}

/* The status one controller shows to a read at a clock. */
static bool vdc_status_at(unsigned chip, uint64_t clock, uint32_t expected)
{
    machine->clock = clock;
    return port_reads(0x400U + chip * 0x100U, expected);
}

#define LINE_AT(line) ((uint64_t)(line) * PCFX_LINE_CLOCKS)

/* Writes consecutive halfwords to video memory from an address. */
static bool vdc_store(unsigned chip, uint32_t address,
                      const uint16_t *words, size_t count)
{
    bool stored = vdc_set(chip, 0x00U, address);
    for (size_t index = 0U; index < count; ++index) {
        stored = vdc_set(chip, 0x02U, words[index]) && stored;
    }
    return stored;
}

/* Blank on line 110, with the sprite table done enable in transfer control
 * (bit 0) and a transfer requested from the source. */
static bool vdc_request_table(unsigned chip, uint32_t transfer,
                              uint32_t source)
{
    return vdc_program(chip, 0U) && vdc_set(chip, 0x0fU, transfer) &&
           vdc_set(chip, 0x13U, source);
}

static void test_vdc_sprite_transfer(void)
{
    static const uint16_t bits[2] = {0x08U, 0x02U};
    static const uint16_t words[3] = {0x1111U, 0x2222U, 0x3333U};
    static const uint16_t changed[1] = {0x4444U};
    static struct pcfx_machine other;
    bool passed = true;
    bool timed = true;
    bool silent = true;
    bool repeated = true;
    bool clipped = true;

    for (unsigned chip = 0U; chip < 2U; ++chip) {
        uint32_t port = 0x400U + chip * 0x100U;
        begin(0U, 0U);
        passed = passed && vdc_store(chip, 0x1000U, words, 3U) &&
                 machine->video_memory[chip][0x1002U] == 0x3333U &&
                 machine->video_memory[chip ^ 1U][0x1002U] == 0U &&
                 vdc_request_table(chip, 1U, 0x1000U) &&
                 vdc_status_at(chip, LINE_AT(110) - 3U, 0U) &&
                 machine->sprite_table[chip][0] == 0U &&
                 vdc_status_at(chip, LINE_AT(110), 0U) &&
                 machine->sprite_table[chip][0] == 0x1111U &&
                 machine->sprite_table[chip][2] == 0x3333U &&
                 machine->sprite_table[chip ^ 1U][0] == 0U;

        for (unsigned fast = 0U; fast < 2U; ++fast) {
            uint64_t done = LINE_AT(110) + (fast != 0U ? 3072U : 4096U);
            begin(0U, 0U);
            if (fast != 0U) {
                timed = timed && port_write(0x300U, 0U) &&
                        port_write(0x304U, 0x08U);
            }
            timed = timed && vdc_request_table(chip, 1U, 0x1000U) &&
                    vdc_status_at(chip, done - 1U, 0U) &&
                    vdc_status_at(chip, done, 0x08U) &&
                    port_reads(port, 0U);
        }

        /* Enable clear: the transfer runs, with no status or interrupt, and
         * HALT has nothing to wait for. */
        begin(0U, 0U);
        silent = silent && vdc_store(chip, 0x1000U, words, 3U) &&
                 vdc_request_table(chip, 0U, 0x1000U) &&
                 vdc_status_at(chip, LINE_AT(200), 0U) &&
                 port_reads(0xe00U, 0U) &&
                 machine->sprite_table[chip][1] == 0x2222U;
        begin(0U, 0U);
        silent = silent && vdc_request_table(chip, 0U, 0x1000U);
        machine->irq_mask = (uint16_t)(0x7fU & ~(uint32_t)bits[chip]);
        machine->system_register[5] = 0U;
        put_halfword(PCFX_RESET_PC, 0x6800U); /* HALT */
        machine->pc = PCFX_RESET_PC;
        silent = silent && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
                 machine->stop.cause == PCFX_FAULT_HALT_WITHOUT_WAKE;

        for (uint32_t repeat = 0U; repeat < 2U; ++repeat) {
            begin(0U, 0U);
            repeated = repeated && vdc_store(chip, 0x1000U, words, 1U) &&
                       vdc_request_table(chip, repeat != 0U ? 0x11U : 0x01U,
                                         0x1000U) &&
                       vdc_status_at(chip, LINE_AT(120), 0x08U) &&
                       vdc_store(chip, 0x1000U, changed, 1U) &&
                       vdc_status_at(chip, LINE_AT(263 + 120),
                                     repeat != 0U ? 0x08U : 0U) &&
                       machine->sprite_table[chip][0] ==
                           (repeat != 0U ? 0x4444U : 0x1111U);
        }

        /* A source near the end copies nothing wrapped. */
        begin(0U, 0U);
        clipped = clipped && vdc_store(chip, 0xffffU, words, 1U) &&
                  vdc_store(chip, 0x0000U, changed, 1U) &&
                  vdc_request_table(chip, 1U, 0xff80U) &&
                  vdc_status_at(chip, LINE_AT(120), 0x08U) &&
                  machine->sprite_table[chip][127] == 0x1111U &&
                  machine->sprite_table[chip][128] == 0U;
    }
    report_test("video data writes are kept and a sprite table transfer "
                "starts at the vertical blank", passed);
    report_test("a sprite table transfer lasts 1024 video clocks", timed);
    report_test("with its enable clear a transfer raises nothing", silent);
    report_test("the repeat bit transfers again each frame", repeated);
    report_test("a sprite table transfer does not wrap its source", clipped);

    /* The write address steps by the control register's increment. */
    begin(0U, 0U);
    passed = vdc_set(0U, 0x05U, 0x1800U) && vdc_store(0U, 0xffc0U, words, 2U) &&
             machine->video_memory[0][0xffc0U] == 0x1111U &&
             machine->video_memory[0][0x0040U] == 0x2222U &&
             vdc_set(0U, 0x05U, 0x0800U) && vdc_store(0U, 0x20U, words, 2U) &&
             machine->video_memory[0][0x40U] == 0x2222U;
    report_test("the write address steps and wraps at 16 bits", passed);

    /* HALT: the blank line starts the transfer and raises nothing, so the CPU
     * stays halted; the transfer's end interrupts. */
    passed = true;
    for (unsigned chip = 0U; chip < 2U; ++chip) {
        uint32_t port = 0x400U + chip * 0x100U;
        put_halfword(0xfffffeb0U, 0xe441U); /* IN.H r2, [r1] */
        put_halfword(0xfffffeb2U, 0U);
        begin(0U, 0U);
        passed = passed && port_write(0xe40U, 0x7fU) &&
                 port_write(0xe80U, 3U << (chip == 0U ? 9U : 3U)) &&
                 port_write(0xe40U, 0x7fU & ~(uint32_t)bits[chip]) &&
                 vdc_store(chip, 0x1000U, words, 3U) &&
                 vdc_request_table(chip, 1U, 0x1000U);
        machine->system_register[5] = 0U;
        put_halfword(PCFX_RESET_PC, 0x6800U); /* HALT */
        machine->pc = PCFX_RESET_PC;
        passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 machine->halted && machine->clock == LINE_AT(110) &&
                 machine->pc == PCFX_RESET_PC + 2U &&
                 pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 !machine->halted && machine->clock == LINE_AT(110) + 4096U &&
                 machine->pc == 0xfffffeb0U;
        machine->gpr[1] = port;
        passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 machine->gpr[2] == 0x08U;
        machine->system_register[5] = 0U;
        passed = passed && port_reads(port, 0U) && port_reads(0xe00U, 0U);
    }
    report_test("HALT waits through the blank for the transfer interrupt",
                passed);

    begin(0U, 0U);
    passed = vdc_store(0U, 0x1000U, words, 3U) &&
             vdc_request_table(0U, 1U, 0x1000U) &&
             vdc_status_at(0U, LINE_AT(120), 0x08U);
    if (!pcfx_machine_reset(&other, rom, PCFX_ROM_SIZE)) {
        abort();
    }
    passed = passed && other.video_memory[0][0x1000U] == 0U &&
             other.sprite_table[0][0] == 0U;
    begin(0U, 0U);
    report_test("video memory and transfer state are per instance and reset "
                "to zero",
                passed && machine->video_memory[0][0x1000U] == 0U &&
                    machine->sprite_table[0][0] == 0U &&
                    machine->vdc[0].write_address == 0U &&
                    machine->vdc[0].transfer_control == 0U &&
                    !machine->vdc[0].table_requested &&
                    !machine->vdc[0].table_running);

    passed = true;
    for (uint32_t bit = 1U; bit <= 4U; bit <<= 1) {
        begin(0U, 0U);
        passed = passed && port_write(0x400U, 0x05U) &&
                 port_step(0xf441U, 0x404U, bit) == PCFX_STEP_STOPPED;
    }
    for (uint32_t select = 0x01U; select <= 0x14U; select += 0x13U) {
        begin(0U, 0U);
        passed = passed && port_write(0x400U, select) &&
                 port_step(0xf441U, 0x404U, 0U) == PCFX_STEP_STOPPED;
    }
    report_test("other interrupt enables, the read address and undefined "
                "registers still stop",
                passed && port_stops(0xe441U, 0x404U, 0x404U));
}

/* Requests a copy of length plus 1 halfwords, the length write landing at a
 * clock. */
static bool vdc_copy_at(unsigned chip, uint32_t source, uint32_t destination,
                        uint32_t length, uint64_t clock)
{
    uint32_t port = 0x400U + chip * 0x100U;
    bool written = vdc_set(chip, 0x10U, source) &&
                   vdc_set(chip, 0x11U, destination) &&
                   port_write(port, 0x12U);
    machine->clock = clock;
    return port_write(port + 4U, length) && written;
}

/* A fresh machine with the display bits clear, past the first display line, so
 * the copy gate is open, and four halfwords at 0x1000. */
static bool begin_copy(unsigned chip, uint32_t transfer,
                       const uint16_t words[4])
{
    begin(0U, 0U);
    if (!vdc_program(chip, 0U) || !vdc_set(chip, 0x0fU, transfer) ||
        !vdc_store(chip, 0x1000U, words, 4U)) {
        return false;
    }
    machine->clock = LINE_AT(20);
    return true;
}

static void test_vdc_copy(void)
{
    static const uint16_t bits[2] = {0x08U, 0x02U};
    static const uint16_t words[4] = {0x1111U, 0x2222U, 0x3333U, 0x4444U};
    const uint64_t start = LINE_AT(20);
    bool timed = true;
    bool partial = true;
    bool ordered = true;
    bool gated = true;
    bool cancelled = true;
    bool silent = true;
    bool wakes = true;

    for (unsigned chip = 0U; chip < 2U; ++chip) {
        uint32_t port = 0x400U + chip * 0x100U;
        const uint16_t *memory = machine->video_memory[chip];

        for (unsigned fast = 0U; fast < 2U; ++fast) {
            uint64_t done = start + (fast != 0U ? 48U : 64U);
            bool ready = begin_copy(chip, 2U, words);
            if (fast != 0U) {
                ready = ready && port_write(0x300U, 0U) &&
                        port_write(0x304U, 0x08U);
            }
            timed = timed && ready &&
                    vdc_copy_at(chip, 0x1000U, 0x2000U, 3U, start) &&
                    vdc_status_at(chip, done - 1U, 0U) &&
                    vdc_status_at(chip, done, 0x10U) &&
                    port_reads(port, 0U) && memory[0x2003U] == 0x4444U &&
                    memory[0x2004U] == 0U;
        }

        partial = partial && begin_copy(chip, 2U, words) &&
                  vdc_copy_at(chip, 0x1000U, 0x2000U, 3U, start) &&
                  vdc_status_at(chip, start + 32U, 0U) &&
                  memory[0x2001U] == 0x2222U && memory[0x2002U] == 0U;

        ordered = ordered && begin_copy(chip, 0x0eU, words) &&
                  vdc_copy_at(chip, 0x1003U, 0x2003U, 3U, start) &&
                  vdc_status_at(chip, start + 64U, 0x10U) &&
                  memory[0x2000U] == 0x1111U && memory[0x2003U] == 0x4444U;
        ordered = ordered && begin_copy(chip, 2U, words) &&
                  vdc_copy_at(chip, 0x1000U, 0x1001U, 3U, start) &&
                  vdc_status_at(chip, start + 64U, 0x10U) &&
                  memory[0x1004U] == 0x1111U;
        ordered = ordered && begin_copy(chip, 2U, words) &&
                  vdc_copy_at(chip, 0x1000U, 0xffffU, 1U, start) &&
                  vdc_status_at(chip, start + 32U, 0x10U) &&
                  memory[0xffffU] == 0x1111U && memory[0] == 0x2222U;

        /* Display bits set: the copy waits for a sprite table transfer. */
        begin(0U, 0U);
        gated = gated && vdc_program(chip, 0x80U) &&
                vdc_set(chip, 0x0fU, 3U) &&
                vdc_store(chip, 0x1000U, words, 4U) &&
                vdc_copy_at(chip, 0x1000U, 0x2000U, 3U, LINE_AT(20)) &&
                vdc_set(chip, 0x13U, 0x1000U) &&
                vdc_status_at(chip, LINE_AT(110) + 4095U, 0U) &&
                memory[0x2000U] == 0U &&
                vdc_status_at(chip, LINE_AT(110) + 4096U, 0x08U) &&
                vdc_status_at(chip, LINE_AT(110) + 4160U, 0x10U) &&
                memory[0x2003U] == 0x4444U;
        begin(0U, 0U);
        gated = gated && vdc_program(chip, 0x40U) &&
                vdc_set(chip, 0x0fU, 2U) &&
                vdc_store(chip, 0x1000U, words, 4U) &&
                vdc_copy_at(chip, 0x1000U, 0x2000U, 3U, LINE_AT(20)) &&
                vdc_status_at(chip, LINE_AT(600), 0U) &&
                memory[0x2000U] == 0U;

        /* The first display line with display bits set ends a running copy. */
        cancelled = cancelled && begin_copy(chip, 2U, words) &&
                    vdc_copy_at(chip, 0x1000U, 0x2000U, 999U,
                                LINE_AT(263 + 5)) &&
                    vdc_set(chip, 0x05U, 0x80U) &&
                    vdc_status_at(chip, LINE_AT(263 + 40), 0U) &&
                    memory[0x2000U] == 0x1111U &&
                    machine->vdc[chip].copy_destination > 0x2000U &&
                    machine->vdc[chip].copy_destination < 0x23e8U &&
                    !machine->vdc[chip].copy_running;

        silent = silent && begin_copy(chip, 0U, words) &&
                 vdc_copy_at(chip, 0x1000U, 0x2000U, 3U, start) &&
                 vdc_status_at(chip, start + 200U, 0U) &&
                 port_reads(0xe00U, 0U) && memory[0x2003U] == 0x4444U;

        /* HALT: an enabled copy wakes it, at once or behind a closed gate. */
        for (unsigned closed = 0U; closed < 2U; ++closed) {
            uint64_t clock;
            put_halfword(0xfffffeb0U, 0x6400U); /* RETI */
            begin(0U, 0U);
            wakes = wakes && port_write(0xe40U, 0x7fU) &&
                    port_write(0xe80U, 3U << (chip == 0U ? 9U : 3U)) &&
                    port_write(0xe40U, 0x7fU & ~(uint32_t)bits[chip]) &&
                    vdc_program(chip, 0U) && vdc_set(chip, 0x0fU, 2U);
            clock = closed != 0U ? 100U : start;
            wakes = wakes &&
                    vdc_copy_at(chip, 0x1000U, 0x2000U, 3U, clock);
            machine->system_register[5] = 0U;
            put_halfword(PCFX_RESET_PC, 0x6800U); /* HALT */
            machine->pc = PCFX_RESET_PC;
            wakes = wakes && pcfx_machine_step(machine) == PCFX_STEP_OK;
            if (closed != 0U) {
                /* The display line opens the gate and raises nothing. */
                wakes = wakes && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                        machine->halted && machine->clock == LINE_AT(10);
            }
            wakes = wakes && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                    !machine->halted && machine->pc == 0xfffffeb0U &&
                    machine->clock ==
                        (closed != 0U ? LINE_AT(10) : start) + 64U;
        }
        begin(0U, 0U);
        wakes = wakes && vdc_program(chip, 0x80U) &&
                vdc_set(chip, 0x0fU, 2U) &&
                vdc_copy_at(chip, 0x1000U, 0x2000U, 3U, LINE_AT(20));
        machine->irq_mask = (uint16_t)(0x7fU & ~(uint32_t)bits[chip]);
        machine->system_register[5] = 0U;
        put_halfword(PCFX_RESET_PC, 0x6800U);
        machine->pc = PCFX_RESET_PC;
        wakes = wakes && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
                machine->stop.cause == PCFX_FAULT_HALT_WITHOUT_WAKE;
    }
    report_test("a video memory copy takes 4 video clocks a halfword", timed);
    report_test("only the halfwords whose time has passed are copied",
                partial);
    report_test("a copy runs in order, counts either way and wraps", ordered);
    report_test("with display bits set a copy waits for a sprite table "
                "transfer", gated);
    report_test("the first display line cancels a running copy", cancelled);
    report_test("with its enable clear a copy raises nothing", silent);
    report_test("an enabled copy wakes HALT and an unreachable one stops",
                wakes);
}

static void test_vdc_busy(void)
{
    static const uint16_t words[4] = {0x1111U, 0x2222U, 0x3333U, 0x4444U};
    static const uint16_t first[1] = {0xabcdU};
    static const uint16_t second[1] = {0x5678U};
    const uint64_t start = LINE_AT(20);
    bool table = true;
    bool copy = true;
    bool forced = true;
    bool idle = true;

    for (unsigned chip = 0U; chip < 2U; ++chip) {
        uint32_t port = 0x400U + chip * 0x100U;
        const uint16_t *memory = machine->video_memory[chip];

        begin(0U, 0U);
        table = table && vdc_request_table(chip, 1U, 0x1000U);
        machine->clock = LINE_AT(110);
        table = table && vdc_store(chip, 0x3000U, first, 1U) &&
                memory[0x3000U] == 0U &&
                machine->vdc[chip].write_address == 0x3001U &&
                port_reads(port, 0x40U) && port_reads(port, 0x40U) &&
                vdc_status_at(chip, LINE_AT(110) + 4096U, 0x08U) &&
                memory[0x3000U] == 0xabcdU;

        copy = copy && begin_copy(chip, 2U, words) &&
               vdc_copy_at(chip, 0x1000U, 0x2000U, 3U, start) &&
               vdc_store(chip, 0x3000U, first, 1U) &&
               memory[0x3000U] == 0U && port_reads(port, 0x40U) &&
               vdc_status_at(chip, start + 64U, 0x10U) &&
               memory[0x3000U] == 0xabcdU && port_reads(port, 0U);

        /* A second write while one is held ends both transfers at once. */
        begin(0U, 0U);
        forced = forced && vdc_request_table(chip, 3U, 0x1000U) &&
                 vdc_store(chip, 0x1000U, words, 4U);
        machine->clock = LINE_AT(110);
        forced = forced && vdc_copy_at(chip, 0x1000U, 0x2000U, 999U,
                                       LINE_AT(110) + 8U) &&
                 vdc_store(chip, 0x3000U, first, 1U) &&
                 memory[0x3000U] == 0U &&
                 vdc_store(chip, 0x3000U, second, 1U) &&
                 memory[0x3000U] == 0x5678U && port_reads(port, 0x18U);
        begin(0U, 0U);
        forced = forced && vdc_program(chip, 0U) &&
                 vdc_set(chip, 0x0fU, 2U) &&
                 vdc_store(chip, 0x1000U, words, 4U) &&
                 vdc_copy_at(chip, 0x1000U, 0x2000U, 999U, start) &&
                 vdc_store(chip, 0x2003U, first, 1U) &&
                 vdc_store(chip, 0x3000U, second, 1U) &&
                 memory[0x2003U] == 0xabcdU && memory[0x3000U] == 0x5678U &&
                 !machine->vdc[chip].copy_running &&
                 port_reads(port, 0x10U);

        begin(0U, 0U);
        idle = idle && vdc_store(chip, 0x3000U, first, 1U) &&
               memory[0x3000U] == 0xabcdU && port_reads(port, 0U);
    }
    report_test("a write during a sprite table transfer is held and busy "
                "shows it", table);
    report_test("a write during a copy lands when the copy ends", copy);
    report_test("a second held write ends the transfers at once", forced);
    report_test("with no transfer a write lands at once and is not busy",
                idle);
}

/* Keeps the raster interrupt's line in register 0x44 and writes register
 * 0x40, whose bit 1 enables it. */
static bool raster_program(uint32_t line, uint32_t control)
{
    return port_write(0x600U, 0x44U) && port_write(0x604U, line) &&
           port_write(0x600U, 0x40U) && port_write(0x604U, control);
}

static void test_raster_interrupt(void)
{
    static struct pcfx_machine other;
    bool passed;
    bool quiet_line;

    begin(0U, 0U);
    passed = raster_program(110U, 2U);
    machine->clock = LINE_AT(110) - 4U;
    passed = passed && port_reads(0x600U, 0x40U) && port_reads(0xe00U, 0U);
    machine->clock = LINE_AT(110);
    passed = passed && port_reads(0xe00U, 0x04U) &&
             port_reads(0x600U, 0x840U) && port_reads(0x600U, 0x40U) &&
             port_reads(0xe00U, 0U);
    machine->clock = LINE_AT(263 + 110);
    passed = passed && port_reads(0x600U, 0x840U);
    report_test("the raster interrupt is raised on its line each frame and a "
                "status read acknowledges it", passed);

    begin(0U, 0U);
    passed = raster_program(110U, 2U);
    machine->clock = LINE_AT(110);
    passed = passed && port_write(0x606U, 0U) && port_reads(0xe00U, 0U);
    machine->clock = LINE_AT(263 + 110);
    passed = passed && port_write(0x604U, 0U) && port_reads(0xe00U, 0U) &&
             port_write(0x600U, 0x44U) && port_write(0x606U, 0x1ffU) &&
             machine->king_raster_line == 110U;
    report_test("a write of register 0x40 acknowledges and the high half of "
                "the line does nothing", passed);

    begin(0U, 0U);
    quiet_line = raster_program(110U, 0U);
    machine->clock = LINE_AT(600);
    quiet_line = quiet_line && port_reads(0xe00U, 0U);
    begin(0U, 0U);
    quiet_line = quiet_line && raster_program(0x1ffU, 2U);
    machine->clock = LINE_AT(600);
    quiet_line = quiet_line && port_reads(0xe00U, 0U);
    machine->irq_mask = 0x7bU;
    machine->system_register[5] = 0U;
    put_halfword(PCFX_RESET_PC, 0x6800U); /* HALT */
    machine->pc = PCFX_RESET_PC;
    quiet_line = quiet_line && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
                 machine->stop.cause == PCFX_FAULT_HALT_WITHOUT_WAKE;
    report_test("a clear enable or a line past the frame raises nothing",
                quiet_line);

    begin(0U, 0U);
    passed = port_write(0x600U, 0x42U) && port_write(0x604U, 100U) &&
             port_write(0x600U, 0x43U) && port_write(0x604U, 0x1fU) &&
             raster_program(110U, 1U);
    machine->clock = LINE_AT(600);
    passed = passed && port_reads(0x600U, 0x40U) && port_reads(0xe00U, 0U) &&
             !machine->king_raster_enabled;
    report_test("the RAINBOW transfer enable is accepted and raises nothing",
                passed);

    put_halfword(0xfffffeb0U, 0x6400U); /* RETI */
    begin(0U, 0U);
    passed = port_write(0xe40U, 0x7fU) && port_write(0xe80U, 3U << 6) &&
             port_write(0xe40U, 0x7bU) && raster_program(110U, 2U);
    machine->system_register[5] = 0U;
    put_halfword(PCFX_RESET_PC, 0x6800U);
    machine->pc = PCFX_RESET_PC;
    passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
             pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->clock == LINE_AT(110) && machine->pc == 0xfffffeb0U;
    report_test("HALT waits to the raster line and is interrupted", passed);

    if (!pcfx_machine_reset(&other, rom, PCFX_ROM_SIZE)) {
        abort();
    }
    begin(0U, 0U);
    report_test("raster interrupt state is per instance and reset to zero",
                other.king_raster_line == 0U && !other.king_raster_enabled &&
                    !other.king_raster_pending &&
                    machine->king_raster_line == 0U &&
                    !machine->king_raster_enabled);
}

/* Selects a KING register and writes both halves of it. */
static bool sound_register(uint32_t select, uint32_t value)
{
    return port_write(0x600U, select) && port_write(0x604U, value & 0xffffU) &&
           port_write(0x606U, value >> 16);
}

static bool sound_status(uint32_t expected)
{
    return port_write(0x600U, 0x53U) && port_reads(0x604U, expected);
}

/* The clock of half line tick k, and of a channel's nth halfword fetch at rate
 * 0. The setup writes end after tick 0, so the first fetch is at tick 1. */
#define TICK_AT(tick) (((uint64_t)(tick) * 1365U + 3U) / 2U)
#define FETCH_AT(n) TICK_AT(4 * ((n) - 1) + 1)

/* Channel 0 from address 0x100, its end and midpoint flags, then control. */
static bool sound_start(uint32_t mode, uint32_t end, uint32_t middle,
                        uint32_t control)
{
    return sound_register(0x58U, 1U) && sound_register(0x59U, end) &&
           sound_register(0x5aU, middle) && sound_register(0x51U, mode) &&
           sound_register(0x50U, control);
}

static void test_unused_port(void)
{
    static const uint32_t refused[] = {0x007fffecU, 0x007ffff4U, 0x003ffff0U};
    bool passed;

    begin(0xec41U, 0U); /* IN.W 0[r1], r2 */
    machine->gpr[1] = 0x007ffff0U;
    machine->gpr[2] = 0x5a5a5a5aU;
    passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->gpr[2] == 0U;
    for (size_t index = 0U; index < 3U; ++index) {
        begin(0xec41U, 0U);
        machine->gpr[1] = refused[index];
        passed = passed && pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
                 machine->stop.cause == PCFX_FAULT_UNMAPPED_IO;
    }
    begin(0xfc41U, 0U); /* OUT.W r2, 0[r1] */
    machine->gpr[1] = 0x007ffff0U;
    passed = passed && pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
             machine->stop.cause == PCFX_FAULT_UNMAPPED_IO;
    report_test("the one unused port word reads zero; its neighbours and "
                "writes stop", passed);
}

static void test_mirrored_unused(void)
{
    static const struct {
        uint16_t opcode;
        uint32_t address;
    } refused[] = {
        {0xc441U, 0x807fffbeU}, {0xc441U, 0x807fffc2U},
        {0xc041U, 0x807fffc0U}, {0xcc41U, 0x807fffc0U},
        {0xd441U, 0x807fffc0U}
    };
    bool passed;

    begin(0xc441U, 0U); /* LD.H 0[r1], r2 */
    machine->gpr[1] = 0x807fffc0U;
    machine->gpr[2] = 0x5a5a5a5aU;
    passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->gpr[2] == 0U;
    for (size_t index = 0U; index < 5U; ++index) {
        begin(refused[index].opcode, 0U);
        machine->gpr[1] = refused[index].address;
        passed = passed && pcfx_machine_step(machine) == PCFX_STEP_STOPPED;
    }
    report_test("the one mirrored unused halfword loads zero; neighbours, "
                "other widths and stores stop", passed);
}

static void test_adpcm(void)
{
    static struct pcfx_machine other;
    bool passed;
    bool quiet;

    /* Halfwords 0x100 to 0x102, midpoint flag at 0x140 unreached. */
    begin(0U, 0U);
    passed = sound_start(0U, 0x102U, 0U, 1U);
    machine->clock = FETCH_AT(3) - 16U;
    passed = passed && sound_status(0U);
    machine->clock = FETCH_AT(3);
    passed = passed && sound_status(1U) && sound_status(0U) &&
             (machine->adpcm.control & 1U) == 0U;
    machine->clock = FETCH_AT(100);
    passed = passed && sound_status(0U);
    report_test("a channel flags its end once, stops there and the read "
                "clears the flag", passed);

    begin(0U, 0U);
    passed = sound_start(1U, 0x102U, 0U, 1U);
    machine->clock = FETCH_AT(3);
    passed = passed && sound_status(1U) &&
             machine->adpcm.channel[0].play == 0x100U;
    machine->clock = FETCH_AT(6);
    passed = passed && sound_status(1U) &&
             (machine->adpcm.control & 1U) != 0U;
    report_test("a looping channel returns to its start and flags each end",
                passed);

    begin(0U, 0U);
    passed = sound_register(0x5cU, 1U) && sound_register(0x5dU, 0x1ffffU) &&
             sound_register(0x5eU, 5U) && sound_register(0x50U, 2U);
    machine->clock = FETCH_AT(64) - 16U;
    passed = passed && sound_status(0U);
    machine->clock = FETCH_AT(64);
    passed = passed && sound_status(8U) && !machine->adpcm.pending;
    report_test("the second channel flags its midpoint in bit 3", passed);

    begin(0U, 0U);
    passed = sound_start(2U, 0x102U, 0U, 0xdU); /* rate 3: eight ticks */
    machine->clock = TICK_AT(8 * 8 + 1) - 16U;
    passed = passed && port_reads(0xe00U, 0U);
    machine->clock = TICK_AT(8 * 8 + 1);
    passed = passed && port_write(0x600U, 0x40U) &&
             port_reads(0x600U, 0x440U) && port_reads(0x600U, 0x440U) &&
             port_reads(0xe00U, 0x04U) && sound_status(1U) &&
             port_reads(0xe00U, 0U);
    report_test("the end interrupt follows the rate and only the sound status "
                "read acknowledges it", passed);

    begin(0U, 0U);
    quiet = sound_start(5U, 0x3ffffU, 5U, 0U);
    machine->clock = FETCH_AT(200);
    quiet = quiet && sound_status(0U) && port_reads(0xe00U, 0U);
    machine->irq_mask = 0x7bU;
    machine->system_register[5] = 0U;
    put_halfword(PCFX_RESET_PC, 0x6800U); /* HALT */
    machine->pc = PCFX_RESET_PC;
    quiet = quiet && pcfx_machine_step(machine) == PCFX_STEP_OK &&
            pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
            machine->stop.cause == PCFX_FAULT_HALT_WITHOUT_WAKE;
    report_test("a channel that is not enabled raises nothing", quiet);

    put_halfword(0xfffffeb0U, 0x6400U); /* RETI */
    begin(0U, 0U);
    passed = port_write(0xe40U, 0x7fU) && port_write(0xe80U, 3U << 6) &&
             port_write(0xe40U, 0x7bU) && sound_start(2U, 0x102U, 0U, 1U);
    machine->system_register[5] = 0U;
    put_halfword(PCFX_RESET_PC, 0x6800U);
    machine->pc = PCFX_RESET_PC;
    passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
             pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->clock == FETCH_AT(3) && machine->pc == 0xfffffeb0U;
    report_test("HALT waits to the sound end and is interrupted", passed);

    if (!pcfx_machine_reset(&other, rom, PCFX_ROM_SIZE)) {
        abort();
    }
    begin(0U, 0U);
    passed = sound_start(0U, 0x102U, 0U, 1U);
    report_test("playback state is per instance and reset to zero",
                passed && other.adpcm.control == 0U &&
                    other.adpcm.channel[0].end == 0U &&
                    machine->adpcm.control == 1U);
}

static void test_vertical_blank(void)
{
    static const uint16_t bits[2] = {0x08U, 0x02U};
    static struct pcfx_machine other;
    bool passed = true;
    bool disabled = true;

    for (unsigned chip = 0U; chip < 2U; ++chip) {
        begin(0U, 0U);
        passed = passed && vdc_program(chip, 0x08U) &&
                 vdc_status_at(chip, LINE_AT(110) - 3U, 0U) &&
                 vdc_status_at(chip, LINE_AT(110), 0x20U) &&
                 port_reads(0x400U + chip * 0x100U, 0U) &&
                 vdc_status_at(chip ^ 1U, LINE_AT(120), 0U) &&
                 vdc_status_at(chip, LINE_AT(263 + 110) - 3U, 0U) &&
                 vdc_status_at(chip, LINE_AT(263 + 110), 0x20U);
        begin(0U, 0U);
        disabled = disabled && vdc_program(chip, 0U) &&
                   vdc_status_at(chip, LINE_AT(600), 0U) &&
                   port_reads(0xe00U, 0U);
    }
    report_test("vertical blank sets the status once a frame and a read "
                "clears it", passed);
    report_test("a clear enable never sets the vertical blank status",
                disabled);

    passed = true;
    for (unsigned chip = 0U; chip < 2U; ++chip) {
        begin(0U, 0U);
        passed = passed && vdc_program(chip, 0x08U);
        machine->clock = LINE_AT(110);
        passed = passed && port_reads(0xe00U, bits[chip]) &&
                 port_reads(0xe00U, bits[chip]) &&
                 port_reads(0x400U + chip * 0x100U, 0x20U) &&
                 port_reads(0xe00U, 0U);
    }
    report_test("the pending register follows the status until the read",
                passed);

    /* A window past the frame ends at line 0; one that never opens does not
     * raise. */
    begin(0U, 0U);
    passed = vdc_set(0U, 0x0cU, 0x0502U) && vdc_set(0U, 0x0dU, 0x1ffU) &&
             vdc_set(0U, 0x05U, 0x08U) &&
             vdc_status_at(0U, LINE_AT(263) - 3U, 0U) &&
             vdc_status_at(0U, LINE_AT(263), 0x20U);
    begin(0U, 0U);
    passed = passed && vdc_set(0U, 0x0cU, 0xff1fU) &&
             vdc_set(0U, 0x05U, 0x08U) &&
             vdc_status_at(0U, LINE_AT(600), 0U);
    report_test("a long display window ends on the next frame or never",
                passed);

    begin(0U, 0U);
    passed = port_write(0x400U, 0x0cU) && port_write(0x404U, 0x0500U) &&
             port_step(0xf041U, 0x404U, 0xffffff02U) == PCFX_STEP_OK &&
             machine->vdc[0].vertical_sync == 0x0002U;
    report_test("a byte write sets the whole register to the byte", passed);

    if (!pcfx_machine_reset(&other, rom, PCFX_ROM_SIZE)) {
        abort();
    }
    passed = other.vdc[0].control == 0U && other.vdc[0].vertical_sync == 0U;
    begin(0U, 0U);
    report_test("video controller state is per instance and reset to zero",
                passed && machine->vdc[0].control == 0U &&
                    machine->vdc[0].vertical_sync == 0U &&
                    machine->vdc[0].display_height == 0U &&
                    machine->vdc[0].status == 0U);

    /* Delivery: priority 3 in the controller's field gives level 11, handler
     * 0xfffffeb0. */
    passed = true;
    for (unsigned chip = 0U; chip < 2U; ++chip) {
        put_halfword(0xfffffeb0U, 0x6400U); /* RETI */
        begin(0U, 0U);
        passed = passed && port_write(0xe40U, 0x7fU) &&
                 port_write(0xe80U, 3U << (chip == 0U ? 9U : 3U)) &&
                 port_write(0xe40U, 0x7fU & ~(uint32_t)bits[chip]) &&
                 vdc_program(chip, 0x08U);
        machine->clock = LINE_AT(110);
        machine->system_register[5] = 0U;
        machine->pc = PCFX_RESET_PC;
        passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 machine->pc == 0xfffffeb0U &&
                 (machine->system_register[4] & 0xffffU) == 0xfeb0U;
        machine->irq_mask = 0x7fU;
        machine->system_register[5] = 0U;
        put_halfword(PCFX_RESET_PC, 0U);
        machine->pc = PCFX_RESET_PC;
        passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 machine->pc == PCFX_RESET_PC + 2U;
    }
    report_test("an unmasked vertical blank interrupt is taken and a masked "
                "one is not", passed);

    /* HALT runs to the blank line. */
    passed = true;
    for (unsigned chip = 0U; chip < 2U; ++chip) {
        put_halfword(0xfffffe80U, 0x6400U);
        begin(0U, 0U);
        passed = passed && vdc_program(chip, 0x08U);
        machine->irq_mask = (uint16_t)(0x7fU & ~(uint32_t)bits[chip]);
        machine->system_register[5] = 0U;
        put_halfword(PCFX_RESET_PC, 0x6800U); /* HALT */
        machine->pc = PCFX_RESET_PC;
        passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 pcfx_machine_step(machine) == PCFX_STEP_OK &&
                 machine->clock == LINE_AT(110) &&
                 machine->pc == 0xfffffe80U;
    }
    report_test("HALT waits to the vertical blank and is interrupted", passed);

    begin(0U, 0U);
    passed = vdc_program(0U, 0x08U);
    machine->system_register[5] = 0U;
    put_halfword(PCFX_RESET_PC, 0x6800U);
    machine->pc = PCFX_RESET_PC;
    passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
             pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
             machine->stop.cause == PCFX_FAULT_HALT_WITHOUT_WAKE;
    report_test("HALT with the vertical blank masked stops", passed);

    begin(0U, 0U);
    attach_ports(0U);
    machine->vdc[0].status = 0x20U;
    report_test("an attached device owns the video status with blank set",
                port_step(0xe441U, 0x400U, 0x5aU) == PCFX_STEP_OK &&
                    ports.count == 1U && machine->vdc[0].status == 0x20U);
}

/* A scan of an empty port latches zero data after 1536 clocks. */
static void test_pad_scan(void)
{
    static struct pcfx_machine other;
    bool passed = true;
    uint64_t start;

    for (uint32_t port = 0x00U; port <= 0x80U; port += 0x80U) {
        begin(0U, 0U);
        start = 100U;
        machine->clock = start;
        passed = passed && port_write(port, 5U);
        machine->clock = start + 1530U;
        passed = passed && port_reads(port, 0U) && port_reads(0xe00U, 0U);
        machine->clock = start + 1536U;
        passed = passed && port_reads(port, 8U) && port_reads(0xe00U, 0x10U) &&
                 port_reads(port ^ 0x80U, 0U) &&
                 (machine->pad_scan[port >> 7].control == 4U) &&
                 port_reads(port + 0x42U, 0U) && port_reads(port, 8U) &&
                 port_reads(port + 0x40U, 0U) && port_reads(port, 0U) &&
                 port_reads(0xe00U, 0U);
    }
    report_test("a pad scan latches after 1536 clocks and a low read "
                "acknowledges it", passed);

    begin(0U, 0U);
    passed = port_write(0x00U, 4U);
    machine->clock = 5000U;
    report_test("a control write without the start bit scans nothing",
                passed && port_reads(0x00U, 0U) && port_reads(0xe00U, 0U));

    begin(0U, 0U);
    passed = port_write(0x00U, 1U);
    if (!pcfx_machine_reset(&other, rom, PCFX_ROM_SIZE)) {
        abort();
    }
    passed = passed && other.pad_scan[0].done_clock == 0U;
    begin(0U, 0U);
    report_test("pad scan state is per instance and reset to zero",
                passed && machine->pad_scan[0].done_clock == 0U &&
                    !machine->pad_scan[0].latched);

    /* Level 8 plus bits 0 to 2 of the second priority register. */
    put_halfword(0xfffffea0U, 0x6400U);
    begin(0U, 0U);
    passed = port_write(0xe40U, 0x7fU) && port_write(0xec0U, 2U) &&
             port_write(0xe40U, 0x6fU) &&
             port_write(0x00U, 1U);
    machine->clock = 2000U;
    machine->system_register[5] = 0U;
    put_halfword(PCFX_RESET_PC, 0U);
    machine->pc = PCFX_RESET_PC;
    report_test("an unmasked pad scan interrupt is taken",
                passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                    machine->pc == 0xfffffea0U);
    begin(0U, 0U);
    passed = port_write(0x00U, 1U);
    machine->clock = 2000U;
    machine->system_register[5] = 0U;
    put_halfword(PCFX_RESET_PC, 0U);
    machine->pc = PCFX_RESET_PC;
    report_test("a masked pad scan interrupt is not taken",
                passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                    machine->pc == PCFX_RESET_PC + 2U);

    put_halfword(0xfffffe80U, 0x6400U);
    begin(0U, 0U);
    passed = port_write(0x00U, 1U);
    start = machine->pad_scan[0].done_clock;
    machine->irq_mask = 0x6fU;
    machine->system_register[5] = 0U;
    put_halfword(PCFX_RESET_PC, 0x6800U); /* HALT */
    machine->pc = PCFX_RESET_PC;
    report_test("HALT waits to the pad scan and is interrupted",
                passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                    pcfx_machine_step(machine) == PCFX_STEP_OK &&
                    machine->clock == start && machine->pc == 0xfffffe80U);
}

/* With nothing attached and no scan started, the pad ports read zero. */
static void test_idle_pad_ports(void)
{
    static const uint32_t modeled[6] = {0x00U, 0x40U, 0x42U,
                                        0x80U, 0xc0U, 0xc2U};
    bool passed = true;

    for (size_t index = 0U; index < 6U; ++index) {
        begin(0U, 0U);
        passed = passed && port_reads(modeled[index], 0U);
    }
    report_test("idle pad status and data read zero", passed);

    begin(0U, 0U);
    passed = port_step(0xec41U, 0x40U, 0x5a5a5a5aU) == PCFX_STEP_OK &&
             machine->gpr[2] == 0U;
    report_test("a word read of pad data takes both halves", passed);

    report_test("pad neighbours, byte reads and data writes stop",
                port_stops(0xe041U, 0x40U, 0x40U) &&
                    port_stops(0xe441U, 0x02U, 0x02U) &&
                    port_stops(0xe441U, 0x44U, 0x44U) &&
                    port_stops(0xf441U, 0x02U, 0x02U) &&
                    port_stops(0xf441U, 0x40U, 0x40U));

    begin(0U, 0U);
    attach_ports(0U);
    report_test("an attached device owns the pad data read",
                port_step(0xe441U, 0x40U, 0U) == PCFX_STEP_OK &&
                    ports.count == 1U && machine->gpr[2] != 0U);
}

/* Starts a scan on a port at the current clock, latches it 1536 clocks later
 * and returns the low and high halves through the given pointers. */
static bool pad_scan_halves(uint32_t port, uint16_t *low, uint16_t *high)
{
    uint64_t start = machine->clock;

    if (!port_write(port, 5U)) {
        return false;
    }
    machine->clock = start + 1536U;
    if (port_step(0xe441U, port, 0x5a5aU) != PCFX_STEP_OK ||
        machine->gpr[2] != 8U) {
        return false;
    }
    if (port_step(0xe441U, port + 0x40U, 0x5a5aU) != PCFX_STEP_OK) {
        return false;
    }
    *low = (uint16_t)machine->gpr[2];
    if (port_step(0xe441U, port + 0x42U, 0x5a5aU) != PCFX_STEP_OK) {
        return false;
    }
    *high = (uint16_t)machine->gpr[2];
    return true;
}

/* An attached controller returns the reference low and high halves, the word is
 * captured at the latch, and the setter masks and refuses. */
static void test_pad_data(void)
{
    uint16_t low = 0U;
    uint16_t high = 0U;
    uint16_t second_low = 0U;
    uint16_t second_high = 0U;
    bool passed = true;

    /* Attached with no buttons: low zero, high the 0xF signature nibble. */
    begin(0U, 0U);
    pcfx_machine_set_pad(machine, 0U, 0U);
    passed = passed && pad_scan_halves(0x00U, &low, &high) &&
             low == 0U && high == UINT16_C(0xf000);
    /* Port 1 stays unattached and reads zero. */
    passed = passed && pad_scan_halves(0x80U, &low, &high) &&
             low == 0U && high == 0U;

    /* I (0x0800) pressed reads the low bit and keeps the high nibble. */
    begin(0U, 0U);
    pcfx_machine_set_pad(machine, 0U, UINT16_C(0x0800));
    passed = passed && pad_scan_halves(0x00U, &low, &high) &&
             low == UINT16_C(0x0800) && high == UINT16_C(0xf000);
    /* Releasing reads zero, and a second identical run matches. */
    pcfx_machine_set_pad(machine, 0U, 0U);
    passed = passed && pad_scan_halves(0x00U, &low, &high) &&
             low == 0U && high == UINT16_C(0xf000);
    begin(0U, 0U);
    pcfx_machine_set_pad(machine, 0U, UINT16_C(0x0800));
    passed = passed && pad_scan_halves(0x00U, &second_low, &second_high) &&
             second_low == UINT16_C(0x0800) &&
             second_high == UINT16_C(0xf000);
    report_test("an attached pad returns the reference low and high halves",
                passed);

    /* The word is captured at the latch, not at scan start: a button pressed
     * after the start write but before the 1536th clock is seen. */
    begin(0U, 0U);
    pcfx_machine_set_pad(machine, 0U, 0U);
    machine->clock = 100U;
    passed = port_write(0x00U, 5U);
    pcfx_machine_set_pad(machine, 0U, UINT16_C(0x0800));
    machine->clock = 100U + 1536U;
    report_test("the pad word is captured at the latch",
                passed && port_reads(0x00U, 8U) &&
                    port_reads(0x40U, UINT16_C(0x0800)) &&
                    port_reads(0x42U, UINT16_C(0xf000)));

    /* A null machine and a port above 1 are ignored, and the setter masks the
     * word to the 12 defined bits. */
    begin(0U, 0U);
    pcfx_machine_set_pad(NULL, 0U, UINT16_C(0x0800));
    pcfx_machine_set_pad(machine, 2U, UINT16_C(0x0800));
    passed = !machine->pad_attached[0] && !machine->pad_attached[1] &&
             machine->pad_buttons[0] == 0U && machine->pad_buttons[1] == 0U;
    pcfx_machine_set_pad(machine, 0U, UINT16_C(0xffff));
    passed = passed && machine->pad_buttons[0] == UINT16_C(0x0fff) &&
             pad_scan_halves(0x00U, &low, &high) &&
             low == UINT16_C(0x0fff) && high == UINT16_C(0xf000);
    report_test("the pad setter ignores a null machine and an out-of-range port",
                passed);
}

static void test_clock_stops_and_replay(void)
{
    static const struct {
        uint16_t first;
        uint32_t base;
    } stops[] = {
        {0x6c00U, 0U},          /* reserved opcode */
        {0xc441U, 0x01000000U}, /* unmapped load */
        {0x2441U, 0U},          /* zero divisor */
        {0xe441U, 0x302U}       /* refused port */
    };
    /* MOVEA 5, r0, r1; MUL r1, r1; ST.W r1, 0x40[r0]; LD.W 0x40[r0], r2. */
    static const uint16_t program[7] = {
        0xa020U, 0x0005U, 0x2021U, 0xdc20U, 0x0040U, 0xcc40U, 0x0040U};
    bool passed = true;

    for (size_t index = 0U; index < sizeof(stops) / sizeof(stops[0]);
         ++index) {
        begin(stops[index].first, 0U);
        machine->gpr[1] = stops[index].base;
        machine->clock = 100U;
        passed = passed &&
                 pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
                 machine->clock == 100U &&
                 pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
                 machine->clock == 100U;
    }
    report_test("a stopped instruction advances no time", passed);

    passed = true;
    for (unsigned run = 0U; run < 2U; ++run) {
        for (size_t index = 0U; index < 7U; ++index) {
            put_halfword(PCFX_RESET_PC + (uint32_t)index * 2U, program[index]);
        }
        passed = passed &&
                 pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE) &&
                 machine->clock == 0U;
        for (unsigned step = 0U; step < 4U; ++step) {
            passed = passed &&
                     pcfx_machine_step(machine) == PCFX_STEP_OK;
        }
        passed = passed && machine->clock == 18U;
    }
    report_test("equal runs from reset give the same clock", passed);
}

/* Literal clock values at line, active span, frame and field boundaries. */
static void test_video_status(void)
{
    static const struct {
        uint64_t clock;
        uint16_t mode;
        uint16_t word;
    } words[] = {
        {0U, 0U, 0x0000U},       {1364U, 0U, 0x0000U},
        {1365U, 0U, 0x0020U},    {28958U, 0U, 0x02a0U},
        {30322U, 0U, 0x02c0U},   {30323U, 0U, 0x82c0U},
        {31346U, 0U, 0x82c0U},   {31347U, 0U, 0x02c0U},
        {356558U, 0U, 0xa0a0U},  {357923U, 0U, 0x20c0U},
        {358994U, 0U, 0x20c0U},  {358995U, 0U, 0x0000U},
        {357630U, 1U, 0x0000U},  {0U, 2U, 0x0000U},
        {358995U, 2U, 0x0000U},  {717990U, 2U, 0x4000U}
    };
    for (size_t index = 0U; index < sizeof(words) / sizeof(words[0]);
         ++index) {
        char name[64];
        (void)snprintf(name, sizeof(name), "video status at clock %lu mode %u",
                       (unsigned long)words[index].clock,
                       (unsigned)words[index].mode);
        /* The mode is in place from reset. */
        struct pcfx_video_raster raster;
        memset(&raster, 0, sizeof(raster));
        raster.mode = (uint8_t)words[index].mode;
        report_test(name, pcfx_video_status(&raster, words[index].clock) ==
                              words[index].word);
    }
}

static void test_video_status_port(void)
{
    static const struct {
        uint16_t first;
        uint32_t port;
        uint32_t address;
    } stops[] = {
        {0xe041U, 0x300U, 0x300U}, {0xe441U, 0x302U, 0x302U},
        {0xe441U, 0x304U, 0x304U}, {0xf041U, 0x301U, 0x301U},
        {0xf441U, 0x302U, 0x302U}, {0xf041U, 0x305U, 0x305U},
        {0xf441U, 0x306U, 0x306U}, {0xec41U, 0x300U, 0x302U}
    };
    static const uint64_t clocks[2] = {30323U, 357923U};
    bool passed;

    begin(0xe441U, 0U);
    machine->gpr[1] = 0x300U;
    machine->clock = 30323U;
    passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->gpr[2] == 0x82c0U;
    begin(0xe441U, 0U);
    machine->gpr[1] = 0x300U;
    machine->clock = 30322U;
    passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->gpr[2] == 0x02c0U;
    report_test("port 0x300 reads the status before its own cost", passed);

    passed = true;
    for (size_t index = 0U; index < sizeof(stops) / sizeof(stops[0]);
         ++index) {
        passed = passed && port_stops(stops[index].first, stops[index].port,
                                      stops[index].address);
    }
    report_test("video encoder neighbours stop", passed);

    begin(0xe441U, 0U);
    attach_ports(0U);
    machine->gpr[1] = 0x300U;
    report_test("an attached port device owns the status read",
                pcfx_machine_step(machine) == PCFX_STEP_OK &&
                    ports.count == 1U);

    passed = true;
    for (uint32_t port = 0x400U; port <= 0x500U; port += 0x100U) {
        for (size_t index = 0U; index < 2U; ++index) {
            begin(0xe441U, 0U);
            machine->gpr[1] = port;
            machine->gpr[2] = 0x5aU;
            machine->clock = clocks[index];
            passed = passed && pcfx_machine_step(machine) == PCFX_STEP_OK &&
                     machine->gpr[2] == 0U;
        }
    }
    report_test("video controller status stays zero as time passes", passed);
}

static void test_video_select(void)
{
    static struct pcfx_machine other;
    bool passed;

    begin(0U, 0U);
    passed = port_step(0xf441U, 0x300U, 0x0000ffa5U) == PCFX_STEP_OK &&
             port_step(0xe441U, 0x300U, 0U) == PCFX_STEP_OK &&
             (machine->gpr[2] & 0x1fU) == 0x05U &&
             port_step(0xf041U, 0x300U, 0xfbU) == PCFX_STEP_OK;
    machine->clock = 30323U;
    passed = passed && port_step(0xe441U, 0x300U, 0U) == PCFX_STEP_OK &&
             machine->gpr[2] == 0x82dbU;
    report_test("port 0x300 keeps five select bits in the status", passed);

    if (!pcfx_machine_reset(&other, rom, PCFX_ROM_SIZE)) {
        abort();
    }
    other.pc = PCFX_RESET_PC;
    put_halfword(PCFX_RESET_PC, 0xe441U);
    put_halfword(PCFX_RESET_PC + 2U, 0U);
    other.gpr[1] = 0x300U;
    passed = pcfx_machine_step(&other) == PCFX_STEP_OK && other.gpr[2] == 0U;
    report_test("another instance keeps its own encoder select", passed);

    begin(0xe441U, 0U);
    machine->gpr[1] = 0x300U;
    passed = pcfx_machine_step(machine) == PCFX_STEP_OK &&
             machine->gpr[2] == 0U;
    report_test("reset selects encoder register zero", passed);
}

/* The status word an IN.H of port 0x300 returns at a clock value. */
static bool status_at(uint64_t clock, uint16_t word)
{
    machine->clock = clock;
    return port_step(0xe441U, 0x300U, 0U) == PCFX_STEP_OK &&
           machine->gpr[2] == word;
}

/* OUT.H of a picture mode, register 0 selected at reset, at a clock value. */
static bool mode_at(uint64_t clock, uint16_t mode)
{
    machine->clock = clock;
    return port_step(0xf441U, 0x304U, mode) == PCFX_STEP_OK;
}

static void test_video_mode_write(void)
{
    bool passed;

    begin(0U, 0U);
    passed = mode_at(30323U, 0xfffdU) && status_at(30323U, 0x82c0U);
    report_test("a mode write leaves the line and tick in place", passed);

    begin(0U, 0U);
    passed = mode_at(357630U, 1U) && status_at(357630U, 0x20c0U) &&
             status_at(358995U, 0x0020U);
    report_test("a 262 line mode applies at the next line", passed);

    begin(0U, 0U);
    passed = mode_at(0U, 2U) && status_at(358995U, 0x0000U) &&
             status_at(717990U, 0x4000U) && mode_at(717991U, 0U) &&
             status_at(717992U, 0x4000U) && status_at(1076985U, 0x0000U);
    report_test("the odd field follows two interlaced frame starts", passed);

    begin(0U, 0U);
    passed = mode_at(0U, 2U) && status_at(717990U, 0x4000U);
    begin(0U, 0U);
    passed = passed && status_at(358995U, 0x0000U) &&
             status_at(717990U, 0x0000U);
    report_test("reset returns the picture mode to zero", passed);
}

static void test_video_data_registers(void)
{
    static const uint16_t refused[] = {0x03U, 0x16U, 0x1fU};
    bool passed = true;

    for (uint32_t select = 0x01U; select <= 0x15U; ++select) {
        if (select == 0x03U) {
            continue;
        }
        begin(0U, 0U);
        passed = passed &&
                 port_step(0xf441U, 0x300U, select) == PCFX_STEP_OK &&
                 port_step(0xf441U, 0x304U, 0xffffU) == PCFX_STEP_OK &&
                 port_step(0xf041U, 0x304U, 0xffU) == PCFX_STEP_OK &&
                 status_at(357630U, (uint16_t)(0x20c0U | select));
    }
    report_test("other encoder registers change no status", passed);

    passed = true;
    for (size_t index = 0U; index < sizeof(refused) / sizeof(refused[0]);
         ++index) {
        begin(0U, 0U);
        passed = passed &&
                 port_step(0xf441U, 0x300U, refused[index]) == PCFX_STEP_OK &&
                 port_step(0xf441U, 0x304U, 3U) == PCFX_STEP_STOPPED &&
                 machine->stop.cause == PCFX_FAULT_UNMAPPED_IO &&
                 machine->stop.address == 0x304U;
    }
    report_test("undefined encoder registers stop", passed);

    begin(0xf441U, 0U);
    attach_ports(0U);
    machine->gpr[1] = 0x304U;
    report_test("an attached port device owns the encoder data write",
                pcfx_machine_step(machine) == PCFX_STEP_OK &&
                    ports.count == 1U);
}

/* One write instruction, value r2 at address r1, from a cold reset with the
 * named selections. */
static void test_discarded_writes(void)
{
    static const struct {
        const char *name;
        uint16_t first;
        uint32_t address;
        uint32_t value;
        uint8_t king, encoder, vdc;
        unsigned count; /* 0 for a kept write */
    } cases[] = {
        {"a RAINBOW port write is counted", 0xf441U, 0x200U, 1U, 0, 0, 0, 1},
        {"a sound port write is counted", 0xf041U, 0x100U, 1U, 0, 0, 0, 1},
        {"a bus reset write is counted", 0xf441U, 0x700U, 1U, 0, 0, 0, 1},
        {"a priority write while unmasked is counted", 0xf441U, 0xe80U, 1U,
         0, 0, 0, 1},
        {"a video register with no storage is counted", 0xf441U, 0x404U, 1U,
         0, 0, 0x06, 1},
        {"an unkept encoder register is counted", 0xf441U, 0x304U, 1U, 0, 0x0aU,
         0, 1},
        {"an unkept KING register is counted", 0xf441U, 0x604U, 1U, 0x24, 0,
         0, 1},
        {"the kept encoder priority register 0x08 is not counted", 0xf441U,
         0x304U, 1U, 0, 8U, 0, 0},
        {"the kept encoder priority register 0x09 is not counted", 0xf441U,
         0x304U, 1U, 0, 9U, 0, 0},
        {"the kept KING BG0 priority register is not counted", 0xf441U, 0x604U,
         1U, 0x12, 0, 0, 0},
        {"the kept KING BG0 BAT base register is not counted", 0xf441U, 0x604U,
         1U, 0x20, 0, 0, 0},
        {"the kept KING BG0 X scroll register is not counted", 0xf441U, 0x604U,
         1U, 0x30, 0, 0, 0},
        {"KING 0x0B status write is not counted", 0xf441U, 0x604U, 0U, 0x0b, 0,
         0, 0},
        {"a word port write counts twice", 0xfc41U, 0x200U, 1U, 0, 0, 0, 2},
        {"a byte store above RAM is counted", 0xd041U, 0x00200000U, 1U, 0, 0,
         0, 1},
        {"a word store to the ignored window counts once", 0xdc41U,
         0xf8000000U, 1U, 0, 0, 0, 1},
        {"a kept KING register is not counted", 0xf441U, 0x604U, 1U, 0x09, 0,
         0, 0},
        {"a kept video register is not counted", 0xf441U, 0x404U, 1U, 0, 0,
         0x00, 0},
        {"the kept encoder mode is not counted", 0xf441U, 0x304U, 1U, 0, 0, 0,
         0},
        {"the kept encoder palette offset is not counted", 0xf441U, 0x304U, 1U,
         0, 1U, 0, 0},
        {"the kept encoder palette data is not counted", 0xf441U, 0x304U, 1U,
         0, 2U, 0, 0},
        {"the kept encoder offset register 0x04 is not counted", 0xf441U,
         0x304U, 1U, 0, 4U, 0, 0},
        {"the kept encoder offset register 0x05 is not counted", 0xf441U,
         0x304U, 1U, 0, 5U, 0, 0},
        {"the kept encoder offset register 0x06 is not counted", 0xf441U,
         0x304U, 1U, 0, 6U, 0, 0},
        {"the kept encoder offset register 0x07 is not counted", 0xf441U,
         0x304U, 1U, 0, 7U, 0, 0},
        {"the interrupt mask is not counted", 0xf441U, 0xe40U, 1U, 0, 0, 0,
         0},
        {"a RAM store is not counted", 0xdc41U, 0x40U, 1U, 0, 0, 0, 0}
    };
    for (size_t index = 0U; index < sizeof(cases) / sizeof(cases[0]);
         ++index) {
        uint64_t first = 0U;
        bool passed = true;

        for (unsigned run = 0U; run < 2U; ++run) {
            begin(cases[index].first, 0U);
            machine->gpr[1] = cases[index].address;
            machine->gpr[2] = cases[index].value;
            machine->king_select = cases[index].king;
            machine->video_select = cases[index].encoder;
            machine->vdc_select[0] = cases[index].vdc;
            machine->irq_mask = 0U;
            passed = passed && machine->discarded_writes == 0U &&
                     pcfx_machine_step(machine) == PCFX_STEP_OK &&
                     machine->discarded_writes == cases[index].count;
            if (run == 0U) {
                first = machine->discarded_writes;
            }
            passed = passed && machine->discarded_writes == first;
        }
        report_test(cases[index].name, passed);
    }
    begin(0xf441U, 0U);
    machine->gpr[1] = 0x604U;
    machine->king_select = 0x04U;
    report_test("a refused write is not counted",
                pcfx_machine_step(machine) == PCFX_STEP_STOPPED &&
                    machine->discarded_writes == 0U);
    begin(0xf441U, 0U);
    attach_ports(0U);
    machine->gpr[1] = 0x200U;
    report_test("a write to attached ports is not counted",
                pcfx_machine_step(machine) == PCFX_STEP_OK &&
                    ports.count == 1U && machine->discarded_writes == 0U);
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
    test_divide_exception();
    test_vbrecomp_cases();
    test_discarded_writes();
    test_excluded_opcodes();
    test_system_registers();
    test_loads();
    test_stores();
    test_ports();
    test_access_stops();
    test_ignored_window();
    test_open_range_loads();
    test_king_select();
    test_king_data();
    test_drive();
    test_drive_refusal_report();
    test_drive_receive();
    test_king_subchannel();
    test_king_subchannel_read();
    test_king_status();
    test_king_read_back();
    test_king_memory();
    test_king_memory_reads();
    test_king_write_width();
    test_king_nothing_to_report();
    test_king_dma_reads();
    test_king_register_report();
    test_bus_reset_port();
    test_backup_control_port();
    test_backup_blank();
    test_backup_gating();
    test_backup_access();
    test_backup_bounds();
    test_unused_range_loads();
    test_vdc_select();
    test_vdc_data();
    test_vdc_status();
    test_rainbow_ports();
    test_sound_ports();
    test_jal_and_reti();
    test_halfword_sweep();
    test_instruction_costs();
    test_interrupt_entry();
    test_timer();
    test_interrupt_controller();
    test_interrupt_gates();
    test_interrupt_replay();
    test_halt();
    test_vdc_sprite_transfer();
    test_vdc_copy();
    test_vdc_busy();
    test_raster_interrupt();
    test_adpcm();
    test_unused_port();
    test_mirrored_unused();
    test_vertical_blank();
    test_idle_pad_ports();
    test_pad_data();
    test_pad_scan();
    test_clock_stops_and_replay();
    test_video_status();
    test_video_status_port();
    test_video_select();
    test_video_mode_write();
    test_video_data_registers();
    if (!quiet) {
        printf("1..%u\n", test_number);
    }
    free(machine);
    free(rom);
    /* A run that checked nothing has not passed. */
    return failures == 0 && test_number != 0U ? EXIT_SUCCESS
                                             : EXIT_FAILURE;
}
