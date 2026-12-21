/* Machine witness for the MEDIA-03 drive: the SCSI subset, the one-sector
 * FIFO, the KING DMA start and the per-source interrupt acknowledgement.
 *
 * The witness drives the built-in KING ports through an authored V810 program,
 * exactly as the guest does: it selects a register, writes the drive bus and
 * reads the DATA_IN response. It then inspects the machine's own state and KING
 * memory. No host shortcut reaches the drive. */

#define _POSIX_C_SOURCE 200809L

#include "pcfx_machine.h"
#include "pcfx_ports.h"

#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PROGRAM_PC UINT32_C(0xffff8000)
#define STEP_BUDGET 500000U
#define IMAGE_SECTOR_BYTES PCFX_DISC_SECTOR_SIZE
#define USER_OFFSET 16U

/* Scratch RAM the authored program stores results into. MOVEA sign-extends its
 * 16-bit immediate, so every address stays below 0x8000. */
#define STORE_IMAGE UINT16_C(0x1000)
#define STORE_STATUS UINT16_C(0x3000)
#define STORE_TOC UINT16_C(0x3100)
#define STORE_HEADER UINT16_C(0x3200)
#define STORE_SENSE UINT16_C(0x3300)
#define STORE_INQUIRY UINT16_C(0x3400)
#define STORE_KING UINT16_C(0x3500)

#define SEL UINT16_C(0x04)
#define ACK UINT16_C(0x10)
#define SEL_ACK UINT16_C(0x14)
#define RST UINT16_C(0x80)
#define KING_SELECT UINT16_C(0x0600)
#define KING_DATA UINT16_C(0x0604)
#define KING_DATA_HIGH UINT16_C(0x0606)

static unsigned test_number;
static unsigned failures;
static bool quiet;

static void report_test(const char *name, bool passed, const char *detail)
{
    ++test_number;
    if (!quiet || !passed) {
        printf("%s %u - %s\n", passed ? "ok" : "not ok", test_number, name);
        if (!passed && detail != NULL) {
            printf("# %s\n", detail);
        }
    }
    if (!passed) {
        ++failures;
    }
}

/* ---- V810 program emitters ------------------------------------------- */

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

static bool emit_short(uint8_t *rom, uint32_t *pc, uint16_t instruction)
{
    if (pc == NULL || *pc > UINT32_MAX - 1U) {
        return false;
    }
    if (!emit_halfword(rom, *pc, instruction)) {
        return false;
    }
    *pc += 2U;
    return true;
}

static bool emit_instruction(uint8_t *rom,
                             uint32_t *pc,
                             uint16_t first,
                             uint16_t second)
{
    if (pc == NULL || *pc > UINT32_MAX - 3U) {
        return false;
    }
    if (!emit_halfword(rom, *pc, first) ||
        !emit_halfword(rom, *pc + 2U, second)) {
        return false;
    }
    *pc += 4U;
    return true;
}

/* NEC V810 formats: opcode[15:10], reg2[9:5], reg1[4:0]. */
static uint16_t reg_opcode(uint16_t opcode, unsigned reg1, unsigned reg2)
{
    return (uint16_t)((uint16_t)(opcode << 10) |
                      (uint16_t)((reg2 & 31U) << 5) | (uint16_t)(reg1 & 31U));
}

/* MOVEA imm16, r0, reg. */
static bool emit_movea(uint8_t *rom, uint32_t *pc, unsigned reg, uint16_t value)
{
    return emit_instruction(rom, pc, reg_opcode(UINT16_C(0x28), 0U, reg),
                            value);
}

/* OUT.H reg, port[r0]. */
static bool emit_out_h(uint8_t *rom, uint32_t *pc, unsigned reg, uint16_t port)
{
    return emit_instruction(rom, pc, reg_opcode(UINT16_C(0x3d), 0U, reg), port);
}

/* IN.H reg, port[r0]. */
static bool emit_in_h(uint8_t *rom, uint32_t *pc, unsigned reg, uint16_t port)
{
    return emit_instruction(rom, pc, reg_opcode(UINT16_C(0x39), 0U, reg), port);
}

/* ST.B reg, 0[base]. */
static bool emit_st_b(uint8_t *rom,
                      uint32_t *pc,
                      unsigned base,
                      unsigned value)
{
    return emit_instruction(rom, pc, reg_opcode(UINT16_C(0x34), base, value),
                            UINT16_C(0));
}

/* ST.H reg, 0[base]. */
static bool emit_st_h(uint8_t *rom,
                      uint32_t *pc,
                      unsigned base,
                      unsigned value)
{
    return emit_instruction(rom, pc, reg_opcode(UINT16_C(0x35), base, value),
                            UINT16_C(0));
}

/* ADDI imm16, src, dst. */
static bool emit_addi(uint8_t *rom,
                      uint32_t *pc,
                      unsigned src,
                      unsigned dst,
                      uint16_t immediate)
{
    return emit_instruction(rom, pc, reg_opcode(UINT16_C(0x29), src, dst),
                            immediate);
}

/* JR disp26. */
static bool emit_jr(uint8_t *rom, uint32_t address, uint32_t target)
{
    uint32_t displacement = (target - address) & UINT32_C(0x03fffffe);
    uint16_t first =
        (uint16_t)(UINT16_C(0xa800) | ((displacement >> 16) & UINT32_C(0x03ff)));
    uint16_t second = (uint16_t)(displacement & UINT32_C(0x0000ffff));
    return emit_halfword(rom, address, first) &&
           emit_halfword(rom, address + 2U, second);
}

/* BNE disp9 to target (condition 10, loop while not zero). */
static bool emit_bne(uint8_t *rom, uint32_t *pc, uint32_t target)
{
    uint32_t displacement = target - *pc;
    uint16_t instruction;
    if ((displacement & 1U) != 0U ||
        (displacement > UINT32_C(254) &&
         displacement < UINT32_MAX - UINT32_C(255))) {
        return false;
    }
    instruction = (uint16_t)(UINT16_C(0x8000) | (UINT16_C(10) << 9) |
                             (uint16_t)(displacement & UINT32_C(0x01fe)));
    return emit_short(rom, pc, instruction);
}

static bool emit_reset_jump(uint8_t *rom)
{
    return emit_jr(rom, PCFX_RESET_PC, PROGRAM_PC);
}

/* ---- Authored guest program ----------------------------------------- */

/* Resets the drive bus to BUS_FREE, then sends one command block and releases
 * ACK after every byte. r7 is zero, r8 is SEL|ACK and r9 is SEL. */
static bool emit_send(uint8_t *rom, uint32_t *pc, const uint8_t *cdb, size_t len)
{
    size_t index;

    if (!emit_movea(rom, pc, 6U, 1U) || !emit_out_h(rom, pc, 6U, KING_SELECT) ||
        !emit_movea(rom, pc, 10U, RST) ||
        !emit_out_h(rom, pc, 10U, KING_DATA) ||
        !emit_out_h(rom, pc, 7U, KING_DATA) ||
        !emit_out_h(rom, pc, 9U, KING_DATA)) {
        return false;
    }
    for (index = 0U; index < len; ++index) {
        if (!emit_movea(rom, pc, 6U, 0U) ||
            !emit_out_h(rom, pc, 6U, KING_SELECT) ||
            !emit_movea(rom, pc, 10U, cdb[index]) ||
            !emit_out_h(rom, pc, 10U, KING_DATA) ||
            !emit_movea(rom, pc, 6U, 1U) ||
            !emit_out_h(rom, pc, 6U, KING_SELECT) ||
            !emit_out_h(rom, pc, 8U, KING_DATA) ||
            !emit_out_h(rom, pc, 9U, KING_DATA)) {
            return false;
        }
    }
    return true;
}

/* Takes count DATA_IN bytes from the drive's receive path into RAM at store. */
static bool emit_read_data(uint8_t *rom,
                           uint32_t *pc,
                           size_t count,
                           uint16_t store)
{
    uint32_t loop;

    if (!emit_movea(rom, pc, 6U, 2U) || !emit_out_h(rom, pc, 6U, KING_SELECT) ||
        !emit_movea(rom, pc, 10U, 2U) ||
        !emit_out_h(rom, pc, 10U, KING_DATA) ||
        !emit_movea(rom, pc, 6U, 7U) || !emit_out_h(rom, pc, 6U, KING_SELECT) ||
        !emit_out_h(rom, pc, 10U, KING_DATA) ||
        !emit_movea(rom, pc, 1U, store) ||
        !emit_movea(rom, pc, 2U, (uint16_t)count)) {
        return false;
    }
    loop = *pc;
    if (!emit_movea(rom, pc, 6U, 5U) || !emit_out_h(rom, pc, 6U, KING_SELECT) ||
        !emit_in_h(rom, pc, 10U, KING_DATA_HIGH) ||
        !emit_st_b(rom, pc, 1U, 10U) || !emit_addi(rom, pc, 1U, 1U, 1U) ||
        !emit_addi(rom, pc, 2U, 2U, UINT16_C(0xffff)) ||
        !emit_bne(rom, pc, loop)) {
        return false;
    }
    return true;
}

