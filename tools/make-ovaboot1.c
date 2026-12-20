/* Deterministic generator for the authored OVABOOT1 disc.
 *
 * It writes three files into the output directory: a raw 2352 image
 * (ovaboot1.bin), its one-track MODE1/2352 cue (ovaboot1.cue), and the
 * OVABOOT1 container (ovaboot1.ovb) that carries a 1 MiB V810 loader ROM and
 * the image. The image is generated into scratch at build/test time and is
 * never committed.
 *
 * The loader runs from ROM at 0xffff8000. It talks to the drive only through
 * the KING ports: TEST UNIT READY, READ HEADER, then one READ(6) plus one
 * 0x0B DMA start per sector for LBA 0, 1 and 2. Each sector lands in its own
 * KING memory window, so the boot header and the program bytes are all still
 * inspectable after the run. The loader verifies the boot magic and the header
 * fields, then draws the same BG0 first scene the authored seam fixture proves.
 *
 * Every failure prints one stable token and exits non-zero; each output is
 * written to a temp name and renamed only after a complete close, so a partial
 * file is never claimed. */

#define _POSIX_C_SOURCE 200809L

#include "authored_seam_fixture.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LOADER_ROM_SIZE PCFX_ROM_SIZE
#define IMAGE_SECTOR_BYTES PCFX_DISC_SECTOR_SIZE
#define USER_OFFSET 16U
#define USER_SIZE PCFX_DISC_USER_SIZE
#define IMAGE_SECTORS 4U
#define PROGRAM_SECTORS 2U
#define PROGRAM_FIRST_LBA 2U
#define LOADER_PROGRAM_PC AUTHORED_SEAM_PROGRAM_PC

#define KING_SELECT UINT16_C(0x0600)
#define KING_DATA UINT16_C(0x0604)
#define KING_DATA_HIGH UINT16_C(0x0606)

#define SEL UINT16_C(0x04)
#define ACK UINT16_C(0x10)
#define SEL_ACK UINT16_C(0x14)
#define RST UINT16_C(0x80)

#define STORE_HEADER UINT16_C(0x3200)

/* First halfword of the DMA windows: clear of the BG0 BAT (base 0) and the CG
 * bitmap (base 0x8000). Three 2048-byte sectors occupy 0x1000..0x1bff. */
#define KING_DISC_BASE UINT16_C(0x1000)

#define DMA_STATUS UINT16_C(0x2000)

static const uint8_t boot_magic[16] = {
    'P', 'C', '-', 'F', 'X', ':', 'H', 'u', '_', 'C', 'D', '-', 'R', 'O', 'M',
    ' '
};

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

static bool emit_short(uint8_t *rom, uint32_t *at, uint16_t instruction)
{
    if (at == NULL || *at > UINT32_MAX - 1U) {
        return false;
    }
    if (!emit_halfword(rom, *at, instruction)) {
        return false;
    }
    *at += 2U;
    return true;
}

static bool emit_instruction(uint8_t *rom,
                             uint32_t *at,
                             uint16_t first,
                             uint16_t second)
{
    if (at == NULL || *at > UINT32_MAX - 3U) {
        return false;
    }
    if (!emit_halfword(rom, *at, first) ||
        !emit_halfword(rom, *at + 2U, second)) {
        return false;
    }
    *at += 4U;
    return true;
}

/* NEC V810 formats: opcode[15:10], reg2[9:5], reg1[4:0]. */
static uint16_t reg_opcode(uint16_t opcode, unsigned reg1, unsigned reg2)
{
    return (uint16_t)((uint16_t)(opcode << 10) |
                      (uint16_t)((reg2 & 31U) << 5) |
                      (uint16_t)(reg1 & 31U));
}

static bool emit_movea(uint8_t *rom,
                       uint32_t *at,
                       unsigned reg,
                       uint16_t value)
{
    return emit_instruction(rom, at, reg_opcode(UINT16_C(0x28), 0U, reg),
                            value);
}

static bool emit_out_h(uint8_t *rom, uint32_t *at, unsigned reg, uint16_t port)
{
    return emit_instruction(rom, at, reg_opcode(UINT16_C(0x3d), 0U, reg), port);
}

