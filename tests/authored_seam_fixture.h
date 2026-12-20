#ifndef AUTHORED_SEAM_FIXTURE_H
#define AUTHORED_SEAM_FIXTURE_H

/* Authored, redistributable, generated at build time: never a committed blob.
 * A 1 MiB NEC V810 image whose reset vector at 0xfffffff0 jumps to a program at
 * 0xffff8000. The program writes one 8x8 mode-5 (16M linear) BG0 bitmap whose
 * row 0 is transparent (Y 0), enables BG0 and VDC background in the VCE picture
 * mode, writes palette entry 0, then loops. Variant 0 is the expected frame;
 * variant 1 is the wrong-palette control and differs only in entry 0.
 *
 * The same BG0 draw sequence is shared with the OVABOOT1 loader generator
 * (tools/make-ovaboot1.c), so the authored disc reaches the exact first scene
 * this fixture proves. */

#include "pcfx_machine.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define AUTHORED_SEAM_ROM_SIZE PCFX_ROM_SIZE
#define AUTHORED_SEAM_MAGIC_SIZE 8U
/* The long program lives below the reset vector's 0x100-byte window. */
#define AUTHORED_SEAM_PROGRAM_PC UINT32_C(0xffff8000)
/* VCE entry 0 in Y8/U4/V4 register order. 0x4088 converts to 0x00404040 and
 * 0xC088 to 0x00C0C0C0; the direct Y=U=V=0x80 pixels stay 0x00808080. */
#define AUTHORED_SEAM_PALETTE_EXPECTED UINT16_C(0x4088)
#define AUTHORED_SEAM_PALETTE_CONTROL UINT16_C(0xC088)

static const uint8_t authored_seam_magic[AUTHORED_SEAM_MAGIC_SIZE] = {
    UINT8_C(0x4f), UINT8_C(0x56), UINT8_C(0x41), UINT8_C(0x53),
    UINT8_C(0x45), UINT8_C(0x41), UINT8_C(0x4d), UINT8_C(0x31)
};

static bool authored_seam_emit_halfword(uint8_t *rom,
                                        uint32_t address,
                                        uint16_t value)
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

static bool authored_seam_emit_instruction(uint8_t *rom,
                                           uint32_t address,
                                           uint16_t first,
                                           uint16_t second)
{
    if (address > UINT32_MAX - 3U) {
        return false;
    }
    return authored_seam_emit_halfword(rom, address, first) &&
           authored_seam_emit_halfword(rom, address + 2U, second);
}

/* NEC V810 formats: opcode[15:10], reg2[9:5], reg1[4:0], imm16 second. */
static uint16_t authored_seam_imm_opcode(uint16_t opcode,
                                         unsigned reg1,
                                         unsigned reg2)
{
    return (uint16_t)((uint16_t)(opcode << 10) |
                      (uint16_t)((reg2 & 31U) << 5) |
                      (uint16_t)(reg1 & 31U));
}

/* MOVEA imm16, r0, reg. */
static bool authored_seam_emit_movea(uint8_t *rom,
                                     uint32_t address,
                                     unsigned reg,
                                     uint16_t immediate)
{
    return authored_seam_emit_instruction(
        rom, address,
        authored_seam_imm_opcode(UINT16_C(0x28), 0U, reg), immediate);
}

/* OUT.H reg, port[r0]. */
static bool authored_seam_emit_out_h(uint8_t *rom,
                                     uint32_t address,
                                     unsigned reg,
                                     uint32_t port)
{
    return authored_seam_emit_instruction(
        rom, address,
        authored_seam_imm_opcode(UINT16_C(0x3d), 0U, reg), (uint16_t)port);
}

/* MOVEA imm16, r0, r1 then OUT.H r1, port; advances *at by 8. */
static bool authored_seam_emit_write(uint8_t *rom,
                                     uint32_t *at,
                                     uint32_t port,
                                     uint16_t value)
{
    if (!authored_seam_emit_movea(rom, *at, 1U, value) ||
        !authored_seam_emit_out_h(rom, *at + 4U, 1U, port)) {
        return false;
    }
    *at += 8U;
    return true;
}

/* The BG0 first scene, shared by the authored seam fixture and the OVABOOT1
 * loader: a mode-5 bitmap at CG base 0x20 (KING 0x8000), the BG0 BAT and sub
 * bases, the microprogram, palette entry 0, both VCE priority registers, the
 * VCE picture mode that enables the VDC background and BG0, then a self-loop.
 * The caller has already written the reset vector and any preceding code.
 * Advances *at past the emitted instructions. */