/* Reads the STATUS byte the drive put on the data bus into RAM at store. */
static bool emit_read_status(uint8_t *rom, uint32_t *pc, uint16_t store)
{
    return emit_movea(rom, pc, 6U, 0U) && emit_out_h(rom, pc, 6U, KING_SELECT) &&
           emit_in_h(rom, pc, 10U, KING_DATA) &&
           emit_movea(rom, pc, 1U, store) && emit_st_b(rom, pc, 1U, 10U);
}

/* Reads the 0x600 KING status halfword into RAM at store. */
static bool emit_read_king_status(uint8_t *rom, uint32_t *pc, uint16_t store)
{
    return emit_in_h(rom, pc, 10U, KING_SELECT) &&
           emit_movea(rom, pc, 1U, store) && emit_st_h(rom, pc, 1U, 10U);
}

/* Reads register 0x07's low half, the drive interrupt acknowledge. */
static bool emit_ack_drive(uint8_t *rom, uint32_t *pc)
{
    return emit_movea(rom, pc, 6U, 7U) && emit_out_h(rom, pc, 6U, KING_SELECT) &&
           emit_in_h(rom, pc, 10U, KING_DATA);
}

/* Reads register 0x0B's low half, the DMA interrupt acknowledge. */
static bool emit_ack_dma(uint8_t *rom, uint32_t *pc)
{
    return emit_movea(rom, pc, 6U, 0x0bU) &&
           emit_out_h(rom, pc, 6U, KING_SELECT) &&
           emit_in_h(rom, pc, 10U, KING_DATA);
}

/* Programs the KING DMA address, size, page and an accepted 0x0B start. */
static bool emit_dma(uint8_t *rom,
                     uint32_t *pc,
                     uint16_t page,
                     uint16_t address,
                     uint16_t size,
                     uint16_t start)
{
    return emit_movea(rom, pc, 6U, 0x0fU) &&
           emit_out_h(rom, pc, 6U, KING_SELECT) &&
           emit_movea(rom, pc, 10U, page) &&
           emit_out_h(rom, pc, 10U, KING_DATA) &&
           emit_movea(rom, pc, 6U, 0x09U) &&
           emit_out_h(rom, pc, 6U, KING_SELECT) &&
           emit_movea(rom, pc, 10U, address) &&
           emit_out_h(rom, pc, 10U, KING_DATA) &&
           emit_movea(rom, pc, 6U, 0x0aU) &&
           emit_out_h(rom, pc, 6U, KING_SELECT) &&
           emit_movea(rom, pc, 10U, size) &&
           emit_out_h(rom, pc, 10U, KING_DATA) &&
           emit_movea(rom, pc, 6U, 0x0bU) &&
           emit_out_h(rom, pc, 6U, KING_SELECT) &&
           emit_movea(rom, pc, 10U, start) &&
           emit_out_h(rom, pc, 10U, KING_DATA);
}

static bool emit_prologue(uint8_t *rom, uint32_t *pc)
{
    return emit_reset_jump(rom) && emit_movea(rom, pc, 7U, 0U) &&
           emit_movea(rom, pc, 8U, SEL_ACK) && emit_movea(rom, pc, 9U, SEL);
}

static bool emit_finish(uint8_t *rom, uint32_t *pc)
{
    return emit_jr(rom, *pc, *pc);
}

static bool run_program(struct pcfx_machine *machine)
{
    unsigned step;
    for (step = 0U; step < STEP_BUDGET; ++step) {
        uint32_t pc = machine->pc;
        if (pcfx_machine_step(machine) != PCFX_STEP_OK) {
            return false;
        }
        if (machine->pc == pc) {
            return true; /* the authored JR self loop */
        }
    }
    return false;
}

/* ---- Fixture --------------------------------------------------------- */

struct fixture {
    uint8_t *rom;
    struct pcfx_machine *machine;
    uint8_t *image;
    size_t image_size;
    int fd;
    struct pcfx_disc_view view;
};

static void fill_image(uint8_t *image, unsigned sectors)
{
    unsigned sector;
    for (sector = 0U; sector < sectors; ++sector) {
        uint8_t *raw = image + (size_t)sector * IMAGE_SECTOR_BYTES;
        unsigned index;
        memset(raw, 0, IMAGE_SECTOR_BYTES);
        raw[0] = 0x00U;
        for (index = 1U; index < 11U; ++index) {
            raw[index] = 0xffU;
        }
        raw[11] = 0x00U;
        raw[15] = 1U; /* Mode 1 */
        for (index = 0U; index < PCFX_DISC_USER_SIZE; ++index) {
            raw[USER_OFFSET + index] =
                (uint8_t)((sector * 37U + index * 7U + 3U) & 0xffU);
        }
    }
}

static bool fixture_init(struct fixture *fixture, unsigned sectors)
{
    char path[] = "/tmp/scsi_witness_image_XXXXXX";
    size_t written = 0U;

    memset(fixture, 0, sizeof(*fixture));
    fixture->fd = -1;
    fixture->rom = (uint8_t *)calloc(PCFX_ROM_SIZE, 1U);
    fixture->machine =
        (struct pcfx_machine *)calloc(1U, sizeof(struct pcfx_machine));
    fixture->image_size = (size_t)sectors * IMAGE_SECTOR_BYTES;
    fixture->image = (uint8_t *)calloc(fixture->image_size, 1U);
    if (fixture->rom == NULL || fixture->machine == NULL ||
        fixture->image == NULL) {
        return false;
    }
    fill_image(fixture->image, sectors);
    fixture->fd = mkstemp(path);
    if (fixture->fd < 0) {
        return false;
    }
    (void)unlink(path);
    while (written < fixture->image_size) {
        ssize_t count = write(fixture->fd, fixture->image + written,
                              fixture->image_size - written);
        if (count <= 0) {
            return false;
        }
        written += (size_t)count;
    }
    if (!pcfx_machine_reset(fixture->machine, fixture->rom, PCFX_ROM_SIZE)) {
        return false;
    }
    fixture->view.fd = fixture->fd;
    fixture->view.image_size = fixture->image_size;
    fixture->view.image_offset = 0U;
    fixture->view.sector_count = sectors;
    fixture->view.index01_file_sector = 0U;
    fixture->view.track_start_lba = 0U;
    fixture->view.track_user_sectors = sectors;
    fixture->view.mode = 1U;
    fixture->view.present = true;
    return pcfx_machine_load_disc(fixture->machine, &fixture->view);
}

/* Reloads the machine from the fixture's view, so each scripted command starts
 * from the reset program entry. */
static bool fixture_reload(struct fixture *fixture)
{
    return pcfx_machine_reset(fixture->machine, fixture->rom, PCFX_ROM_SIZE) &&
           pcfx_machine_load_disc(fixture->machine, &fixture->view);
}

static void fixture_free(struct fixture *fixture)
{
    if (fixture->fd >= 0) {
        (void)close(fixture->fd);
    }
    free(fixture->image);
    free(fixture->machine);
    free(fixture->rom);
    memset(fixture, 0, sizeof(*fixture));
    fixture->fd = -1;
}

static uint8_t expected_user(const struct fixture *fixture,
                             unsigned sector,
                             unsigned index)
{
    return fixture->image[(size_t)sector * IMAGE_SECTOR_BYTES + USER_OFFSET +
                          index];
}

/* ---- Command helpers ------------------------------------------------- */

static void cdb_read6(uint8_t *cdb, uint32_t lba, uint8_t count)
{
    memset(cdb, 0, 6U);
    cdb[0] = 0x08U;
    cdb[1] = (uint8_t)((lba >> 16) & 0x1fU);
    cdb[2] = (uint8_t)(lba >> 8);
    cdb[3] = (uint8_t)lba;
    cdb[4] = count;
}

static void cdb_read10(uint8_t *cdb, uint32_t lba, uint16_t count)
{
    memset(cdb, 0, 10U);
    cdb[0] = 0x28U;
    cdb[2] = (uint8_t)(lba >> 24);
    cdb[3] = (uint8_t)(lba >> 16);
    cdb[4] = (uint8_t)(lba >> 8);
    cdb[5] = (uint8_t)lba;
    cdb[7] = (uint8_t)(count >> 8);
    cdb[8] = (uint8_t)count;
}

static void cdb_read_header(uint8_t *cdb, uint32_t lba, bool msf, uint16_t alloc)
{
    memset(cdb, 0, 10U);
    cdb[0] = 0x44U;
    cdb[1] = msf ? 0x02U : 0x00U;
    cdb[2] = (uint8_t)(lba >> 24);
    cdb[3] = (uint8_t)(lba >> 16);
    cdb[4] = (uint8_t)(lba >> 8);
    cdb[5] = (uint8_t)lba;
    cdb[7] = (uint8_t)(alloc >> 8);
    cdb[8] = (uint8_t)alloc;
}