static bool emit_in_h(uint8_t *rom, uint32_t *at, unsigned reg, uint16_t port)
{
    return emit_instruction(rom, at, reg_opcode(UINT16_C(0x39), 0U, reg), port);
}

static bool emit_st_b(uint8_t *rom,
                      uint32_t *at,
                      unsigned base,
                      unsigned value)
{
    return emit_instruction(rom, at, reg_opcode(UINT16_C(0x34), base, value),
                            UINT16_C(0));
}

static bool emit_addi(uint8_t *rom,
                      uint32_t *at,
                      unsigned src,
                      unsigned dst,
                      uint16_t immediate)
{
    return emit_instruction(rom, at, reg_opcode(UINT16_C(0x29), src, dst),
                            immediate);
}

/* CMP reg1, reg2: flags from reg2 - reg1. */
static bool emit_cmp(uint8_t *rom,
                     uint32_t *at,
                     unsigned reg1,
                     unsigned reg2)
{
    return emit_instruction(rom, at, reg_opcode(UINT16_C(0x03), reg1, reg2),
                            UINT16_C(0));
}

static bool emit_andi(uint8_t *rom,
                      uint32_t *at,
                      unsigned src,
                      unsigned dst,
                      uint16_t immediate)
{
    return emit_instruction(rom, at, reg_opcode(UINT16_C(0x2d), src, dst),
                            immediate);
}

/* ORI zero-extends its 16-bit immediate, unlike MOVEA, so a value with bit 15
 * set (0x8000) loads as 0x00008000. */
static bool emit_ori(uint8_t *rom,
                     uint32_t *at,
                     unsigned src,
                     unsigned dst,
                     uint16_t immediate)
{
    return emit_instruction(rom, at, reg_opcode(UINT16_C(0x2c), src, dst),
                            immediate);
}

/* JR disp26 to target. */
static bool emit_jr(uint8_t *rom, uint32_t address, uint32_t target)
{
    uint32_t displacement = (target - address) & UINT32_C(0x03fffffe);
    uint16_t first =
        (uint16_t)(UINT16_C(0xa800) |
                   ((displacement >> 16) & UINT32_C(0x03ff)));
    uint16_t second = (uint16_t)(displacement & UINT32_C(0x0000ffff));
    return emit_halfword(rom, address, first) &&
           emit_halfword(rom, address + 2U, second);
}

/* Bcond disp9 to target: condition[12:9], a signed 9-bit even displacement. */
static bool emit_bcond(uint8_t *rom,
                       uint32_t *at,
                       unsigned condition,
                       uint32_t target)
{
    uint32_t displacement = target - *at;
    uint16_t instruction;

    if ((displacement & 1U) != 0U ||
        (displacement > UINT32_C(254) &&
         displacement < UINT32_C(0xffffff00))) {
        return false;
    }
    instruction = (uint16_t)(UINT16_C(0x8000) |
                             (uint16_t)((condition & 15U) << 9) |
                             (uint16_t)(displacement & UINT32_C(0x01fe)));
    return emit_short(rom, at, instruction);
}

/* ---- Authored loader program ----------------------------------------- */

/* Sends one command block through the drive registers, releasing ACK after
 * every byte. r7 is zero, r8 is SEL|ACK and r9 is SEL. */
static bool emit_send(uint8_t *rom, uint32_t *at, const uint8_t *cdb,
                      size_t length)
{
    size_t index;

    if (!emit_movea(rom, at, 6U, 1U) || !emit_out_h(rom, at, 6U, KING_SELECT) ||
        !emit_movea(rom, at, 10U, RST) ||
        !emit_out_h(rom, at, 10U, KING_DATA) ||
        !emit_out_h(rom, at, 7U, KING_DATA) ||
        !emit_out_h(rom, at, 9U, KING_DATA)) {
        return false;
    }
    for (index = 0U; index < length; ++index) {
        if (!emit_movea(rom, at, 6U, 0U) ||
            !emit_out_h(rom, at, 6U, KING_SELECT) ||
            !emit_movea(rom, at, 10U, cdb[index]) ||
            !emit_out_h(rom, at, 10U, KING_DATA) ||
            !emit_movea(rom, at, 6U, 1U) ||
            !emit_out_h(rom, at, 6U, KING_SELECT) ||
            !emit_out_h(rom, at, 8U, KING_DATA) ||
            !emit_out_h(rom, at, 9U, KING_DATA)) {
            return false;
        }
    }
    return true;
}