static bool authored_seam_emit_draw(uint8_t *rom,
                                    uint32_t *at,
                                    uint16_t palette)
{
    unsigned index;

    /* KING write address 0x8000 (CG base 0x20 kilobytes), +1 halfword step. */
    if (!authored_seam_emit_write(rom, at, UINT32_C(0x0600),
                                  UINT16_C(0x000d)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0604),
                                  UINT16_C(0x8000)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0606),
                                  UINT16_C(0x0004))) {
        return false;
    }
    /* The linear bitmap: sixty-four halfwords. Row 0 (the first eight) is Y 0,
     * so it is transparent and exposes palette entry 0; every later row is
     * direct Y=U=V=0x80. */
    if (!authored_seam_emit_write(rom, at, UINT32_C(0x0600),
                                  UINT16_C(0x000e))) {
        return false;
    }
    for (index = 0U; index < 64U; ++index) {
        if (!authored_seam_emit_write(rom, at, UINT32_C(0x0604),
                                      index < 8U ? UINT16_C(0x0000)
                                                 : UINT16_C(0x8080))) {
            return false;
        }
    }
    /* BG0 BAT base 0, CG base 0x20, matching sub bases, draw priority 1,
     * microprogram control on, endless scroll, mode 5 with BAT bit 3 clear, a
     * 1x1 tile map (size nibbles 3) and no scroll. */
    if (!authored_seam_emit_write(rom, at, UINT32_C(0x0600),
                                  UINT16_C(0x0020)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0604),
                                  UINT16_C(0x0000)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0600),
                                  UINT16_C(0x0021)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0604),
                                  UINT16_C(0x0020)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0600),
                                  UINT16_C(0x0022)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0604),
                                  UINT16_C(0x0000)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0600),
                                  UINT16_C(0x0023)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0604),
                                  UINT16_C(0x0020)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0600),
                                  UINT16_C(0x0012)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0604),
                                  UINT16_C(0x0001)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0600),
                                  UINT16_C(0x0015)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0604),
                                  UINT16_C(0x0001)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0600),
                                  UINT16_C(0x0016)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0604),
                                  UINT16_C(0x0001)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0600),
                                  UINT16_C(0x0010)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0604),
                                  UINT16_C(0x0005)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0600),
                                  UINT16_C(0x002c)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0604),
                                  UINT16_C(0x3333)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0600),
                                  UINT16_C(0x0030)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0604),
                                  UINT16_C(0x0000)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0600),
                                  UINT16_C(0x0031)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0604),
                                  UINT16_C(0x0000)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0600),
                                  UINT16_C(0x0013)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0604),
                                  UINT16_C(0x0000))) {
        return false;
    }
    /* Microprogram: eight canonical CG fetches, then NOPs. */
    if (!authored_seam_emit_write(rom, at, UINT32_C(0x0600),
                                  UINT16_C(0x0014))) {
        return false;
    }
    for (index = 0U; index < 8U; ++index) {
        if (!authored_seam_emit_write(rom, at, UINT32_C(0x0604),
                                      (uint16_t)index)) {
            return false;
        }
    }
    for (index = 0U; index < 8U; ++index) {
        if (!authored_seam_emit_write(rom, at, UINT32_C(0x0604),
                                      UINT16_C(0x0100))) {
            return false;
        }
    }
    /* Palette entry 0, palette offset register 0x05 clear, and both VCE
     * priority registers clear. */
    if (!authored_seam_emit_write(rom, at, UINT32_C(0x0300),
                                  UINT16_C(0x0001)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0304),
                                  UINT16_C(0x0000)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0300),
                                  UINT16_C(0x0002)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0304), palette) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0300),
                                  UINT16_C(0x0005)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0304),
                                  UINT16_C(0x0000)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0300),
                                  UINT16_C(0x0008)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0304),
                                  UINT16_C(0x0000)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0300),
                                  UINT16_C(0x0009)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0304),
                                  UINT16_C(0x0000))) {
        return false;
    }
    /* Picture mode 0x0500 enables the VDC background and BG0, then loop. */
    if (!authored_seam_emit_write(rom, at, UINT32_C(0x0300),
                                  UINT16_C(0x0000)) ||
        !authored_seam_emit_write(rom, at, UINT32_C(0x0304),
                                  UINT16_C(0x0500)) ||
        !authored_seam_emit_instruction(rom, *at, UINT16_C(0xa800),
                                        UINT16_C(0x0000))) {
        return false;
    }
    *at += 4U;
    return true;
}

/* variant 0 is the expected frame, variant 1 the wrong-palette control. */
static bool authored_seam_fixture_build(uint8_t rom[AUTHORED_SEAM_ROM_SIZE],
                                        unsigned variant)
{
    uint32_t at = AUTHORED_SEAM_PROGRAM_PC;
    uint16_t palette;

    if (rom == NULL || variant > 1U) {
        return false;
    }
    palette = variant == 0U ? AUTHORED_SEAM_PALETTE_EXPECTED
                            : AUTHORED_SEAM_PALETTE_CONTROL;
    memset(rom, 0, AUTHORED_SEAM_ROM_SIZE);
    memcpy(rom, authored_seam_magic, AUTHORED_SEAM_MAGIC_SIZE);
    /* JR -0x7ff0 from the reset vector to the long program. */
    if (!authored_seam_emit_instruction(rom, PCFX_RESET_PC, UINT16_C(0xabff),
                                        UINT16_C(0x8010))) {
        return false;
    }
    return authored_seam_emit_draw(rom, &at, palette);
}

#endif