static void cdb_read_toc(uint8_t *cdb,
                         bool msf,
                         uint8_t track,
                         uint16_t alloc)
{
    memset(cdb, 0, 10U);
    cdb[0] = 0x43U;
    cdb[1] = msf ? 0x02U : 0x00U;
    cdb[6] = track;
    cdb[7] = (uint8_t)(alloc >> 8);
    cdb[8] = (uint8_t)alloc;
}

static void cdb_mode_sense(uint8_t *cdb, uint8_t page, uint8_t alloc)
{
    memset(cdb, 0, 6U);
    cdb[0] = 0x1aU;
    cdb[2] = page;
    cdb[4] = alloc;
}

static void cdb_seek6(uint8_t *cdb, uint32_t lba)
{
    memset(cdb, 0, 6U);
    cdb[0] = 0x0bU;
    cdb[1] = (uint8_t)((lba >> 16) & 0x1fU);
    cdb[2] = (uint8_t)(lba >> 8);
    cdb[3] = (uint8_t)lba;
}

/* Sends one command, then either reads count DATA_IN bytes and the GOOD status,
 * or reads the CHECK CONDITION status and the 18-byte sense reply. */
static bool script_command(struct fixture *fixture,
                           const uint8_t *cdb,
                           size_t length,
                           size_t count,
                           bool sense)
{
    uint32_t pc = PROGRAM_PC;
    if (!emit_prologue(fixture->rom, &pc) ||
        !emit_send(fixture->rom, &pc, cdb, length)) {
        return false;
    }
    if (count != 0U) {
        if (!emit_read_data(fixture->rom, &pc, count, STORE_IMAGE) ||
            !emit_read_status(fixture->rom, &pc, STORE_STATUS)) {
            return false;
        }
    } else {
        if (!emit_read_status(fixture->rom, &pc, STORE_STATUS)) {
            return false;
        }
    }
    if (sense) {
        const uint8_t request_sense[6] = {0x03U, 0U, 0U, 0U, 18U, 0U};
        if (!emit_send(fixture->rom, &pc, request_sense, sizeof(request_sense)) ||
            !emit_read_data(fixture->rom, &pc, 18U, STORE_SENSE)) {
            return false;
        }
    }
    return emit_finish(fixture->rom, &pc);
}

static bool run_command(struct fixture *fixture,
                        const uint8_t *cdb,
                        size_t length,
                        size_t count,
                        bool sense)
{
    if (!script_command(fixture, cdb, length, count, sense)) {
        return false;
    }
    return run_program(fixture->machine);
}

static uint8_t stored_byte(const struct fixture *fixture, uint16_t address)
{
    return fixture->machine->ram[address];
}

/* ---- Tests ----------------------------------------------------------- */

static void test_read6_dma(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[6];
    bool passed = false;
    unsigned index;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("READ(6) sector reaches KING memory through 0x0B", false,
                    "fixture");
        return;
    }
    cdb_read6(cdb, 0U, 1U);
    {
        uint32_t pc = PROGRAM_PC;
        if (!emit_prologue(fixture.rom, &pc) ||
            !emit_send(fixture.rom, &pc, cdb, sizeof(cdb)) ||
            !emit_dma(fixture.rom, &pc, 0U, 0U, PCFX_DISC_USER_SIZE, 3U) ||
            !emit_finish(fixture.rom, &pc) || !run_program(fixture.machine)) {
            fixture_free(&fixture);
            report_test("READ(6) sector reaches KING memory through 0x0B",
                        false, "program");
            return;
        }
    }
    passed = !fixture.machine->stopped &&
             fixture.machine->king_dma_interrupt &&
             fixture.machine->king_dma_address ==
                 (PCFX_DISC_USER_SIZE / 2U) &&
             fixture.machine->king_dma_size == 0U;
    for (index = 0U; passed && index < PCFX_DISC_USER_SIZE / 2U; ++index) {
        uint16_t expected =
            (uint16_t)(expected_user(&fixture, 0U, index * 2U) |
                       ((uint16_t)expected_user(&fixture, 0U, index * 2U + 1U)
                        << 8));
        passed = fixture.machine->king_memory[0][index] == expected;
    }
    report_test("READ(6) sector reaches KING memory through 0x0B", passed,
                "halfword order or interrupt");
    fixture_free(&fixture);
}

static void test_read6_page_one(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[6];
    bool passed = false;
    unsigned index;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("DMA start selects KING page 1", false, "fixture");
        return;
    }
    cdb_read6(cdb, 0U, 1U);
    {
        uint32_t pc = PROGRAM_PC;
        if (!emit_prologue(fixture.rom, &pc) ||
            !emit_send(fixture.rom, &pc, cdb, sizeof(cdb)) ||
            !emit_dma(fixture.rom, &pc, 1U, 0U, PCFX_DISC_USER_SIZE, 3U) ||
            !emit_finish(fixture.rom, &pc) || !run_program(fixture.machine)) {
            fixture_free(&fixture);
            report_test("DMA start selects KING page 1", false, "program");
            return;
        }
    }
    passed = !fixture.machine->stopped;
    for (index = 0U; passed && index < PCFX_DISC_USER_SIZE / 2U; ++index) {
        uint16_t expected =
            (uint16_t)(expected_user(&fixture, 0U, index * 2U) |
                       ((uint16_t)expected_user(&fixture, 0U, index * 2U + 1U)
                        << 8));
        passed = fixture.machine->king_memory[1][index] == expected &&
                 fixture.machine->king_memory[0][index] == 0U;
    }
    report_test("DMA start selects KING page 1", passed,
                "page 1 or page 0 differs");
    fixture_free(&fixture);
}

static void test_read6_two_sectors(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[6];
    bool passed = false;
    unsigned index;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("two-sector READ(6) serves both sectors in order", false,
                    "fixture");
        return;
    }
    cdb_read6(cdb, 0U, 2U);
    if (!run_command(&fixture, cdb, sizeof(cdb), 2U * PCFX_DISC_USER_SIZE,
                     false)) {
        fixture_free(&fixture);
        report_test("two-sector READ(6) serves both sectors in order", false,
                    "program");
        return;
    }
    passed = !fixture.machine->stopped &&
             fixture.machine->drive.sectors_served == 2U;
    for (index = 0U; passed && index < PCFX_DISC_USER_SIZE; ++index) {
        passed = fixture.machine->ram[STORE_IMAGE + index] ==
                 expected_user(&fixture, 0U, index);
    }
    for (index = 0U; passed && index < PCFX_DISC_USER_SIZE; ++index) {
        passed = fixture.machine->ram[STORE_IMAGE + PCFX_DISC_USER_SIZE + index] ==
                 expected_user(&fixture, 1U, index);
    }
    report_test("two-sector READ(6) serves both sectors in order", passed,
                "sectors or bytes differ");
    fixture_free(&fixture);
}

/* A READ whose sectors are taken only by DMA: the response must advance with
 * the FIFO, refill at the sector boundary and finish in STATUS, not stall in
 * DATA_IN after sector 1. */
static void test_read6_dma_two_sectors(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[6];
    uint32_t pc = PROGRAM_PC;
    bool passed;
    unsigned index;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("a two-sector READ drains fully through 0x0B to GOOD", false,
                    "fixture");
        return;
    }
    cdb_read6(cdb, 0U, 2U);
    if (!emit_prologue(fixture.rom, &pc) ||
        !emit_send(fixture.rom, &pc, cdb, sizeof(cdb)) ||
        !emit_dma(fixture.rom, &pc, 0U, 0U,
                  2U * PCFX_DISC_USER_SIZE, 3U) ||
        !emit_finish(fixture.rom, &pc) || !run_program(fixture.machine)) {
        fixture_free(&fixture);
        report_test("a two-sector READ drains fully through 0x0B to GOOD", false,
                    "program");
        return;
    }
    passed = !fixture.machine->stopped &&
             fixture.machine->king_dma_interrupt &&
             fixture.machine->king_dma_size == 0U &&
             fixture.machine->drive.sectors_served == 2U &&
             !fixture.machine->drive.read_active &&
             fixture.machine->drive.remaining_sectors == 0U &&
             fixture.machine->drive.phase == PCFX_DRIVE_STATUS;
    for (index = 0U; passed && index < PCFX_DISC_USER_SIZE / 2U; ++index) {
        uint16_t expected =
            (uint16_t)(expected_user(&fixture, 0U, index * 2U) |
                       ((uint16_t)expected_user(&fixture, 0U, index * 2U + 1U)
                        << 8));
        passed = fixture.machine->king_memory[0][index] == expected;
    }
    for (index = 0U; passed && index < PCFX_DISC_USER_SIZE / 2U; ++index) {
        uint16_t expected =
            (uint16_t)(expected_user(&fixture, 1U, index * 2U) |
                       ((uint16_t)expected_user(&fixture, 1U, index * 2U + 1U)
                        << 8));
        passed = fixture.machine->king_memory[0]
                                           [PCFX_DISC_USER_SIZE / 2U + index] ==
                 expected;
    }
    report_test("a two-sector READ drains fully through 0x0B to GOOD", passed,
                "sectors, DMA state or KING bytes differ");
    fixture_free(&fixture);
}