/* Reads count DATA_IN bytes through the receive path into RAM at store. */
static bool emit_read_data(uint8_t *rom,
                           uint32_t *at,
                           size_t count,
                           uint16_t store)
{
    uint32_t loop;

    if (!emit_movea(rom, at, 6U, 2U) || !emit_out_h(rom, at, 6U, KING_SELECT) ||
        !emit_movea(rom, at, 10U, 2U) ||
        !emit_out_h(rom, at, 10U, KING_DATA) ||
        !emit_movea(rom, at, 6U, 7U) || !emit_out_h(rom, at, 6U, KING_SELECT) ||
        !emit_out_h(rom, at, 10U, KING_DATA) ||
        !emit_movea(rom, at, 1U, store) ||
        !emit_movea(rom, at, 2U, (uint16_t)count)) {
        return false;
    }
    loop = *at;
    if (!emit_movea(rom, at, 6U, 5U) || !emit_out_h(rom, at, 6U, KING_SELECT) ||
        !emit_in_h(rom, at, 10U, KING_DATA_HIGH) ||
        !emit_st_b(rom, at, 1U, 10U) || !emit_addi(rom, at, 1U, 1U, 1U) ||
        !emit_addi(rom, at, 2U, 2U, UINT16_C(0xffff)) ||
        !emit_bcond(rom, at, 10U, loop)) {
        return false;
    }
    return true;
}

/* Reads the drive status byte into reg. */
static bool emit_read_status(uint8_t *rom, uint32_t *at, unsigned reg)
{
    return emit_movea(rom, at, 6U, 0U) && emit_out_h(rom, at, 6U, KING_SELECT) &&
           emit_in_h(rom, at, reg, KING_DATA);
}

/* Programs the KING DMA page, address and size, then an accepted 0x0B start. */
static bool emit_dma(uint8_t *rom,
                     uint32_t *at,
                     uint16_t page,
                     uint16_t address,
                     uint16_t size,
                     uint16_t start)
{
    return emit_movea(rom, at, 6U, 0x0fU) &&
           emit_out_h(rom, at, 6U, KING_SELECT) &&
           emit_movea(rom, at, 10U, page) &&
           emit_out_h(rom, at, 10U, KING_DATA) &&
           emit_movea(rom, at, 6U, 0x09U) &&
           emit_out_h(rom, at, 6U, KING_SELECT) &&
           emit_movea(rom, at, 10U, address) &&
           emit_out_h(rom, at, 10U, KING_DATA) &&
           emit_movea(rom, at, 6U, 0x0aU) &&
           emit_out_h(rom, at, 6U, KING_SELECT) &&
           emit_movea(rom, at, 10U, size) &&
           emit_out_h(rom, at, 10U, KING_DATA) &&
           emit_movea(rom, at, 6U, 0x0bU) &&
           emit_out_h(rom, at, 6U, KING_SELECT) &&
           emit_movea(rom, at, 10U, start) &&
           emit_out_h(rom, at, 10U, KING_DATA);
}

/* Spins until the KING status halfword reports the DMA interrupt. ANDI sets Z
 * when the masked bit is clear, so BE loops until it is set. */
static bool emit_wait_dma(uint8_t *rom, uint32_t *at)
{
    uint32_t loop = *at;

    return emit_in_h(rom, at, 10U, KING_SELECT) &&
           emit_andi(rom, at, 10U, 10U, DMA_STATUS) &&
           emit_bcond(rom, at, 2U, loop);
}

/* Reads register 0x0B's low half, the DMA interrupt acknowledge. */
static bool emit_ack_dma(uint8_t *rom, uint32_t *at)
{
    return emit_movea(rom, at, 6U, 0x0bU) &&
           emit_out_h(rom, at, 6U, KING_SELECT) &&
           emit_in_h(rom, at, 10U, KING_DATA);
}

/* Reads the KING memory halfword at index into reg. */
static bool emit_king_read(uint8_t *rom,
                           uint32_t *at,
                           uint16_t index,
                           unsigned reg)
{
    return emit_movea(rom, at, 6U, 0x0cU) &&
           emit_out_h(rom, at, 6U, KING_SELECT) &&
           emit_movea(rom, at, 10U, index) &&
           emit_out_h(rom, at, 10U, KING_DATA) &&
           emit_movea(rom, at, 10U, 0U) &&
           emit_out_h(rom, at, 10U, KING_DATA_HIGH) &&
           emit_movea(rom, at, 6U, 0x0eU) &&
           emit_out_h(rom, at, 6U, KING_SELECT) &&
           emit_in_h(rom, at, reg, KING_DATA);
}

/* Fails closed (a self-loop) unless reg equals expected. */
static bool emit_require_equal(uint8_t *rom,
                               uint32_t *at,
                               unsigned reg,
                               uint16_t expected)
{
    uint32_t branch;

    /* MOVEA sign-extends its immediate, so build the expected halfword with a
     * zero-extending ORI to keep 0x8000 as 0x00008000. */
    if (!emit_movea(rom, at, 11U, 0U) ||
        !emit_ori(rom, at, 11U, 11U, expected) ||
        !emit_cmp(rom, at, 11U, reg)) {
        return false;
    }
    /* BE over the four-byte fail loop when the values are equal. */
    branch = *at;
    if (!emit_bcond(rom, at, 2U, branch + 6U) ||
        !emit_jr(rom, *at, *at)) {
        return false;
    }
    *at += 4U;
    return true;
}

static bool emit_require_king(uint8_t *rom,
                              uint32_t *at,
                              uint16_t index,
                              uint16_t expected)
{
    return emit_king_read(rom, at, index, 10U) &&
           emit_require_equal(rom, at, 10U, expected);
}

/* TEST UNIT READY must report GOOD; otherwise the loader never draws. */
static bool emit_require_good(uint8_t *rom, uint32_t *at)
{
    uint32_t branch;

    if (!emit_read_status(rom, at, 10U) ||
        !emit_andi(rom, at, 10U, 10U, UINT16_C(0x00ff))) {
        return false;
    }
    branch = *at;
    if (!emit_bcond(rom, at, 2U, branch + 6U) ||
        !emit_jr(rom, *at, *at)) {
        return false;
    }
    *at += 4U;
    return true;
}