/* A bus reset during a multi-sector READ drops the in-flight state, so a
 * following REQUEST SENSE returns its 18 bytes and STATUS, with no stale
 * 2048-byte sector appended. */
static void test_reset_clears_read(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[6];
    const uint8_t sense[6] = {0x03U, 0U, 0U, 0U, 18U, 0U};
    uint32_t pc = PROGRAM_PC;
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("a bus reset clears a partial multi-sector READ", false,
                    "fixture");
        return;
    }
    cdb_read6(cdb, 0U, 2U);
    if (!emit_prologue(fixture.rom, &pc) ||
        !emit_send(fixture.rom, &pc, cdb, sizeof(cdb)) ||
        !emit_read_data(fixture.rom, &pc, 1U, STORE_IMAGE) ||
        !emit_send(fixture.rom, &pc, sense, sizeof(sense)) ||
        !emit_read_data(fixture.rom, &pc, 18U, STORE_SENSE) ||
        !emit_read_status(fixture.rom, &pc, STORE_STATUS) ||
        !emit_finish(fixture.rom, &pc) || !run_program(fixture.machine)) {
        fixture_free(&fixture);
        report_test("a bus reset clears a partial multi-sector READ", false,
                    "program");
        return;
    }
    passed = !fixture.machine->stopped &&
             stored_byte(&fixture, STORE_STATUS) == 0U &&
             fixture.machine->drive.sectors_served == 1U &&
             !fixture.machine->drive.read_active &&
             fixture.machine->drive.remaining_sectors == 0U &&
             fixture.machine->drive.phase == PCFX_DRIVE_STATUS;
    report_test("a bus reset clears a partial multi-sector READ", passed,
                "a stale sector reached the sense reply or the phase");
    fixture_free(&fixture);
}

static void test_stale_interrupt(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[6];
    bool passed = false;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("an accepted 0x0B start clears a stale interrupt", false,
                    "fixture");
        return;
    }
    fixture.machine->king_dma_interrupt = true;
    cdb_read6(cdb, 0U, 1U);
    {
        uint32_t pc = PROGRAM_PC;
        if (!emit_prologue(fixture.rom, &pc) ||
            !emit_send(fixture.rom, &pc, cdb, sizeof(cdb)) ||
            !emit_dma(fixture.rom, &pc, 0U, 0U, 4096U, 3U) ||
            !emit_finish(fixture.rom, &pc) || !run_program(fixture.machine)) {
            fixture_free(&fixture);
            report_test("an accepted 0x0B start clears a stale interrupt",
                        false, "program");
            return;
        }
    }
    passed = !fixture.machine->stopped &&
             !fixture.machine->king_dma_interrupt &&
             fixture.machine->king_dma_size == 4096U - PCFX_DISC_USER_SIZE;
    report_test("an accepted 0x0B start clears a stale interrupt", passed,
                "interrupt or size");
    fixture_free(&fixture);
}

/* A start-only 0x0B write drains the sector and forces the status bit the
 * authored loader's 0x600 poll reads. */
static void test_dma_start_only(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[6];
    uint32_t pc = PROGRAM_PC;
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("a start-only 0x0B write drains and raises the interrupt",
                    false, "fixture");
        return;
    }
    cdb_read6(cdb, 0U, 1U);
    if (!emit_prologue(fixture.rom, &pc) ||
        !emit_send(fixture.rom, &pc, cdb, sizeof(cdb)) ||
        !emit_dma(fixture.rom, &pc, 0U, 0U, PCFX_DISC_USER_SIZE, 1U) ||
        !emit_finish(fixture.rom, &pc) || !run_program(fixture.machine)) {
        fixture_free(&fixture);
        report_test("a start-only 0x0B write drains and raises the interrupt",
                    false, "program");
        return;
    }
    passed = !fixture.machine->stopped &&
             fixture.machine->king_dma_status_bit1 &&
             fixture.machine->king_dma_interrupt &&
             fixture.machine->king_dma_size == 0U &&
             fixture.machine->drive.sectors_served == 1U;
    report_test("a start-only 0x0B write drains and raises the interrupt",
                passed, "status bit, interrupt, size or served");
    fixture_free(&fixture);
}

/* An arm-only 0x0B write (bit 1, no start bit) sets the status bit and drains
 * nothing. */
static void test_dma_arm_only(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[6];
    uint32_t pc = PROGRAM_PC;
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("an armed 0x0B write does not start DMA", false, "fixture");
        return;
    }
    cdb_read6(cdb, 0U, 1U);
    if (!emit_prologue(fixture.rom, &pc) ||
        !emit_send(fixture.rom, &pc, cdb, sizeof(cdb)) ||
        !emit_dma(fixture.rom, &pc, 0U, 0U, PCFX_DISC_USER_SIZE, 2U) ||
        !emit_finish(fixture.rom, &pc) || !run_program(fixture.machine)) {
        fixture_free(&fixture);
        report_test("an armed 0x0B write does not start DMA", false, "program");
        return;
    }
    passed = !fixture.machine->stopped &&
             fixture.machine->king_dma_status_bit1 &&
             !fixture.machine->king_dma_interrupt &&
             fixture.machine->king_dma_size == PCFX_DISC_USER_SIZE &&
             fixture.machine->drive.fifo_position == 0U &&
             fixture.machine->king_memory[0][0] == 0U;
    report_test("an armed 0x0B write does not start DMA", passed,
                "status bit, size, FIFO or KING bytes");
    fixture_free(&fixture);
}

static void test_unit_ready(void)
{
    struct fixture fixture = {.fd = -1};
    const uint8_t cdb[6] = {0x00U, 0U, 0U, 0U, 0U, 0U};
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("TEST UNIT READY returns GOOD with a disc", false,
                    "fixture");
        return;
    }
    passed = run_command(&fixture, cdb, sizeof(cdb), 0U, false) &&
             stored_byte(&fixture, STORE_STATUS) == 0U;
    report_test("TEST UNIT READY returns GOOD with a disc", passed, "status");
    fixture_free(&fixture);
}

static void test_read_header(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[10];
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("READ HEADER returns mode and LBA", false, "fixture");
        return;
    }
    cdb_read_header(cdb, 1U, false, 8U);
    passed = run_command(&fixture, cdb, sizeof(cdb), 8U, false) &&
             stored_byte(&fixture, STORE_IMAGE + 0U) == 1U &&
             stored_byte(&fixture, STORE_IMAGE + 4U) == 0U &&
             stored_byte(&fixture, STORE_IMAGE + 5U) == 0U &&
             stored_byte(&fixture, STORE_IMAGE + 6U) == 0U &&
             stored_byte(&fixture, STORE_IMAGE + 7U) == 1U &&
             stored_byte(&fixture, STORE_STATUS) == 0U;
    report_test("READ HEADER returns mode and LBA", passed, "bytes or status");
    fixture_free(&fixture);
}

static void test_read_header_msf(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[10];
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("READ HEADER honors the MSF bit", false, "fixture");
        return;
    }
    cdb_read_header(cdb, 1U, true, 8U);
    passed = run_command(&fixture, cdb, sizeof(cdb), 8U, false) &&
             stored_byte(&fixture, STORE_IMAGE + 4U) == 0U &&
             stored_byte(&fixture, STORE_IMAGE + 5U) == 0x00U &&
             stored_byte(&fixture, STORE_IMAGE + 6U) == 0x02U &&
             stored_byte(&fixture, STORE_IMAGE + 7U) == 0x01U;
    report_test("READ HEADER honors the MSF bit", passed, "MSF bytes");
    fixture_free(&fixture);
}