static bool build_loader(uint8_t *rom)
{
    uint32_t at = LOADER_PROGRAM_PC;
    uint8_t cdb[10];
    unsigned lba;

    if (rom == NULL) {
        return false;
    }
    memset(rom, 0, LOADER_ROM_SIZE);
    /* JR from the reset vector to the loader program. */
    if (!authored_seam_emit_instruction(rom, PCFX_RESET_PC, UINT16_C(0xabff),
                                        UINT16_C(0x8010))) {
        return false;
    }
    if (!emit_movea(rom, &at, 7U, 0U) ||
        !emit_movea(rom, &at, 8U, SEL_ACK) ||
        !emit_movea(rom, &at, 9U, SEL)) {
        return false;
    }
    /* TEST UNIT READY, then a status check that fails closed. */
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x00U;
    if (!emit_send(rom, &at, cdb, 6U) || !emit_require_good(rom, &at)) {
        return false;
    }
    /* READ HEADER for LBA 0, alloc 8: the CD-in POST subset. */
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x44U;
    cdb[8] = 8U;
    if (!emit_send(rom, &at, cdb, 10U) ||
        !emit_read_data(rom, &at, 8U, STORE_HEADER) ||
        !emit_read_status(rom, &at, 10U)) {
        return false;
    }
    /* One READ(6) plus one 0x0B start per sector, each into its own window. The
     * windows sit at halfword 0x1000, clear of the BG0 BAT at 0 and the CG
     * bitmap at 0x8000, so the disc bytes never disturb the drawn scene. */
    for (lba = 0U; lba < 3U; ++lba) {
        memset(cdb, 0, 6U);
        cdb[0] = 0x08U;
        cdb[1] = (uint8_t)((lba >> 16) & 0x1fU);
        cdb[2] = (uint8_t)(lba >> 8);
        cdb[3] = (uint8_t)lba;
        cdb[4] = 1U;
        if (!emit_send(rom, &at, cdb, 6U) ||
            !emit_dma(rom, &at, 0U,
                      (uint16_t)(KING_DISC_BASE +
                                 lba * (USER_SIZE / 2U)),
                      USER_SIZE, 1U) ||
            !emit_wait_dma(rom, &at) || !emit_ack_dma(rom, &at)) {
            return false;
        }
    }
    /* Verify the boot magic and the header fields before drawing. */
    /* Sector 1 begins at halfword KING_DISC_BASE + 1024; user offsets
     * 32/36/40/44 are halfwords 16/18/20/22 inside it, each a 32-bit
     * little-endian pair. */
    if (!emit_require_king(rom, &at, KING_DISC_BASE + 0U,
                           UINT16_C(0x4350)) ||
        !emit_require_king(rom, &at, KING_DISC_BASE + 1U,
                           UINT16_C(0x462d)) ||
        !emit_require_king(rom, &at, KING_DISC_BASE + 1024U + 16U,
                           UINT16_C(0x0002)) ||
        !emit_require_king(rom, &at, KING_DISC_BASE + 1024U + 17U,
                           UINT16_C(0x0000)) ||
        !emit_require_king(rom, &at, KING_DISC_BASE + 1024U + 18U,
                           PROGRAM_SECTORS) ||
        !emit_require_king(rom, &at, KING_DISC_BASE + 1024U + 19U,
                           UINT16_C(0x0000)) ||
        !emit_require_king(rom, &at, KING_DISC_BASE + 1024U + 20U,
                           UINT16_C(0x8000)) ||
        !emit_require_king(rom, &at, KING_DISC_BASE + 1024U + 21U,
                           UINT16_C(0x0000)) ||
        !emit_require_king(rom, &at, KING_DISC_BASE + 1024U + 22U,
                           UINT16_C(0x8000)) ||
        !emit_require_king(rom, &at, KING_DISC_BASE + 1024U + 23U,
                           UINT16_C(0x0000))) {
        return false;
    }
    return authored_seam_emit_draw(rom, &at,
                                   AUTHORED_SEAM_PALETTE_EXPECTED);
}

/* ---- Raw 2352 image -------------------------------------------------- */

static uint32_t edc_compute(const uint8_t *bytes, size_t length)
{
    uint32_t edc = 0U;
    size_t index;

    for (index = 0U; index < length; ++index) {
        unsigned bit;
        edc ^= (uint32_t)bytes[index] << 24;
        for (bit = 0U; bit < 8U; ++bit) {
            edc = (edc & UINT32_C(0x80000000)) != 0U
                      ? (edc << 1) ^ UINT32_C(0x8001801b)
                      : edc << 1;
        }
    }
    return edc;
}

static void put_le32(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)(value & UINT32_C(0xff));
    out[1] = (uint8_t)((value >> 8) & UINT32_C(0xff));
    out[2] = (uint8_t)((value >> 16) & UINT32_C(0xff));
    out[3] = (uint8_t)((value >> 24) & UINT32_C(0xff));
}

static uint8_t bcd(uint32_t value)
{
    return (uint8_t)(((value / 10U) << 4) | (value % 10U));
}

static void build_sector(uint8_t *raw, unsigned lba)
{
    uint8_t user[USER_SIZE];
    uint32_t aba = lba + 150U;
    uint32_t minute = aba / (75U * 60U);
    uint32_t second = (aba - minute * 75U * 60U) / 75U;
    uint32_t frame = aba - minute * 75U * 60U - second * 75U;
    uint32_t edc;
    unsigned index;

    memset(raw, 0, IMAGE_SECTOR_BYTES);
    raw[0] = 0U;
    for (index = 1U; index < 11U; ++index) {
        raw[index] = 0xffU;
    }
    raw[11] = 0U;
    raw[12] = bcd(minute);
    raw[13] = bcd(second);
    raw[14] = bcd(frame);
    raw[15] = 0x01U; /* Mode 1 */
    for (index = 0U; index < USER_SIZE; ++index) {
        user[index] = (uint8_t)((lba * 37U + index * 7U + 3U) & 0xffU);
    }
    if (lba == 0U) {
        memcpy(user, boot_magic, sizeof(boot_magic));
    } else if (lba == 1U) {
        put_le32(user + 32U, PROGRAM_FIRST_LBA);
        put_le32(user + 36U, PROGRAM_SECTORS);
        put_le32(user + 40U, UINT32_C(0x8000));
        put_le32(user + 44U, UINT32_C(0x8000));
    }
    memcpy(raw + USER_OFFSET, user, USER_SIZE);
    edc = edc_compute(raw, 2064U);
    put_le32(raw + 2064U, edc);
    /* Bytes 2068..2075 and the 276-byte ECC stay zero; the EDC is valid. */
}