static void test_post_burst(void)
{
    struct fixture fixture = {.fd = -1};
    bool passed = false;
    uint32_t pc = PROGRAM_PC;
    const uint8_t tur[6] = {0x00U, 0U, 0U, 0U, 0U, 0U};
    uint8_t toc4[10];
    uint8_t toc12[10];
    uint8_t header[10];
    const uint8_t sense[6] = {0x03U, 0U, 0U, 0U, 18U, 0U};
    const uint8_t prevent[6] = {0x1eU, 0U, 0U, 0U, 0U, 0U};

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("CD-in POST burst replays exactly", false, "fixture");
        return;
    }
    cdb_read_toc(toc4, false, 1U, 4U);
    cdb_read_toc(toc12, true, 1U, 12U);
    cdb_read_header(header, 0U, false, 8U);
    if (!emit_prologue(fixture.rom, &pc) ||
        !emit_send(fixture.rom, &pc, tur, sizeof(tur)) ||
        !emit_read_status(fixture.rom, &pc, STORE_STATUS) ||
        !emit_send(fixture.rom, &pc, toc4, sizeof(toc4)) ||
        !emit_read_data(fixture.rom, &pc, 4U, STORE_TOC) ||
        !emit_send(fixture.rom, &pc, toc12, sizeof(toc12)) ||
        !emit_read_data(fixture.rom, &pc, 12U, STORE_TOC + 0x10U) ||
        !emit_send(fixture.rom, &pc, header, sizeof(header)) ||
        !emit_read_data(fixture.rom, &pc, 8U, STORE_HEADER) ||
        !emit_send(fixture.rom, &pc, sense, sizeof(sense)) ||
        !emit_read_data(fixture.rom, &pc, 18U, STORE_SENSE) ||
        !emit_send(fixture.rom, &pc, prevent, sizeof(prevent)) ||
        !emit_read_status(fixture.rom, &pc, STORE_STATUS + 1U) ||
        !emit_finish(fixture.rom, &pc) || !run_program(fixture.machine)) {
        fixture_free(&fixture);
        report_test("CD-in POST burst replays exactly", false, "program");
        return;
    }
    passed = !fixture.machine->stopped &&
             stored_byte(&fixture, STORE_STATUS) == 0x00U &&
             stored_byte(&fixture, STORE_TOC + 0U) == 0x00U &&
             stored_byte(&fixture, STORE_TOC + 1U) == 18U &&
             stored_byte(&fixture, STORE_TOC + 2U) == 1U &&
             stored_byte(&fixture, STORE_TOC + 3U) == 1U &&
             stored_byte(&fixture, STORE_TOC + 0x10U + 0U) == 0x00U &&
             stored_byte(&fixture, STORE_TOC + 0x10U + 1U) == 0x12U &&
             stored_byte(&fixture, STORE_TOC + 0x10U + 2U) == 0x01U &&
             stored_byte(&fixture, STORE_TOC + 0x10U + 3U) == 0x01U &&
             stored_byte(&fixture, STORE_TOC + 0x10U + 5U) == 0x14U &&
             stored_byte(&fixture, STORE_TOC + 0x10U + 6U) == 0x01U &&
             stored_byte(&fixture, STORE_HEADER + 0U) == 1U &&
             stored_byte(&fixture, STORE_HEADER + 7U) == 0U &&
             stored_byte(&fixture, STORE_SENSE + 0U) == 0x70U &&
             stored_byte(&fixture, STORE_SENSE + 7U) == 0x0aU &&
             stored_byte(&fixture, STORE_SENSE + 12U) == 0x00U &&
             stored_byte(&fixture, STORE_STATUS + 1U) == 0x02U;
    report_test("CD-in POST burst replays exactly", passed,
                "lengths, status or sense differ");
    fixture_free(&fixture);
}

static void test_prevent_allow(void)
{
    struct fixture fixture = {.fd = -1};
    const uint8_t cdb[6] = {0x1eU, 0U, 0U, 0U, 0U, 0U};
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("PREVENT/ALLOW returns 0x05/0x27", false, "fixture");
        return;
    }
    passed = run_command(&fixture, cdb, sizeof(cdb), 0U, true) &&
             stored_byte(&fixture, STORE_STATUS) == 0x02U &&
             stored_byte(&fixture, STORE_SENSE + 2U) == 0x05U &&
             stored_byte(&fixture, STORE_SENSE + 12U) == 0x27U;
    report_test("PREVENT/ALLOW returns 0x05/0x27", passed, "status or sense");
    fixture_free(&fixture);
}

static void test_no_disc(void)
{
    struct fixture fixture = {.fd = -1};
    const uint8_t cdb[6] = {0x00U, 0U, 0U, 0U, 0U, 0U};
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("no disc reports 0x02/0x0B", false, "fixture");
        return;
    }
    (void)pcfx_machine_load_disc(fixture.machine, NULL);
    passed = run_command(&fixture, cdb, sizeof(cdb), 0U, true) &&
             stored_byte(&fixture, STORE_STATUS) == 0x02U &&
             stored_byte(&fixture, STORE_SENSE + 2U) == 0x02U &&
             stored_byte(&fixture, STORE_SENSE + 12U) == 0x0bU;
    report_test("no disc reports 0x02/0x0B", passed, "status or sense");
    fixture_free(&fixture);
}

static void test_invalid_lba(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[6];
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("READ past the leadout reports 0x05/0x25", false,
                    "fixture");
        return;
    }
    cdb_read6(cdb, 3U, 1U);
    passed = run_command(&fixture, cdb, sizeof(cdb), 0U, true) &&
             stored_byte(&fixture, STORE_STATUS) == 0x02U &&
             stored_byte(&fixture, STORE_SENSE + 2U) == 0x05U &&
             stored_byte(&fixture, STORE_SENSE + 12U) == 0x25U;
    report_test("READ past the leadout reports 0x05/0x25", passed,
                "status or sense");
    fixture_free(&fixture);
}

static void test_invalid_parameters(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[10];
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("invalid READ HEADER, READ TOC and MODE SENSE report "
                    "0x05/0x22", false, "fixture");
        return;
    }
    cdb_read_header(cdb, 3U, false, 8U);
    passed = run_command(&fixture, cdb, sizeof(cdb), 0U, true) &&
             stored_byte(&fixture, STORE_STATUS) == 0x02U &&
             stored_byte(&fixture, STORE_SENSE + 2U) == 0x05U &&
             stored_byte(&fixture, STORE_SENSE + 12U) == 0x22U;
    if (passed) {
        uint8_t toc[10];
        cdb_read_toc(toc, false, 2U, 4U); /* starting track past the last */
        passed = run_command(&fixture, toc, sizeof(toc), 0U, true) &&
                 stored_byte(&fixture, STORE_SENSE + 2U) == 0x05U &&
                 stored_byte(&fixture, STORE_SENSE + 12U) == 0x22U;
    }
    if (passed) {
        uint8_t mode[6];
        cdb_mode_sense(mode, 0x05U, 8U); /* unsupported page */
        passed = run_command(&fixture, mode, sizeof(mode), 0U, true) &&
                 stored_byte(&fixture, STORE_SENSE + 2U) == 0x05U &&
                 stored_byte(&fixture, STORE_SENSE + 12U) == 0x22U;
    }
    report_test("invalid READ HEADER, READ TOC and MODE SENSE report "
                "0x05/0x22", passed, "status or sense");
    fixture_free(&fixture);
}

static void test_unknown_opcode(void)
{
    struct fixture fixture = {.fd = -1};
    const uint8_t cdb[6] = {0x1fU, 0U, 0U, 0U, 0U, 0U};
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("an unknown opcode reports 0x05/0x20", false, "fixture");
        return;
    }
    passed = run_command(&fixture, cdb, sizeof(cdb), 0U, true) &&
             stored_byte(&fixture, STORE_STATUS) == 0x02U &&
             stored_byte(&fixture, STORE_SENSE + 2U) == 0x05U &&
             stored_byte(&fixture, STORE_SENSE + 12U) == 0x20U;
    report_test("an unknown opcode reports 0x05/0x20", passed, "status or sense");
    fixture_free(&fixture);
}

static void test_truncated_cdb(void)
{
    struct fixture fixture = {.fd = -1};
    const uint8_t partial[5] = {0x08U, 0U, 0U, 0U, 1U};
    uint32_t pc = PROGRAM_PC;
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("a truncated CDB does not dispatch", false, "fixture");
        return;
    }
    if (!emit_prologue(fixture.rom, &pc) ||
        !emit_send(fixture.rom, &pc, partial, sizeof(partial)) ||
        !emit_finish(fixture.rom, &pc) || !run_program(fixture.machine)) {
        fixture_free(&fixture);
        report_test("a truncated CDB does not dispatch", false, "program");
        return;
    }
    passed = !fixture.machine->stopped &&
             fixture.machine->drive.phase == PCFX_DRIVE_COMMAND &&
             fixture.machine->drive.command_length == 5U;
    report_test("a truncated CDB does not dispatch", passed, "phase or length");
    fixture_free(&fixture);
}

static void test_read6_zero_count(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[6];
    bool passed;

    if (!fixture_init(&fixture, 300U)) {
        fixture_free(&fixture);
        report_test("READ(6) sc==0 asks for 256 sectors", false, "fixture");
        return;
    }
    cdb_read6(cdb, 0U, 0U);
    passed = run_command(&fixture, cdb, sizeof(cdb), 0U, false) &&
             !fixture.machine->stopped &&
             fixture.machine->drive.remaining_sectors == 255U &&
             fixture.machine->drive.sectors_served == 1U &&
             fixture.machine->drive.read_active;
    report_test("READ(6) sc==0 asks for 256 sectors", passed,
                "remaining or served");
    fixture_free(&fixture);
}