static void build_image(uint8_t *image)
{
    unsigned sector;

    for (sector = 0U; sector < IMAGE_SECTORS; ++sector) {
        build_sector(image + (size_t)sector * IMAGE_SECTOR_BYTES, sector);
    }
}

/* ---- File output ----------------------------------------------------- */

static bool write_file(const char *directory, const char *name,
                       const uint8_t *bytes, size_t length)
{
    char path[4096];
    char temp[4096];
    FILE *file;
    int printed;

    printed = snprintf(temp, sizeof(temp), "%s/%s.tmp", directory, name);
    if (printed < 0 || (size_t)printed >= sizeof(temp)) {
        return false;
    }
    printed = snprintf(path, sizeof(path), "%s/%s", directory, name);
    if (printed < 0 || (size_t)printed >= sizeof(path)) {
        return false;
    }
    file = fopen(temp, "wb");
    if (file == NULL) {
        return false;
    }
    if (fwrite(bytes, 1U, length, file) != length) {
        (void)fclose(file);
        (void)unlink(temp);
        return false;
    }
    if (fclose(file) != 0) {
        (void)unlink(temp);
        return false;
    }
    if (rename(temp, path) != 0) {
        (void)unlink(temp);
        return false;
    }
    return true;
}

static bool write_cue(const char *directory)
{
    static const char cue[] =
        "FILE \"ovaboot1.bin\" BINARY\n"
        "  TRACK 01 MODE1/2352\n"
        "    INDEX 01 00:00:00\n";

    return write_file(directory, "ovaboot1.cue", (const uint8_t *)cue,
                      sizeof(cue) - 1U);
}

static bool write_container(const char *directory, const uint8_t *loader,
                            const uint8_t *image, size_t image_size)
{
    uint8_t *container;
    size_t total = 16U + (size_t)LOADER_ROM_SIZE + image_size;
    bool written;

    container = (uint8_t *)calloc(total, 1U);
    if (container == NULL) {
        return false;
    }
    memcpy(container, "OVABOOT1", 8U);
    put_le32(container + 8U, LOADER_ROM_SIZE);
    put_le32(container + 12U, (uint32_t)image_size);
    memcpy(container + 16U, loader, LOADER_ROM_SIZE);
    memcpy(container + 16U + LOADER_ROM_SIZE, image, image_size);
    written = write_file(directory, "ovaboot1.ovb", container, total);
    free(container);
    return written;
}

int main(int argc, char **argv)
{
    uint8_t *loader;
    uint8_t *image;
    const size_t image_size = (size_t)IMAGE_SECTORS * IMAGE_SECTOR_BYTES;
    bool ok;

    /* The fixture's own builder is referenced so this translation unit, which
     * uses only the shared draw sequence, does not warn on an unused static. */
    (void)authored_seam_fixture_build;
    if (argc != 2 || argv[1] == NULL || argv[1][0] == '\0') {
        fprintf(stderr, "usage: %s OUTPUT-DIRECTORY\n", argv[0]);
        return 2;
    }
    loader = (uint8_t *)calloc(LOADER_ROM_SIZE, 1U);
    image = (uint8_t *)calloc(image_size, 1U);
    if (loader == NULL || image == NULL) {
        free(image);
        free(loader);
        fprintf(stderr, "ovaboot1-error=allocation\n");
        return 1;
    }
    build_image(image);
    ok = build_loader(loader) &&
         write_file(argv[1], "ovaboot1.bin", image, image_size) &&
         write_cue(argv[1]) &&
         write_container(argv[1], loader, image, image_size);
    free(image);
    free(loader);
    if (!ok) {
        fprintf(stderr, "ovaboot1-error=write\n");
        return 1;
    }
    return 0;
}