static void test_read10_zero_at_leadout(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[10];
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("READ(10) sc==0 at the leadout reports 0x03/0x16", false,
                    "fixture");
        return;
    }
    cdb_read10(cdb, 3U, 0U);
    passed = run_command(&fixture, cdb, sizeof(cdb), 0U, true) &&
             stored_byte(&fixture, STORE_STATUS) == 0x02U &&
             stored_byte(&fixture, STORE_SENSE + 2U) == 0x03U &&
             stored_byte(&fixture, STORE_SENSE + 12U) == 0x16U;
    report_test("READ(10) sc==0 at the leadout reports 0x03/0x16", passed,
                "status or sense");
    fixture_free(&fixture);
}

static void test_read10_past_leadout(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[10];
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("READ(10) past the leadout reports 0x05/0x25", false,
                    "fixture");
        return;
    }
    cdb_read10(cdb, 4U, 1U);
    passed = run_command(&fixture, cdb, sizeof(cdb), 0U, true) &&
             stored_byte(&fixture, STORE_STATUS) == 0x02U &&
             stored_byte(&fixture, STORE_SENSE + 2U) == 0x05U &&
             stored_byte(&fixture, STORE_SENSE + 12U) == 0x25U;
    report_test("READ(10) past the leadout reports 0x05/0x25", passed,
                "status or sense");
    fixture_free(&fixture);
}

/* A cue whose INDEX 01 is 00:02:00 has 150 physical sectors before the logical
 * medium. The track starts at absolute LBA 0 with three user sectors, so the
 * absolute leadout is 3 and TOC, SEEK and READ HEADER all agree on the three
 * logical sectors. */
static void test_pregap_leadout(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t toc[10];
    uint8_t header[10];
    uint8_t seek[6];
    uint8_t read[10];
    const uint8_t sense[6] = {0x03U, 0U, 0U, 0U, 18U, 0U};
    uint32_t pc = PROGRAM_PC;
    bool passed;
    unsigned index;

    if (!fixture_init(&fixture, 153U)) {
        fixture_free(&fixture);
        report_test("a pregap cue reports and enforces the logical leadout",
                    false, "fixture");
        return;
    }
    fixture.view.index01_file_sector = 150U;
    fixture.view.track_start_lba = 0U;
    fixture.view.track_user_sectors = 3U;
    if (!pcfx_machine_load_disc(fixture.machine, &fixture.view)) {
        fixture_free(&fixture);
        report_test("a pregap cue reports and enforces the logical leadout",
                    false, "load");
        return;
    }
    cdb_read_toc(toc, false, 1U, 20U);
    cdb_read_header(header, 3U, false, 8U);
    cdb_seek6(seek, 3U);
    cdb_read10(read, 2U, 1U);
    if (!emit_prologue(fixture.rom, &pc) ||
        !emit_send(fixture.rom, &pc, toc, sizeof(toc)) ||
        !emit_read_data(fixture.rom, &pc, 20U, STORE_TOC) ||
        !emit_read_status(fixture.rom, &pc, STORE_STATUS) ||
        !emit_send(fixture.rom, &pc, header, sizeof(header)) ||
        !emit_read_status(fixture.rom, &pc, STORE_STATUS + 1U) ||
        !emit_send(fixture.rom, &pc, sense, sizeof(sense)) ||
        !emit_read_data(fixture.rom, &pc, 18U, STORE_SENSE) ||
        !emit_send(fixture.rom, &pc, seek, sizeof(seek)) ||
        !emit_read_status(fixture.rom, &pc, STORE_STATUS + 2U) ||
        !emit_send(fixture.rom, &pc, sense, sizeof(sense)) ||
        !emit_read_data(fixture.rom, &pc, 18U, STORE_SENSE + 0x20U) ||
        !emit_send(fixture.rom, &pc, read, sizeof(read)) ||
        !emit_read_data(fixture.rom, &pc, PCFX_DISC_USER_SIZE, STORE_IMAGE) ||
        !emit_read_status(fixture.rom, &pc, STORE_STATUS + 3U) ||
        !emit_finish(fixture.rom, &pc) || !run_program(fixture.machine)) {
        fixture_free(&fixture);
        report_test("a pregap cue reports and enforces the logical leadout",
                    false, "program");
        return;
    }
    passed = !fixture.machine->stopped &&
             stored_byte(&fixture, STORE_TOC + 1U) == 18U &&
             stored_byte(&fixture, STORE_TOC + 18U) == 0U &&
             stored_byte(&fixture, STORE_TOC + 19U) == 3U &&
             stored_byte(&fixture, STORE_STATUS) == 0x00U &&
             stored_byte(&fixture, STORE_STATUS + 1U) == 0x02U &&
             stored_byte(&fixture, STORE_SENSE + 2U) == 0x05U &&
             stored_byte(&fixture, STORE_SENSE + 12U) == 0x22U &&
             stored_byte(&fixture, STORE_STATUS + 2U) == 0x02U &&
             stored_byte(&fixture, STORE_SENSE + 0x20U + 2U) == 0x05U &&
             stored_byte(&fixture, STORE_SENSE + 0x20U + 12U) == 0x25U &&
             stored_byte(&fixture, STORE_STATUS + 3U) == 0x00U;
    for (index = 0U; passed && index < PCFX_DISC_USER_SIZE; ++index) {
        passed = fixture.machine->ram[STORE_IMAGE + index] ==
                 expected_user(&fixture, 152U, index);
    }
    report_test("a pregap cue reports and enforces the logical leadout", passed,
                "leadout, refusal or the last sector differs");
    fixture_free(&fixture);
}

/* A nonzero-start cue: the drive reads file sector 150 at absolute LBA 50 and
 * refuses LBA 49, so the boundary read and the SCSI path agree. */
static void test_nonzero_start_read(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[10];
    uint8_t boundary[PCFX_DISC_USER_SIZE];
    enum pcfx_disc_refusal reason = PCFX_DISC_REFUSED_NULL;
    bool passed;
    unsigned index;

    if (!fixture_init(&fixture, 203U)) {
        fixture_free(&fixture);
        report_test("a nonzero-start cue serves LBA 50 and refuses LBA 49",
                    false, "fixture");
        return;
    }
    fixture.view.index01_file_sector = 150U;
    fixture.view.track_start_lba = 50U;
    fixture.view.track_user_sectors = 3U;
    if (!pcfx_machine_load_disc(fixture.machine, &fixture.view)) {
        fixture_free(&fixture);
        report_test("a nonzero-start cue serves LBA 50 and refuses LBA 49",
                    false, "load");
        return;
    }
    passed = pcfx_disc_read_logical_sector_checked(&fixture.machine->disc, 50U,
                                                    boundary, &reason) &&
             reason == PCFX_DISC_OK;
    cdb_read10(cdb, 50U, 1U);
    passed = passed && run_command(&fixture, cdb, sizeof(cdb),
                                   PCFX_DISC_USER_SIZE, false) &&
             stored_byte(&fixture, STORE_STATUS) == 0U;
    for (index = 0U; passed && index < PCFX_DISC_USER_SIZE; ++index) {
        passed = fixture.machine->ram[STORE_IMAGE + index] ==
                     expected_user(&fixture, 150U, index) &&
                 boundary[index] == expected_user(&fixture, 150U, index);
    }
    if (passed) {
        cdb_read10(cdb, 49U, 1U);
        passed = fixture_reload(&fixture) &&
                 run_command(&fixture, cdb, sizeof(cdb), 0U, true) &&
                 stored_byte(&fixture, STORE_STATUS) == 0x02U &&
                 stored_byte(&fixture, STORE_SENSE + 2U) == 0x05U &&
                 stored_byte(&fixture, STORE_SENSE + 12U) == 0x25U;
    }
    report_test("a nonzero-start cue serves LBA 50 and refuses LBA 49", passed,
                "the boundary and SCSI read disagree or LBA 49 was served");
    fixture_free(&fixture);
}

/* The drive's TOC, leadout, READ HEADER and SEEK use the same absolute
 * coordinate system as the boundary read: track 1 at LBA 50, leadout 53, and a
 * below-start or at-leadout address refused. */
static void test_nonzero_start_toc(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[10];
    uint8_t seek[6];
    bool passed;

    if (!fixture_init(&fixture, 203U)) {
        fixture_free(&fixture);
        report_test("a nonzero-start cue reports its absolute TOC and refuses "
                    "below it", false, "fixture");
        return;
    }
    fixture.view.index01_file_sector = 150U;
    fixture.view.track_start_lba = 50U;
    fixture.view.track_user_sectors = 3U;
    if (!pcfx_machine_load_disc(fixture.machine, &fixture.view)) {
        fixture_free(&fixture);
        report_test("a nonzero-start cue reports its absolute TOC and refuses "
                    "below it", false, "load");
        return;
    }
    cdb_read_toc(cdb, false, 1U, 20U);
    passed = run_command(&fixture, cdb, sizeof(cdb), 20U, false) &&
             stored_byte(&fixture, STORE_IMAGE + 1U) == 18U &&
             stored_byte(&fixture, STORE_IMAGE + 2U) == 1U &&
             stored_byte(&fixture, STORE_IMAGE + 3U) == 1U &&
             stored_byte(&fixture, STORE_IMAGE + 6U) == 1U &&
             stored_byte(&fixture, STORE_IMAGE + 11U) == 50U &&
             stored_byte(&fixture, STORE_IMAGE + 14U) == 0xaaU &&
             stored_byte(&fixture, STORE_IMAGE + 19U) == 53U;
    if (passed) {
        cdb_read_header(cdb, 50U, false, 8U);
        passed = fixture_reload(&fixture) &&
                 run_command(&fixture, cdb, sizeof(cdb), 8U, false) &&
                 stored_byte(&fixture, STORE_IMAGE + 0U) == 1U &&
                 stored_byte(&fixture, STORE_IMAGE + 7U) == 50U &&
                 stored_byte(&fixture, STORE_STATUS) == 0U;
    }
    if (passed) {
        cdb_read_header(cdb, 49U, false, 8U);
        passed = fixture_reload(&fixture) &&
                 run_command(&fixture, cdb, sizeof(cdb), 0U, true) &&
                 stored_byte(&fixture, STORE_STATUS) == 0x02U &&
                 stored_byte(&fixture, STORE_SENSE + 2U) == 0x05U &&
                 stored_byte(&fixture, STORE_SENSE + 12U) == 0x22U;
    }
    if (passed) {
        cdb_seek6(seek, 49U);
        passed = fixture_reload(&fixture) &&
                 run_command(&fixture, seek, sizeof(seek), 0U, true) &&
                 stored_byte(&fixture, STORE_STATUS) == 0x02U &&
                 stored_byte(&fixture, STORE_SENSE + 2U) == 0x05U &&
                 stored_byte(&fixture, STORE_SENSE + 12U) == 0x25U;
    }
    if (passed) {
        cdb_read10(cdb, 53U, 1U);
        passed = fixture_reload(&fixture) &&
                 run_command(&fixture, cdb, sizeof(cdb), 0U, true) &&
                 stored_byte(&fixture, STORE_STATUS) == 0x02U &&
                 stored_byte(&fixture, STORE_SENSE + 2U) == 0x05U &&
                 stored_byte(&fixture, STORE_SENSE + 12U) == 0x25U;
    }
    report_test("a nonzero-start cue reports its absolute TOC and refuses "
                "below it", passed,
                "the TOC, header, seek or read did not use absolute LBAs");
    fixture_free(&fixture);
}

/* A corrupted sector's sync pattern is a medium error (0x03/0x16), distinct
 * from the past-leadout refusal (0x05/0x25). The two commands must not collapse
 * into the same status. */
static void test_read_sync_failure(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[10];
    const uint8_t bad = 0x00U; /* byte 1 of a valid sync is 0xff */
    off_t offset = (off_t)IMAGE_SECTOR_BYTES + 1; /* sector 1, sync byte 1 */
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("a sync failure reports 0x03/0x16 and a past-leadout read "
                    "reports 0x05/0x25", false, "fixture");
        return;
    }
    if (pwrite(fixture.fd, &bad, 1U, offset) != 1) {
        fixture_free(&fixture);
        report_test("a sync failure reports 0x03/0x16 and a past-leadout read "
                    "reports 0x05/0x25", false, "corrupt");
        return;
    }
    cdb_read10(cdb, 1U, 1U);
    passed = run_command(&fixture, cdb, sizeof(cdb), 0U, true) &&
             stored_byte(&fixture, STORE_STATUS) == 0x02U &&
             stored_byte(&fixture, STORE_SENSE + 2U) == 0x03U &&
             stored_byte(&fixture, STORE_SENSE + 12U) == 0x16U;
    if (passed) {
        cdb_read10(cdb, 3U, 1U);
        passed = fixture_reload(&fixture) &&
                 run_command(&fixture, cdb, sizeof(cdb), 0U, true) &&
                 stored_byte(&fixture, STORE_STATUS) == 0x02U &&
                 stored_byte(&fixture, STORE_SENSE + 2U) == 0x05U &&
                 stored_byte(&fixture, STORE_SENSE + 12U) == 0x25U;
    }
    report_test("a sync failure reports 0x03/0x16 and a past-leadout read "
                "reports 0x05/0x25", passed,
                "the sync and past-leadout sense were not distinct");
    fixture_free(&fixture);
}

static void test_inquiry(void)
{
    struct fixture fixture = {.fd = -1};
    const uint8_t cdb[6] = {0x12U, 0U, 0U, 0U, 0x24U, 0U};
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("INQUIRY serves its full 36 bytes", false, "fixture");
        return;
    }
    passed = run_command(&fixture, cdb, sizeof(cdb), 0x24U, false) &&
             stored_byte(&fixture, STORE_IMAGE + 0U) == 0x05U &&
             stored_byte(&fixture, STORE_IMAGE + 1U) == 0x80U &&
             stored_byte(&fixture, STORE_IMAGE + 2U) == 0x02U &&
             stored_byte(&fixture, STORE_IMAGE + 4U) == 0x1fU &&
             stored_byte(&fixture, STORE_IMAGE + 8U) == 'N' &&
             stored_byte(&fixture, STORE_IMAGE + 16U) == 'C' &&
             stored_byte(&fixture, STORE_IMAGE + 32U) == '1' &&
             stored_byte(&fixture, STORE_STATUS) == 0U;
    report_test("INQUIRY serves its full 36 bytes", passed, "bytes or status");
    fixture_free(&fixture);
}

static void test_read_toc_full(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[10];
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("READ TOC serves its full 20 bytes", false, "fixture");
        return;
    }
    cdb_read_toc(cdb, false, 0U, 20U);
    passed = run_command(&fixture, cdb, sizeof(cdb), 20U, false) &&
             stored_byte(&fixture, STORE_IMAGE + 0U) == 0x00U &&
             stored_byte(&fixture, STORE_IMAGE + 1U) == 18U &&
             stored_byte(&fixture, STORE_IMAGE + 2U) == 1U &&
             stored_byte(&fixture, STORE_IMAGE + 3U) == 1U &&
             stored_byte(&fixture, STORE_IMAGE + 4U) == 0x00U &&
             stored_byte(&fixture, STORE_IMAGE + 5U) == 0x14U &&
             stored_byte(&fixture, STORE_IMAGE + 6U) == 1U &&
             stored_byte(&fixture, STORE_IMAGE + 7U) == 0U &&
             stored_byte(&fixture, STORE_IMAGE + 12U) == 0x00U &&
             stored_byte(&fixture, STORE_IMAGE + 13U) == 0x14U &&
             stored_byte(&fixture, STORE_IMAGE + 14U) == 0xaaU &&
             stored_byte(&fixture, STORE_IMAGE + 16U) == 0U &&
             stored_byte(&fixture, STORE_IMAGE + 17U) == 0U &&
             stored_byte(&fixture, STORE_IMAGE + 18U) == 0U &&
             stored_byte(&fixture, STORE_IMAGE + 19U) == 3U;
    report_test("READ TOC serves its full 20 bytes", passed, "bytes");
    fixture_free(&fixture);
}

static void test_mode_sense_full(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[6];
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("MODE SENSE serves the full page set", false, "fixture");
        return;
    }
    cdb_mode_sense(cdb, 0x3fU, 44U);
    passed = run_command(&fixture, cdb, sizeof(cdb), 44U, false) &&
             stored_byte(&fixture, STORE_IMAGE + 0U) == 43U &&
             stored_byte(&fixture, STORE_IMAGE + 3U) == 0x08U &&
             stored_byte(&fixture, STORE_IMAGE + 4U) == 0x00U &&
             stored_byte(&fixture, STORE_IMAGE + 7U) == 0x6eU &&
             stored_byte(&fixture, STORE_IMAGE + 10U) == 0x08U &&
             stored_byte(&fixture, STORE_IMAGE + 12U) == 0x28U &&
             stored_byte(&fixture, STORE_IMAGE + 13U) == 4U &&
             stored_byte(&fixture, STORE_IMAGE + 18U) == 0x29U &&
             stored_byte(&fixture, STORE_IMAGE + 21U) == 0x2aU &&
             stored_byte(&fixture, STORE_IMAGE + 24U) == 0x11U &&
             stored_byte(&fixture, STORE_IMAGE + 25U) == 0x2bU &&
             stored_byte(&fixture, STORE_IMAGE + 28U) == 0x0eU &&
             stored_byte(&fixture, STORE_IMAGE + 29U) == 14U &&
             stored_byte(&fixture, STORE_IMAGE + 30U) == 0x04U;
    report_test("MODE SENSE serves the full page set", passed, "bytes");
    fixture_free(&fixture);
}

static void test_read10_positive(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[10];
    bool passed = false;
    unsigned index;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("READ(10) serves a sector", false, "fixture");
        return;
    }
    cdb_read10(cdb, 1U, 1U);
    if (!run_command(&fixture, cdb, sizeof(cdb), PCFX_DISC_USER_SIZE, false)) {
        fixture_free(&fixture);
        report_test("READ(10) serves a sector", false, "program");
        return;
    }
    passed = !fixture.machine->stopped &&
             fixture.machine->drive.sectors_served == 1U;
    for (index = 0U; passed && index < PCFX_DISC_USER_SIZE; ++index) {
        passed = fixture.machine->ram[STORE_IMAGE + index] ==
                 expected_user(&fixture, 1U, index);
    }
    report_test("READ(10) serves a sector", passed, "bytes or served");
    fixture_free(&fixture);
}

static void test_seek_and_start_stop(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t seek6[6];
    uint8_t seek10[10];
    const uint8_t start_stop[6] = {0x1bU, 0U, 0U, 0U, 1U, 0U};
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("SEEK and START/STOP return GOOD", false, "fixture");
        return;
    }
    cdb_seek6(seek6, 1U);
    memset(seek10, 0, sizeof(seek10));
    seek10[0] = 0x2bU;
    seek10[5] = 1U;
    passed = run_command(&fixture, seek6, sizeof(seek6), 0U, false) &&
             stored_byte(&fixture, STORE_STATUS) == 0U &&
             run_command(&fixture, seek10, sizeof(seek10), 0U, false) &&
             stored_byte(&fixture, STORE_STATUS) == 0U &&
             run_command(&fixture, start_stop, sizeof(start_stop), 0U, false) &&
             stored_byte(&fixture, STORE_STATUS) == 0U;
    report_test("SEEK and START/STOP return GOOD", passed, "status");
    fixture_free(&fixture);
}

static void test_interrupt_acknowledgement(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[6];
    uint32_t pc = PROGRAM_PC;
    uint16_t first;
    uint16_t second;
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("the drive interrupt clears at 0x07 only", false,
                    "fixture");
        return;
    }
    fixture.machine->drive.interrupt = true;
    cdb_read6(cdb, 0U, 1U);
    if (!emit_prologue(fixture.rom, &pc) ||
        !emit_read_king_status(fixture.rom, &pc, STORE_KING) ||
        !emit_read_king_status(fixture.rom, &pc, STORE_KING + 2U) ||
        !emit_ack_drive(fixture.rom, &pc) ||
        !emit_read_king_status(fixture.rom, &pc, STORE_KING + 4U) ||
        !emit_finish(fixture.rom, &pc) || !run_program(fixture.machine)) {
        fixture_free(&fixture);
        report_test("the drive interrupt clears at 0x07 only", false,
                    "program");
        return;
    }
    first = (uint16_t)(fixture.machine->ram[STORE_KING] |
                       ((uint16_t)fixture.machine->ram[STORE_KING + 1U] << 8));
    second =
        (uint16_t)(fixture.machine->ram[STORE_KING + 2U] |
                   ((uint16_t)fixture.machine->ram[STORE_KING + 3U] << 8));
    {
        uint16_t third =
            (uint16_t)(fixture.machine->ram[STORE_KING + 4U] |
                       ((uint16_t)fixture.machine->ram[STORE_KING + 5U] << 8));
        passed = (first & 0x4000U) != 0U && (second & 0x4000U) != 0U &&
                 (third & 0x4000U) == 0U;
    }
    report_test("the drive interrupt clears at 0x07 only", passed,
                "0x600 or 0x07");
    fixture_free(&fixture);
}

static void test_dma_interrupt_acknowledgement(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[6];
    uint32_t pc = PROGRAM_PC;
    uint16_t first;
    uint16_t second;
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("the DMA interrupt clears at 0x0B only", false, "fixture");
        return;
    }
    cdb_read6(cdb, 0U, 1U);
    if (!emit_prologue(fixture.rom, &pc) ||
        !emit_send(fixture.rom, &pc, cdb, sizeof(cdb)) ||
        !emit_dma(fixture.rom, &pc, 0U, 0U, PCFX_DISC_USER_SIZE, 3U) ||
        !emit_read_king_status(fixture.rom, &pc, STORE_KING) ||
        !emit_ack_dma(fixture.rom, &pc) ||
        !emit_read_king_status(fixture.rom, &pc, STORE_KING + 2U) ||
        !emit_finish(fixture.rom, &pc) || !run_program(fixture.machine)) {
        fixture_free(&fixture);
        report_test("the DMA interrupt clears at 0x0B only", false, "program");
        return;
    }
    first = (uint16_t)(fixture.machine->ram[STORE_KING] |
                       ((uint16_t)fixture.machine->ram[STORE_KING + 1U] << 8));
    second =
        (uint16_t)(fixture.machine->ram[STORE_KING + 2U] |
                   ((uint16_t)fixture.machine->ram[STORE_KING + 3U] << 8));
    passed = (first & 0x2000U) != 0U && (second & 0x2000U) == 0U;
    report_test("the DMA interrupt clears at 0x0B only", passed, "0x600 or 0x0B");
    fixture_free(&fixture);
}

static void test_both_pending(void)
{
    struct fixture fixture = {.fd = -1};
    uint8_t cdb[6];
    uint32_t pc = PROGRAM_PC;
    uint16_t value;
    bool passed;

    if (!fixture_init(&fixture, 3U)) {
        fixture_free(&fixture);
        report_test("both pending interrupts report only 0x2000", false,
                    "fixture");
        return;
    }
    fixture.machine->drive.interrupt = true;
    cdb_read6(cdb, 0U, 1U);
    if (!emit_prologue(fixture.rom, &pc) ||
        !emit_send(fixture.rom, &pc, cdb, sizeof(cdb)) ||
        !emit_dma(fixture.rom, &pc, 0U, 0U, PCFX_DISC_USER_SIZE, 3U) ||
        !emit_read_king_status(fixture.rom, &pc, STORE_KING) ||
        !emit_finish(fixture.rom, &pc) || !run_program(fixture.machine)) {
        fixture_free(&fixture);
        report_test("both pending interrupts report only 0x2000", false,
                    "program");
        return;
    }
    value = (uint16_t)(fixture.machine->ram[STORE_KING] |
                       ((uint16_t)fixture.machine->ram[STORE_KING + 1U] << 8));
    passed = (value & 0x6000U) == 0x2000U;
    report_test("both pending interrupts report only 0x2000", passed, "0x600");
    fixture_free(&fixture);
}

static void test_per_instance_isolation(void)
{
    struct fixture first = {.fd = -1};
    struct fixture second = {.fd = -1};
    uint8_t cdb[6];
    uint32_t pc = PROGRAM_PC;
    uint16_t before;
    bool passed;

    if (!fixture_init(&first, 3U) || !fixture_init(&second, 3U)) {
        fixture_free(&first);
        fixture_free(&second);
        report_test("a second machine reset leaves the first unchanged", false,
                    "fixture");
        return;
    }
    cdb_read6(cdb, 0U, 1U);
    if (!emit_prologue(first.rom, &pc) ||
        !emit_send(first.rom, &pc, cdb, sizeof(cdb)) ||
        !emit_dma(first.rom, &pc, 0U, 0U, PCFX_DISC_USER_SIZE, 3U) ||
        !emit_finish(first.rom, &pc) || !run_program(first.machine)) {
        fixture_free(&first);
        fixture_free(&second);
        report_test("a second machine reset leaves the first unchanged", false,
                    "program");
        return;
    }
    before = first.machine->king_memory[0][0];
    passed = pcfx_machine_reset(second.machine, second.rom, PCFX_ROM_SIZE) &&
             first.machine->king_memory[0][0] == before &&
             first.machine->king_dma_interrupt &&
             first.machine->drive.sectors_served == 1U;
    report_test("a second machine reset leaves the first unchanged", passed,
                "first machine changed");
    fixture_free(&first);
    fixture_free(&second);
}

int main(int argc, char **argv)
{
    int index;

    quiet = false;
    for (index = 1; index < argc; ++index) {
        if (strcmp(argv[index], "--quiet") == 0) {
            quiet = true;
        }
    }

    test_read6_dma();
    test_read6_page_one();
    test_read6_two_sectors();
    test_read6_dma_two_sectors();
    test_reset_clears_read();
    test_stale_interrupt();
    test_dma_start_only();
    test_dma_arm_only();
    test_unit_ready();
    test_read_header();
    test_read_header_msf();
    test_post_burst();
    test_prevent_allow();
    test_no_disc();
    test_invalid_lba();
    test_invalid_parameters();
    test_unknown_opcode();
    test_truncated_cdb();
    test_read6_zero_count();
    test_read10_zero_at_leadout();
    test_read10_past_leadout();
    test_pregap_leadout();
    test_nonzero_start_read();
    test_nonzero_start_toc();
    test_read_sync_failure();
    test_inquiry();
    test_read_toc_full();
    test_mode_sense_full();
    test_read10_positive();
    test_seek_and_start_stop();
    test_interrupt_acknowledgement();
    test_dma_interrupt_acknowledgement();
    test_both_pending();
    test_per_instance_isolation();

    if (failures != 0U) {
        fprintf(stderr, "%u test(s) failed\n", failures);
        return 1;
    }
    return 0;
}
