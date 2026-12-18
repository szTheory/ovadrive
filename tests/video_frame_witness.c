/* Authored machine-frame witness: pins the frame seam's reset, composition and
 * clearing contract without the real firmware. */
#include "pcfx_machine.h"
#include "pcfx_video.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WITNESS_PC UINT32_C(0xfffffe00)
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
    /* JR -0x1f0 from reset to WITNESS_PC. */
    return emit_instruction(rom, PCFX_RESET_PC, UINT16_C(0xabff),
                            UINT16_C(0xfe10));
}

static bool emit_jr_self(uint8_t *rom, uint32_t address)
{
    return emit_instruction(rom, address, UINT16_C(0xa800), UINT16_C(0x0000));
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

/* IN.H reg, port[r0]. */
static bool emit_in_h(uint8_t *rom, uint32_t address, unsigned reg,
                      uint32_t port)
{
    return emit_instruction(rom, address,
                            imm_opcode(UINT16_C(0x39), 0U, reg),
                            (uint16_t)port);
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

/* One authored port write. */
struct authored_write {
    uint32_t port;
    uint16_t value;
};

/* Emits the reset jump, one write per entry, then jump-to-self. */
static bool build_writes(uint8_t *rom,
                         const struct authored_write *writes,
                         size_t count)
{
    uint32_t at = WITNESS_PC;

    if (!emit_reset_jump(rom)) {
        return false;
    }
    for (size_t i = 0U; i < count; ++i) {
        if (!emit_write(rom, &at, writes[i].port, writes[i].value)) {
            return false;
        }
    }
    return emit_jr_self(rom, at);
}

/* Sets the VCE picture mode with a layer bit, selects palette offset 0 and
 * writes entry 0 = 0x8088 (mid grey), then loops. */
static bool build_vce_backdrop(uint8_t *rom)
{
    static const struct authored_write writes[] = {
        {UINT32_C(0x0300), UINT16_C(0x0000)}, /* VCE select picture mode */
        {UINT32_C(0x0304), UINT16_C(0x0300)}, /* layer bits 8 and 9 */
        {UINT32_C(0x0300), UINT16_C(0x0001)}, /* VCE select palette offset */
        {UINT32_C(0x0304), UINT16_C(0x0000)},
        {UINT32_C(0x0300), UINT16_C(0x0002)}, /* VCE select palette data */
        {UINT32_C(0x0304), UINT16_C(0x8088)}
    };

    return build_writes(rom, writes, sizeof(writes) / sizeof(writes[0]));
}

/* One authored write-only program, used to prove the seam stays invisible to
 * the guest. It touches VDC control and data, every retained VCE encoder
 * register and KING data memory, then loops. */
static bool build_guest_program(uint8_t *rom)
{
    static const struct {
        uint32_t port;
        uint16_t value;
    } writes[] = {
        {UINT32_C(0x0400), UINT16_C(0x0005)}, /* VDC-A select control */
        {UINT32_C(0x0404), UINT16_C(0x00c0)}, /* VDC-A control */
        {UINT32_C(0x0400), UINT16_C(0x0002)}, /* VDC-A select data */
        {UINT32_C(0x0404), UINT16_C(0x1111)},
        {UINT32_C(0x0404), UINT16_C(0x2222)},
        {UINT32_C(0x0500), UINT16_C(0x0005)}, /* VDC-B select control */
        {UINT32_C(0x0504), UINT16_C(0x00c0)},
        {UINT32_C(0x0500), UINT16_C(0x0002)},
        {UINT32_C(0x0504), UINT16_C(0x1111)},
        {UINT32_C(0x0300), UINT16_C(0x0000)}, /* VCE select picture mode */
        {UINT32_C(0x0304), UINT16_C(0x0300)},
        {UINT32_C(0x0300), UINT16_C(0x0001)}, /* VCE select palette offset */
        {UINT32_C(0x0304), UINT16_C(0x0000)},
        {UINT32_C(0x0300), UINT16_C(0x0002)}, /* VCE select palette data */
        {UINT32_C(0x0304), UINT16_C(0x8088)},
        {UINT32_C(0x0300), UINT16_C(0x0004)}, /* VCE palette offsets */
        {UINT32_C(0x0304), UINT16_C(0x0001)},
        {UINT32_C(0x0300), UINT16_C(0x0005)},
        {UINT32_C(0x0304), UINT16_C(0x0002)},
        {UINT32_C(0x0300), UINT16_C(0x0006)},
        {UINT32_C(0x0304), UINT16_C(0x0003)},
        {UINT32_C(0x0300), UINT16_C(0x0007)},
        {UINT32_C(0x0304), UINT16_C(0x00ff)},
        {UINT32_C(0x0600), UINT16_C(0x0040)}, /* KING select 0x40 */
        {UINT32_C(0x0604), UINT16_C(0x0001)}, /* KING transfer enable */
        {UINT32_C(0x0600), UINT16_C(0x000d)}, /* KING DMA address */
        {UINT32_C(0x0604), UINT16_C(0x0000)},
        {UINT32_C(0x0606), UINT16_C(0x0004)},
        {UINT32_C(0x0600), UINT16_C(0x000e)}, /* KING DMA data */
        {UINT32_C(0x0604), UINT16_C(0x1111)},
        {UINT32_C(0x0600), UINT16_C(0x0012)}, /* KING BG0 priority */
        {UINT32_C(0x0604), UINT16_C(0x0003)},
        {UINT32_C(0x0600), UINT16_C(0x0013)}, /* KING microprogram address */
        {UINT32_C(0x0604), UINT16_C(0x0000)},
        {UINT32_C(0x0600), UINT16_C(0x0014)}, /* KING microprogram data */
        {UINT32_C(0x0604), UINT16_C(0x0008)},
        {UINT32_C(0x0600), UINT16_C(0x0016)}, /* KING BG0 scroll mode */
        {UINT32_C(0x0604), UINT16_C(0x0001)},
        {UINT32_C(0x0600), UINT16_C(0x0020)}, /* KING BG0 BAT base */
        {UINT32_C(0x0604), UINT16_C(0x0010)},
        {UINT32_C(0x0600), UINT16_C(0x0021)}, /* KING BG0 CG base */
        {UINT32_C(0x0604), UINT16_C(0x0020)},
        {UINT32_C(0x0600), UINT16_C(0x002c)}, /* KING BG0 size */
        {UINT32_C(0x0604), UINT16_C(0x3333)},
        {UINT32_C(0x0600), UINT16_C(0x0030)}, /* KING BG0 X scroll */
        {UINT32_C(0x0604), UINT16_C(0x0000)},
        {UINT32_C(0x0300), UINT16_C(0x0008)}, /* VCE priority 0 */
        {UINT32_C(0x0304), UINT16_C(0x0007)},
        {UINT32_C(0x0300), UINT16_C(0x0009)}, /* VCE priority 1 */
        {UINT32_C(0x0304), UINT16_C(0x0000)},
        {UINT32_C(0x0600), UINT16_C(0x0020)}, /* KING BG0 BAT base */
        {UINT32_C(0x0604), UINT16_C(0x0000)}
    };
    uint32_t at = WITNESS_PC;

    if (!emit_reset_jump(rom)) {
        return false;
    }
    for (size_t i = 0U; i < sizeof(writes) / sizeof(writes[0]); ++i) {
        if (!emit_write(rom, &at, writes[i].port, writes[i].value)) {
            return false;
        }
    }
    return emit_jr_self(rom, at);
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

/* Every pixel equals one authored value. */
static bool frame_pixels_equal(const struct pcfx_video_frame *frame,
                               uint32_t value)
{
    for (uint32_t i = 0U; i < PCFX_VIDEO_FRAME_MAX_PIXELS; ++i) {
        if (frame->pixels[i] != value) {
            return false;
        }
    }
    return true;
}

/* One composed pixel, row-major with no padding. */
static uint32_t frame_pixel_at(const struct pcfx_video_frame *frame,
                               uint32_t x,
                               uint32_t y)
{
    return frame->pixels[y * PCFX_VIDEO_FRAME_MAX_WIDTH + x];
}

/* How many composed pixels differ from one authored value. */
static uint32_t frame_count_not_equal(const struct pcfx_video_frame *frame,
                                      uint32_t value)
{
    uint32_t count = 0U;
    for (uint32_t i = 0U; i < PCFX_VIDEO_FRAME_MAX_PIXELS; ++i) {
        if (frame->pixels[i] != value) {
            ++count;
        }
    }
    return count;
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

/* Steps until the raster wraps to a lower line, proving a frame boundary was
 * crossed without relying on the seam. Returns attempts used, or 0 on a stop
 * or budget exhaustion. */
static unsigned run_until_wrap(struct pcfx_machine *machine, unsigned budget)
{
    uint16_t previous = machine->video_raster.line;
    unsigned attempts = 0U;
    while (attempts < budget) {
        ++attempts;
        if (pcfx_machine_step(machine) != PCFX_STEP_OK) {
            return 0U;
        }
        if (machine->video_raster.line < previous) {
            return attempts;
        }
        previous = machine->video_raster.line;
    }
    return 0U;
}

/* Steps exactly count times; false if the guest stops early. */
static bool step_n(struct pcfx_machine *machine, unsigned count)
{
    for (unsigned i = 0U; i < count; ++i) {
        if (pcfx_machine_step(machine) != PCFX_STEP_OK) {
            return false;
        }
    }
    return true;
}

/* Resets onto an authored write program and steps past every write and into the
 * trailing loop. False if the guest stopped first. */
static bool execute_writes(struct pcfx_machine *machine,
                           const struct authored_write *writes,
                           size_t count)
{
    uint8_t *rom = new_rom();
    bool passed = rom != NULL && build_writes(rom, writes, count) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE) &&
                  step_n(machine, (unsigned)(count * 2U + 16U));

    free(rom);
    return passed;
}

/* Resets onto an authored write program that ends with one IN.H from read_port
 * into r2, steps past it, and reports the register. False if the guest stopped
 * first; the retained state is left for the caller to inspect. */
static bool execute_read_after_writes(struct pcfx_machine *machine,
                                      const struct authored_write *writes,
                                      size_t count,
                                      uint32_t read_port,
                                      uint32_t *value)
{
    uint8_t *rom = new_rom();
    uint32_t at = WITNESS_PC;
    bool passed = rom != NULL && emit_reset_jump(rom);
    for (size_t i = 0U; passed && i < count; ++i) {
        passed = emit_write(rom, &at, writes[i].port, writes[i].value);
    }
    passed = passed && emit_in_h(rom, at, 2U, read_port);
    at += 4U;
    passed = passed && emit_jr_self(rom, at) &&
             pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE) &&
             step_n(machine, (unsigned)(count * 2U + 16U));
    if (value != NULL) {
        *value = machine->gpr[2];
    }
    free(rom);
    return passed;
}


/* Every guest-visible byte except the contiguous derived span from the
 * observation block through the end of the frame block. */
static bool guest_state_matches(const struct pcfx_machine *a,
                                const struct pcfx_machine *b)
{
    const size_t start = offsetof(struct pcfx_machine, video_observation);
    const size_t end = offsetof(struct pcfx_machine, video_frame) +
                       sizeof(struct pcfx_video_frame);
    const unsigned char *a_bytes = (const unsigned char *)a;
    const unsigned char *b_bytes = (const unsigned char *)b;

    return memcmp(a_bytes, b_bytes, start) == 0 &&
           memcmp(a_bytes + end, b_bytes + end,
                  sizeof(struct pcfx_machine) - end) == 0;
}

/* The sentinel byte and pixel a refused capture must leave untouched. */
#define SENTINEL_BYTE UINT8_C(0xa5)
#define SENTINEL_PIXEL UINT32_C(0xa5a5a5a5)

static uint32_t *new_pixels(void)
{
    return (uint32_t *)malloc((size_t)PCFX_VIDEO_FRAME_MAX_PIXELS *
                              sizeof(uint32_t));
}

static void fill_pixels(uint32_t *pixels)
{
    for (size_t i = 0U; i < (size_t)PCFX_VIDEO_FRAME_MAX_PIXELS; ++i) {
        pixels[i] = SENTINEL_PIXEL;
    }
}

static bool pixels_unchanged(const uint32_t *pixels)
{
    for (size_t i = 0U; i < (size_t)PCFX_VIDEO_FRAME_MAX_PIXELS; ++i) {
        if (pixels[i] != SENTINEL_PIXEL) {
            return false;
        }
    }
    return true;
}

static void fill_view(struct pcfx_video_frame_view *view)
{
    memset(view, SENTINEL_BYTE, sizeof(*view));
}

static bool view_unchanged(const struct pcfx_video_frame_view *view)
{
    struct pcfx_video_frame_view sentinel;
    fill_view(&sentinel);
    return memcmp(view, &sentinel, sizeof(sentinel)) == 0;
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

static void test_first_wrap_composes_backdrop(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = rom != NULL && machine != NULL && build_vce_backdrop(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        machine->video_frame.enabled = true;
        (void)run_until_valid(machine, ONE_WRAP_BUDGET);
        passed = machine->video_frame.valid &&
                 machine->video_frame.counter == 1U &&
                 machine->video_frame.width == (uint16_t)512U &&
                 machine->video_frame.height == (uint16_t)480U &&
                 frame_pixels_equal(&machine->video_frame,
                                    UINT32_C(0x00808080));
    }
    report_test("a guest VCE palette write composes an entry-0 backdrop",
                passed, NULL);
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

static void test_encoder_picture_mode_retains_all_bits(void)
{
    static const struct authored_write writes[] = {
        {UINT32_C(0x0300), UINT16_C(0x0000)}, /* VCE select picture mode */
        {UINT32_C(0x0304), UINT16_C(0xffff)}
    };
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL &&
                  execute_writes(machine, writes,
                                 sizeof(writes) / sizeof(writes[0]));
    passed = passed &&
             machine->video_frame.compositor_control == UINT16_C(0xffff) &&
             machine->video_raster.mode == (uint8_t)UINT16_C(0x0003) &&
             machine->video_fast_dots;
    report_test("a select-0 write keeps all 16 bits and still derives the raster",
                passed, NULL);
    free(machine);
}

static void test_palette_offset_masks_to_nine_bits(void)
{
    static const struct authored_write writes[] = {
        {UINT32_C(0x0300), UINT16_C(0x0001)}, /* VCE select palette offset */
        {UINT32_C(0x0304), UINT16_C(0xffff)}
    };
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL &&
                  execute_writes(machine, writes,
                                 sizeof(writes) / sizeof(writes[0])) &&
                  machine->video_frame.palette_write_offset ==
                      UINT16_C(0x01ff);
    report_test("a select-1 write masks the palette offset to nine bits",
                passed, NULL);
    free(machine);
}

static void test_palette_write_wraps_from_511_to_zero(void)
{
    static const struct authored_write writes[] = {
        {UINT32_C(0x0300), UINT16_C(0x0001)},
        {UINT32_C(0x0304), UINT16_C(0xffff)}, /* offset 511 */
        {UINT32_C(0x0300), UINT16_C(0x0002)},
        {UINT32_C(0x0304), UINT16_C(0x1234)}, /* palette[511] */
        {UINT32_C(0x0304), UINT16_C(0x5678)}  /* wraps to palette[0] */
    };
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL &&
                  execute_writes(machine, writes,
                                 sizeof(writes) / sizeof(writes[0])) &&
                  machine->video_frame.palette[511] == UINT16_C(0x1234) &&
                  machine->video_frame.palette[0] == UINT16_C(0x5678) &&
                  machine->video_frame.palette_write_offset == UINT16_C(0x0001) &&
                  machine->video_frame.palette_entry_zero_written;
    report_test("a write at 511 wraps to entry 0 with no out-of-bounds index",
                passed, NULL);
    free(machine);
}

static void test_palette_auto_increment_from_cold_reset(void)
{
    static const struct authored_write writes[] = {
        {UINT32_C(0x0300), UINT16_C(0x0002)}, /* VCE select palette data */
        {UINT32_C(0x0304), UINT16_C(0x0000)}, /* palette[0] */
        {UINT32_C(0x0304), UINT16_C(0x1234)}  /* palette[1] */
    };
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL &&
                  execute_writes(machine, writes,
                                 sizeof(writes) / sizeof(writes[0])) &&
                  machine->video_frame.palette[0] == UINT16_C(0x0000) &&
                  machine->video_frame.palette[1] == UINT16_C(0x1234) &&
                  machine->video_frame.palette_write_offset == UINT16_C(0x0002) &&
                  machine->video_frame.palette_entry_zero_written;
    report_test("select-2 writes land at consecutive entries from offset 0",
                passed, NULL);
    free(machine);
}

static void test_palette_offsets_keep_full_and_masked_bits(void)
{
    static const struct authored_write writes[] = {
        {UINT32_C(0x0300), UINT16_C(0x0004)},
        {UINT32_C(0x0304), UINT16_C(0xffff)},
        {UINT32_C(0x0300), UINT16_C(0x0005)},
        {UINT32_C(0x0304), UINT16_C(0xbeef)},
        {UINT32_C(0x0300), UINT16_C(0x0006)},
        {UINT32_C(0x0304), UINT16_C(0x1234)},
        {UINT32_C(0x0300), UINT16_C(0x0007)},
        {UINT32_C(0x0304), UINT16_C(0xffff)}
    };
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL &&
                  execute_writes(machine, writes,
                                 sizeof(writes) / sizeof(writes[0])) &&
                  machine->video_frame.palette_offsets[0] ==
                      UINT16_C(0xffff) &&
                  machine->video_frame.palette_offsets[1] ==
                      UINT16_C(0xbeef) &&
                  machine->video_frame.palette_offsets[2] ==
                      UINT16_C(0x1234) &&
                  machine->video_frame.palette_offsets[3] ==
                      UINT16_C(0x00ff);
    report_test("offsets 0x04-0x06 keep 16 bits and 0x07 keeps eight",
                passed, NULL);
    free(machine);
}

static void test_discarded_writes_kept_and_unkept(void)
{
    static const struct authored_write unkept[] = {
        {UINT32_C(0x0300), UINT16_C(0x000a)}, /* chroma key: still discarded */
        {UINT32_C(0x0304), UINT16_C(0xffff)}
    };
    static const struct authored_write kept[] = {
        {UINT32_C(0x0300), UINT16_C(0x0001)},
        {UINT32_C(0x0304), UINT16_C(0xffff)}
    };
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL &&
                  execute_writes(machine, unkept,
                                 sizeof(unkept) / sizeof(unkept[0])) &&
                  machine->discarded_writes == 1U &&
                  execute_writes(machine, kept,
                                 sizeof(kept) / sizeof(kept[0])) &&
                  machine->discarded_writes == 0U;
    report_test("select 0x0a is still discarded while select 0x01 is kept",
                passed, NULL);
    free(machine);
}

/* One authored guest program carries representative BG0 KING registers and both
 * VCE priority registers through the ports into instance-owned state. The
 * literal expected values are the oracle; they come from the pinned reference's
 * masks, never from the implementation. */
static void test_bg0_retention_path(void)
{
    static const struct authored_write writes[] = {
        {UINT32_C(0x0600), UINT16_C(0x0012)}, /* KING select 0x12 */
        {UINT32_C(0x0604), UINT16_C(0x0001)},
        {UINT32_C(0x0600), UINT16_C(0x0013)}, /* KING select 0x13, address */
        {UINT32_C(0x0604), UINT16_C(0x0000)},
        {UINT32_C(0x0600), UINT16_C(0x0014)}, /* KING select 0x14, data */
        {UINT32_C(0x0604), UINT16_C(0x0008)},
        {UINT32_C(0x0604), UINT16_C(0x0009)},
        {UINT32_C(0x0604), UINT16_C(0x0010)},
        {UINT32_C(0x0600), UINT16_C(0x0016)}, /* KING select 0x16 */
        {UINT32_C(0x0604), UINT16_C(0x0011)},
        {UINT32_C(0x0600), UINT16_C(0x0020)}, /* KING select 0x20 */
        {UINT32_C(0x0604), UINT16_C(0x0010)},
        {UINT32_C(0x0600), UINT16_C(0x0021)}, /* KING select 0x21 */
        {UINT32_C(0x0604), UINT16_C(0x0020)},
        {UINT32_C(0x0600), UINT16_C(0x002c)}, /* KING select 0x2c */
        {UINT32_C(0x0604), UINT16_C(0x3333)},
        {UINT32_C(0x0600), UINT16_C(0x0030)}, /* KING select 0x30 */
        {UINT32_C(0x0604), UINT16_C(0x1234)},
        {UINT32_C(0x0300), UINT16_C(0x0008)}, /* VCE select 0x08 */
        {UINT32_C(0x0304), UINT16_C(0xffff)},
        {UINT32_C(0x0300), UINT16_C(0x0009)}, /* VCE select 0x09 */
        {UINT32_C(0x0304), UINT16_C(0xffff)}
    };
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL &&
                  execute_writes(machine, writes,
                                 sizeof(writes) / sizeof(writes[0])) &&
                  machine->king_bg0.priority == UINT32_C(0x0001) &&
                  machine->king_bg0.microprogram_address == UINT32_C(3) &&
                  machine->king_bg0.microprogram[0] == UINT16_C(0x0008) &&
                  machine->king_bg0.microprogram[1] == UINT16_C(0x0009) &&
                  machine->king_bg0.microprogram[2] == UINT16_C(0x0010) &&
                  machine->king_bg0.microprogram[3] == UINT16_C(0x0000) &&
                  machine->king_bg0.scroll_mode == UINT32_C(1) &&
                  machine->king_bg0.bat_base == UINT32_C(0x10) &&
                  machine->king_bg0.cg_base == UINT32_C(0x20) &&
                  machine->king_bg0.size == UINT32_C(0x3333) &&
                  machine->king_bg0.x_scroll == UINT32_C(0x0234) &&
                  machine->video_frame.compositor_priority[0] ==
                      UINT16_C(0x0777) &&
                  machine->video_frame.compositor_priority[1] ==
                      UINT16_C(0x7777);
    report_test("one guest program retains the BG0 and VCE priority registers",
                passed, NULL);
    free(machine);
}

/* Every BG0 write-time mask, with a following high-half write that must not
 * disturb the kept low half. The literals are the reference's masks. */
static void test_bg0_masks_are_exact(void)
{
    static const struct authored_write writes[] = {
        {UINT32_C(0x0600), UINT16_C(0x0012)},
        {UINT32_C(0x0604), UINT16_C(0xffff)},
        {UINT32_C(0x0606), UINT16_C(0x0000)},
        {UINT32_C(0x0600), UINT16_C(0x0013)},
        {UINT32_C(0x0604), UINT16_C(0xffff)},
        {UINT32_C(0x0600), UINT16_C(0x0016)},
        {UINT32_C(0x0604), UINT16_C(0xffff)},
        {UINT32_C(0x0600), UINT16_C(0x0020)},
        {UINT32_C(0x0604), UINT16_C(0xffff)},
        {UINT32_C(0x0606), UINT16_C(0x0000)},
        {UINT32_C(0x0600), UINT16_C(0x0021)},
        {UINT32_C(0x0604), UINT16_C(0xffff)},
        {UINT32_C(0x0606), UINT16_C(0x0000)},
        {UINT32_C(0x0600), UINT16_C(0x0022)},
        {UINT32_C(0x0604), UINT16_C(0xffff)},
        {UINT32_C(0x0606), UINT16_C(0x0000)},
        {UINT32_C(0x0600), UINT16_C(0x0023)},
        {UINT32_C(0x0604), UINT16_C(0xffff)},
        {UINT32_C(0x0606), UINT16_C(0x0000)},
        {UINT32_C(0x0600), UINT16_C(0x002c)},
        {UINT32_C(0x0604), UINT16_C(0xffff)},
        {UINT32_C(0x0600), UINT16_C(0x0030)},
        {UINT32_C(0x0604), UINT16_C(0xffff)},
        {UINT32_C(0x0600), UINT16_C(0x0031)},
        {UINT32_C(0x0604), UINT16_C(0xffff)}
    };
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL &&
                  execute_writes(machine, writes,
                                 sizeof(writes) / sizeof(writes[0])) &&
                  machine->king_bg0.priority == UINT32_C(0xffff) &&
                  machine->king_bg0.microprogram_address == UINT32_C(0x0f) &&
                  machine->king_bg0.scroll_mode == UINT32_C(0x0f) &&
                  machine->king_bg0.bat_base == UINT32_C(0xff) &&
                  machine->king_bg0.cg_base == UINT32_C(0xff) &&
                  machine->king_bg0.sub_bat_base == UINT32_C(0xff) &&
                  machine->king_bg0.sub_cg_base == UINT32_C(0xff) &&
                  machine->king_bg0.size == UINT32_C(0xffff) &&
                  machine->king_bg0.x_scroll == UINT32_C(0x7ff) &&
                  machine->king_bg0.y_scroll == UINT32_C(0x7ff);
    report_test("every BG0 register stores its reference mask", passed, NULL);
    free(machine);
}

/* The two VCE priority registers keep exactly 0x0777 and 0x7777. */
static void test_vce_priority_masks_are_exact(void)
{
    static const struct authored_write writes[] = {
        {UINT32_C(0x0300), UINT16_C(0x0008)},
        {UINT32_C(0x0304), UINT16_C(0xffff)},
        {UINT32_C(0x0300), UINT16_C(0x0009)},
        {UINT32_C(0x0304), UINT16_C(0xffff)}
    };
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL &&
                  execute_writes(machine, writes,
                                 sizeof(writes) / sizeof(writes[0])) &&
                  machine->video_frame.compositor_priority[0] ==
                      UINT16_C(0x0777) &&
                  machine->video_frame.compositor_priority[1] ==
                      UINT16_C(0x7777);
    report_test("VCE 0x08 keeps 0x0777 and 0x09 keeps 0x7777", passed, NULL);
    free(machine);
}

/* The microprogram address is the low half of 0x13, and one low-half 0x14 data
 * write advances it from 15 to 0. */
static void test_microprogram_increment_wraps_from_15_to_0(void)
{
    static const struct authored_write writes[] = {
        {UINT32_C(0x0600), UINT16_C(0x0013)}, /* address 15 */
        {UINT32_C(0x0604), UINT16_C(0x000f)},
        {UINT32_C(0x0600), UINT16_C(0x0014)}, /* data */
        {UINT32_C(0x0604), UINT16_C(0x1000)}
    };
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL &&
                  execute_writes(machine, writes,
                                 sizeof(writes) / sizeof(writes[0])) &&
                  machine->king_bg0.microprogram[15] == UINT16_C(0x1000) &&
                  machine->king_bg0.microprogram_address == UINT32_C(0);
    report_test("one 0x14 data write at address 15 wraps the address to 0",
                passed, NULL);
    free(machine);
}

/* Sixteen low-half 0x14 data writes fill every entry once, and a following
 * high-half 0x14 write changes neither the array nor the address. */
static void test_microprogram_every_entry_and_high_half_no_op(void)
{
    static struct authored_write writes[3U + 16U + 1U];
    struct pcfx_machine *machine = new_machine();
    size_t count = 0U;
    bool passed = true;

    writes[count].port = UINT32_C(0x0600);
    writes[count++].value = UINT16_C(0x0013);
    writes[count].port = UINT32_C(0x0604);
    writes[count++].value = UINT16_C(0x000f);
    writes[count].port = UINT32_C(0x0600);
    writes[count++].value = UINT16_C(0x0014);
    for (unsigned i = 0U; i < 16U; ++i) {
        writes[count].port = UINT32_C(0x0604);
        writes[count++].value = (uint16_t)(UINT16_C(0x1000) + i);
    }
    writes[count].port = UINT32_C(0x0606); /* high half: must do nothing */
    writes[count++].value = UINT16_C(0xdead);

    passed = machine != NULL && execute_writes(machine, writes, count) &&
             machine->king_bg0.microprogram_address == UINT32_C(15);
    for (unsigned i = 0U; passed && i < 16U; ++i) {
        uint32_t entry = (15U + i) & UINT32_C(0x0f);
        passed = machine->king_bg0.microprogram[entry] ==
                 (uint16_t)(UINT16_C(0x1000) + i);
    }
    report_test("sixteen 0x14 writes fill every entry and a high half does nothing",
                passed, NULL);
    free(machine);
}

/* The retained BG0 registers stay unreadable: a data read returns zero and
 * leaves the kept value alone. Each case asserts both, against the literal
 * masked value the reference defines. */
static void test_bg0_registers_are_not_guest_readable(void)
{
    static const struct {
        uint16_t select;
        uint16_t value;
        size_t offset;
        uint32_t expected;
    } cases[] = {
        {UINT16_C(0x0012), UINT16_C(0xffff),
         offsetof(struct pcfx_king_bg0, priority), UINT32_C(0xffff)},
        {UINT16_C(0x0013), UINT16_C(0xffff),
         offsetof(struct pcfx_king_bg0, microprogram_address), UINT32_C(0x0f)},
        {UINT16_C(0x0016), UINT16_C(0xffff),
         offsetof(struct pcfx_king_bg0, scroll_mode), UINT32_C(0x0f)},
        {UINT16_C(0x0020), UINT16_C(0xffff),
         offsetof(struct pcfx_king_bg0, bat_base), UINT32_C(0xff)},
        {UINT16_C(0x0021), UINT16_C(0xffff),
         offsetof(struct pcfx_king_bg0, cg_base), UINT32_C(0xff)},
        {UINT16_C(0x0022), UINT16_C(0xffff),
         offsetof(struct pcfx_king_bg0, sub_bat_base), UINT32_C(0xff)},
        {UINT16_C(0x0023), UINT16_C(0xffff),
         offsetof(struct pcfx_king_bg0, sub_cg_base), UINT32_C(0xff)},
        {UINT16_C(0x002c), UINT16_C(0xffff),
         offsetof(struct pcfx_king_bg0, size), UINT32_C(0xffff)},
        {UINT16_C(0x0030), UINT16_C(0xffff),
         offsetof(struct pcfx_king_bg0, x_scroll), UINT32_C(0x7ff)},
        {UINT16_C(0x0031), UINT16_C(0xffff),
         offsetof(struct pcfx_king_bg0, y_scroll), UINT32_C(0x7ff)}
    };
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL;
    for (size_t i = 0U; passed && i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const struct authored_write writes[] = {
            {UINT32_C(0x0600), cases[i].select},
            {UINT32_C(0x0604), cases[i].value}
        };
        const unsigned char *bg0 = (const unsigned char *)&machine->king_bg0;
        uint32_t read = 0U;
        uint32_t kept = 0U;

        passed = execute_read_after_writes(machine, writes,
                                           sizeof(writes) / sizeof(writes[0]),
                                           UINT32_C(0x0604), &read) &&
                 read == 0U;
        memcpy(&kept, bg0 + cases[i].offset, sizeof(kept));
        passed = passed && kept == cases[i].expected;
    }
    report_test("a read of each retained BG0 register returns zero and keeps it",
                passed, NULL);
    free(machine);
}

/* The registers that were readable before still read back after the change. */
static void test_previously_readable_king_registers_still_read(void)
{
    static const struct {
        uint16_t select;
        uint16_t value;
        uint32_t expected;
    } cases[] = {
        {UINT16_C(0x000f), UINT16_C(0x0030), UINT32_C(0x0030)},
        {UINT16_C(0x0010), UINT16_C(0x1234), UINT32_C(0x1234)},
        {UINT16_C(0x0015), UINT16_C(0x0001), UINT32_C(0x0001)}
    };
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL;
    for (size_t i = 0U; passed && i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const struct authored_write writes[] = {
            {UINT32_C(0x0600), cases[i].select},
            {UINT32_C(0x0604), cases[i].value}
        };
        uint32_t read = 0U;
        passed = execute_read_after_writes(machine, writes,
                                           sizeof(writes) / sizeof(writes[0]),
                                           UINT32_C(0x0604), &read) &&
                 read == cases[i].expected;
    }
    report_test("KING 0x0f, 0x10 and 0x15 keep their read-back values", passed,
                NULL);
    free(machine);
}

/* A second cold reset clears every new BG0 field and both priority words. */
static void test_second_reset_clears_bg0_state(void)
{
    static const struct authored_write writes[] = {
        {UINT32_C(0x0600), UINT16_C(0x0012)},
        {UINT32_C(0x0604), UINT16_C(0xffff)},
        {UINT32_C(0x0600), UINT16_C(0x0013)},
        {UINT32_C(0x0604), UINT16_C(0x000f)},
        {UINT32_C(0x0600), UINT16_C(0x0014)},
        {UINT32_C(0x0604), UINT16_C(0x1234)},
        {UINT32_C(0x0604), UINT16_C(0x5678)},
        {UINT32_C(0x0600), UINT16_C(0x0016)},
        {UINT32_C(0x0604), UINT16_C(0x000f)},
        {UINT32_C(0x0600), UINT16_C(0x0020)},
        {UINT32_C(0x0604), UINT16_C(0x00ff)},
        {UINT32_C(0x0600), UINT16_C(0x0021)},
        {UINT32_C(0x0604), UINT16_C(0x00ff)},
        {UINT32_C(0x0600), UINT16_C(0x0022)},
        {UINT32_C(0x0604), UINT16_C(0x00ff)},
        {UINT32_C(0x0600), UINT16_C(0x0023)},
        {UINT32_C(0x0604), UINT16_C(0x00ff)},
        {UINT32_C(0x0600), UINT16_C(0x002c)},
        {UINT32_C(0x0604), UINT16_C(0xffff)},
        {UINT32_C(0x0600), UINT16_C(0x0030)},
        {UINT32_C(0x0604), UINT16_C(0x07ff)},
        {UINT32_C(0x0600), UINT16_C(0x0031)},
        {UINT32_C(0x0604), UINT16_C(0x07ff)},
        {UINT32_C(0x0300), UINT16_C(0x0008)},
        {UINT32_C(0x0304), UINT16_C(0xffff)},
        {UINT32_C(0x0300), UINT16_C(0x0009)},
        {UINT32_C(0x0304), UINT16_C(0xffff)}
    };
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = rom != NULL && machine != NULL &&
                  build_writes(rom, writes,
                               sizeof(writes) / sizeof(writes[0])) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE) &&
                  step_n(machine,
                         (unsigned)(sizeof(writes) / sizeof(writes[0])) * 2U +
                             16U);
    if (passed) {
        struct pcfx_king_bg0 zero_bg0;
        memset(&zero_bg0, 0, sizeof(zero_bg0));
        passed = machine->king_bg0.priority != 0U &&
                 machine->king_bg0.microprogram[0] != 0U &&
                 machine->king_bg0.microprogram_address != 0U &&
                 machine->king_bg0.size != 0U &&
                 machine->video_frame.compositor_priority[0] != 0U &&
                 machine->video_frame.compositor_priority[1] != 0U &&
                 pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE) &&
                 memcmp(&machine->king_bg0, &zero_bg0,
                        sizeof(zero_bg0)) == 0 &&
                 machine->video_frame.compositor_priority[0] == 0U &&
                 machine->video_frame.compositor_priority[1] == 0U;
    }
    report_test("a second cold reset clears every BG0 field and both priorities",
                passed, NULL);
    free(machine);
    free(rom);
}

/* Retention never depends on the host flags: disabling both the seam and the
 * observation block still retains every guest write. */
static void test_bg0_retention_ignores_host_flags(void)
{
    static const struct authored_write writes[] = {
        {UINT32_C(0x0600), UINT16_C(0x0012)},
        {UINT32_C(0x0604), UINT16_C(0x0002)},
        {UINT32_C(0x0600), UINT16_C(0x0013)},
        {UINT32_C(0x0604), UINT16_C(0x0000)},
        {UINT32_C(0x0600), UINT16_C(0x0014)},
        {UINT32_C(0x0604), UINT16_C(0x0008)},
        {UINT32_C(0x0604), UINT16_C(0x0009)},
        {UINT32_C(0x0600), UINT16_C(0x0016)},
        {UINT32_C(0x0604), UINT16_C(0x0001)},
        {UINT32_C(0x0600), UINT16_C(0x0020)},
        {UINT32_C(0x0604), UINT16_C(0x0010)},
        {UINT32_C(0x0600), UINT16_C(0x0021)},
        {UINT32_C(0x0604), UINT16_C(0x0020)},
        {UINT32_C(0x0600), UINT16_C(0x002c)},
        {UINT32_C(0x0604), UINT16_C(0x3333)},
        {UINT32_C(0x0600), UINT16_C(0x0030)},
        {UINT32_C(0x0604), UINT16_C(0x1234)},
        {UINT32_C(0x0300), UINT16_C(0x0008)},
        {UINT32_C(0x0304), UINT16_C(0xffff)},
        {UINT32_C(0x0300), UINT16_C(0x0009)},
        {UINT32_C(0x0304), UINT16_C(0xffff)}
    };
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = rom != NULL && machine != NULL &&
                  build_writes(rom, writes,
                               sizeof(writes) / sizeof(writes[0])) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        machine->video_frame.enabled = false;
        machine->video_observation.enabled = false;
        passed = step_n(machine,
                        (unsigned)(sizeof(writes) / sizeof(writes[0])) * 2U +
                            16U) &&
                 !machine->video_frame.enabled &&
                 !machine->video_observation.enabled &&
                 machine->king_bg0.priority == UINT32_C(0x0002) &&
                 machine->king_bg0.microprogram_address == UINT32_C(2) &&
                 machine->king_bg0.microprogram[0] == UINT16_C(0x0008) &&
                 machine->king_bg0.microprogram[1] == UINT16_C(0x0009) &&
                 machine->king_bg0.scroll_mode == UINT32_C(1) &&
                 machine->king_bg0.bat_base == UINT32_C(0x10) &&
                 machine->king_bg0.cg_base == UINT32_C(0x20) &&
                 machine->king_bg0.size == UINT32_C(0x3333) &&
                 machine->king_bg0.x_scroll == UINT32_C(0x0234) &&
                 machine->video_frame.compositor_priority[0] ==
                     UINT16_C(0x0777) &&
                 machine->video_frame.compositor_priority[1] ==
                     UINT16_C(0x7777);
    }
    report_test("disabling the seam and observation still retains every write",
                passed, NULL);
    free(machine);
    free(rom);
}

/* Sets retained BG0 state directly to one fully eligible authored fixture: a
 * 1x1 endless BAT whose KING cell 0x4000 is bank 1, tile 0, and a CG tile at
 * 0x8000 that is pixel index 1 everywhere. With no palette offset that composes
 * palette entry 17 (0x8088, mid grey) over the entry-0 backdrop. The literals
 * are the oracle; no firmware is involved. */
static void build_bg0_fixture(struct pcfx_machine *machine)
{
    static const uint16_t microprogram[16] = {
        UINT16_C(0x0008), UINT16_C(0x0009), UINT16_C(0x0010),
        UINT16_C(0x0100), UINT16_C(0x0100), UINT16_C(0x0100),
        UINT16_C(0x0100), UINT16_C(0x0100), UINT16_C(0x0100),
        UINT16_C(0x0100), UINT16_C(0x0100), UINT16_C(0x0100),
        UINT16_C(0x0100), UINT16_C(0x0100), UINT16_C(0x0100),
        UINT16_C(0x0100)
    };

    machine->video_frame.compositor_control = UINT16_C(0x0500);
    machine->video_frame.palette[0] = UINT16_C(0x0000);
    machine->video_frame.palette[1] = UINT16_C(0x8088);
    machine->video_frame.palette[17] = UINT16_C(0x8088);
    machine->king_background_mode = UINT32_C(0x000a);
    machine->king_program_control = UINT32_C(1);
    machine->king_bg0.priority = UINT32_C(0x0001);
    machine->king_bg0.size = UINT32_C(0x3333);
    machine->king_bg0.scroll_mode = UINT32_C(1);
    machine->king_bg0.bat_base = UINT32_C(0x10);
    machine->king_bg0.cg_base = UINT32_C(0x20);
    machine->king_bg0.sub_bat_base = UINT32_C(0x10);
    machine->king_bg0.sub_cg_base = UINT32_C(0x20);
    for (unsigned i = 0U; i < 16U; ++i) {
        machine->king_bg0.microprogram[i] = microprogram[i];
    }
    machine->king_memory[0][0x4000] = UINT16_C(0x1000);
    for (uint32_t i = 0U; i < 16U; ++i) {
        machine->king_memory[0][0x8000U + i] = UINT16_C(0x1111);
    }
}

/* One fully eligible authored BG0 state composes every pixel from the
 * converted BG0 palette entry, proving the retained-state-to-pixels path end to
 * end. */
static void test_bg0_draws_end_to_end(void)
{
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL;
    if (passed) {
        build_bg0_fixture(machine);
        pcfx_video_compose_frame(machine);
        passed = machine->video_frame.valid &&
                 machine->video_frame.counter == 1U &&
                 machine->video_frame.width == (uint16_t)512U &&
                 machine->video_frame.height == (uint16_t)480U &&
                 frame_pixels_equal(&machine->video_frame,
                                    UINT32_C(0x00808080));
    }
    report_test("an eligible BG0 state composes the converted tile colour",
                passed, NULL);
    free(machine);
}

/* Sets retained BG0 state directly to one fully eligible mode-5 (16M direct
 * colour, BAT bit 3 clear) authored fixture: an 8x8 linear CG bitmap at 0x8000
 * whose every pair halfword is Y 0x80/0x80 and every U/V halfword is 0x8080.
 * With no palette offset that composes 0x00808080 everywhere over the entry-0
 * backdrop. The literals are the oracle; no firmware is involved. */
static void build_bg0_16m_fixture(struct pcfx_machine *machine)
{
    static const uint16_t microprogram[16] = {
        UINT16_C(0x0000), UINT16_C(0x0001), UINT16_C(0x0002),
        UINT16_C(0x0003), UINT16_C(0x0004), UINT16_C(0x0005),
        UINT16_C(0x0006), UINT16_C(0x0007), UINT16_C(0x0100),
        UINT16_C(0x0100), UINT16_C(0x0100), UINT16_C(0x0100),
        UINT16_C(0x0100), UINT16_C(0x0100), UINT16_C(0x0100),
        UINT16_C(0x0100)
    };

    machine->video_frame.compositor_control = UINT16_C(0x0500);
    machine->video_frame.palette[0] = UINT16_C(0x0000);
    machine->king_background_mode = UINT32_C(0x0005);
    machine->king_program_control = UINT32_C(1);
    machine->king_bg0.priority = UINT32_C(0x0001);
    machine->king_bg0.size = UINT32_C(0x3333);
    machine->king_bg0.scroll_mode = UINT32_C(1);
    machine->king_bg0.bat_base = UINT32_C(0);
    machine->king_bg0.cg_base = UINT32_C(0x20);
    machine->king_bg0.sub_bat_base = UINT32_C(0);
    machine->king_bg0.sub_cg_base = UINT32_C(0x20);
    for (unsigned i = 0U; i < 16U; ++i) {
        machine->king_bg0.microprogram[i] = microprogram[i];
    }
    for (uint32_t i = 0U; i < 64U; ++i) {
        machine->king_memory[0][0x8000U + i] = UINT16_C(0x8080);
    }
}

/* One fully eligible authored mode-5 non-BAT state composes every pixel from
 * the converted 16M YUV colour, proving the retained-state-to-pixels path end
 * to end. */
static void test_bg0_16m_draws_end_to_end(void)
{
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL;
    if (passed) {
        build_bg0_16m_fixture(machine);
        pcfx_video_compose_frame(machine);
        passed = machine->video_frame.valid &&
                 machine->video_frame.counter == 1U &&
                 machine->video_frame.width == (uint16_t)512U &&
                 machine->video_frame.height == (uint16_t)480U &&
                 frame_pixels_equal(&machine->video_frame,
                                    UINT32_C(0x00808080));
    }
    report_test("an eligible mode-5 non-BAT state composes the 16M colour",
                passed, NULL);
    free(machine);
}

static void test_refused_encoder_selects_stop_the_guest(void)
{
    static const struct authored_write refusal_03[] = {
        {UINT32_C(0x0300), UINT16_C(0x0003)},
        {UINT32_C(0x0304), UINT16_C(0xffff)}
    };
    static const struct authored_write refusal_16[] = {
        {UINT32_C(0x0300), UINT16_C(0x0016)},
        {UINT32_C(0x0304), UINT16_C(0xffff)}
    };
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL &&
                  !execute_writes(machine, refusal_03,
                                  sizeof(refusal_03) /
                                      sizeof(refusal_03[0])) &&
                  machine->stopped &&
                  machine->stop.cause == PCFX_FAULT_UNMAPPED_IO &&
                  !execute_writes(machine, refusal_16,
                                  sizeof(refusal_16) /
                                      sizeof(refusal_16[0])) &&
                  machine->stopped &&
                  machine->stop.cause == PCFX_FAULT_UNMAPPED_IO;
    report_test("encoder selects 0x03 and 0x16 still refuse the write",
                passed, NULL);
    free(machine);
}

static void test_vce_decode_accessors(void)
{
    bool passed = !pcfx_vce_any_layer(UINT16_C(0x0000)) &&
                  pcfx_vce_any_layer(UINT16_C(0x0100)) &&
                  pcfx_vce_layer_bits(UINT16_C(0xffff)) == UINT16_C(0x7f00) &&
                  pcfx_vce_fast_dot_clock(UINT16_C(0x0008)) &&
                  !pcfx_vce_fast_dot_clock(UINT16_C(0x0000)) &&
                  pcfx_vce_interlaced(UINT16_C(0x0002)) &&
                  !pcfx_vce_interlaced(UINT16_C(0x0000)) &&
                  pcfx_vce_vdc_combine(UINT16_C(0x00c0)) == UINT16_C(0x00c0) &&
                  pcfx_vce_vdc_combine(UINT16_C(0x0030)) == UINT16_C(0x0000);
    report_test("the accessors decode the layer, dot-clock, interlace and combine bits",
                passed, NULL);
}

static void test_vce_frame_lines_accessor(void)
{
    bool passed = pcfx_vce_frame_lines(UINT16_C(0x0001)) == UINT16_C(262) &&
                  pcfx_vce_frame_lines(UINT16_C(0x0000)) == UINT16_C(263) &&
                  pcfx_vce_frame_lines(UINT16_C(0xffff)) == UINT16_C(262);
    report_test("picture mode bit 0 selects 262 lines, else 263", passed, NULL);
}

static void test_second_reset_clears_vce_state(void)
{
    static const struct authored_write writes[] = {
        {UINT32_C(0x0300), UINT16_C(0x0000)},
        {UINT32_C(0x0304), UINT16_C(0xffff)},
        {UINT32_C(0x0300), UINT16_C(0x0001)},
        {UINT32_C(0x0304), UINT16_C(0xffff)},
        {UINT32_C(0x0300), UINT16_C(0x0002)},
        {UINT32_C(0x0304), UINT16_C(0x1234)},
        {UINT32_C(0x0304), UINT16_C(0x5678)},
        {UINT32_C(0x0300), UINT16_C(0x0004)},
        {UINT32_C(0x0304), UINT16_C(0xffff)},
        {UINT32_C(0x0300), UINT16_C(0x0007)},
        {UINT32_C(0x0304), UINT16_C(0xffff)}
    };
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = rom != NULL && machine != NULL &&
                  build_writes(rom, writes,
                               sizeof(writes) / sizeof(writes[0])) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE) &&
                  step_n(machine,
                         (unsigned)(sizeof(writes) / sizeof(writes[0])) * 2U +
                             16U);
    if (passed) {
        bool palette_zero = true;
        machine->video_frame.compositor_control = UINT16_C(0xffff);
        passed = pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE) &&
                 machine->video_frame.compositor_control == UINT16_C(0x0000) &&
                 machine->video_frame.palette_write_offset ==
                     UINT16_C(0x0000) &&
                 !machine->video_frame.palette_entry_zero_written;
        for (uint32_t i = 0U; i < PCFX_VIDEO_PALETTE_ENTRIES; ++i) {
            if (machine->video_frame.palette[i] != 0U) {
                palette_zero = false;
            }
        }
        for (uint32_t i = 0U; i < 4U; ++i) {
            if (machine->video_frame.palette_offsets[i] != 0U) {
                palette_zero = false;
            }
        }
        passed = passed && palette_zero;
    }
    report_test("a second cold reset clears the control, palette and offsets",
                passed, NULL);
    free(machine);
    free(rom);
}

/* Builds the eligible fixture, applies one optional mutation and composes one
 * frame. The caller owns the machine. */
static struct pcfx_machine *composed_bg0_fixture(
    void (*mutate)(struct pcfx_machine *machine))
{
    struct pcfx_machine *machine = new_machine();
    if (machine == NULL) {
        return NULL;
    }
    build_bg0_fixture(machine);
    if (mutate != NULL) {
        mutate(machine);
    }
    pcfx_video_compose_frame(machine);
    return machine;
}

/* One uniform-frame case: the fixture with an optional mutation must compose
 * one exact literal for every pixel. The literal is the oracle. */
static void check_bg0_frame(const char *name,
                            void (*mutate)(struct pcfx_machine *machine),
                            uint32_t expected)
{
    struct pcfx_machine *machine = composed_bg0_fixture(mutate);
    bool passed = machine != NULL && machine->video_frame.valid &&
                  machine->video_frame.counter == 1U &&
                  machine->video_frame.width == (uint16_t)512U &&
                  machine->video_frame.height == (uint16_t)480U &&
                  frame_pixels_equal(&machine->video_frame, expected);
    report_test(name, passed, NULL);
    free(machine);
}

/* A bounded (non-endless) 1x1 BAT: only source lines and columns 0 to 7 can
 * draw, so the layer covers exactly the top-left 16x16 output block. */
static void mutate_bg0_scrollless(struct pcfx_machine *machine)
{
    machine->king_bg0.scroll_mode = 0U;
}

/* Only pixel 0 of each 8-pixel CG row is index 1; the second halfword of the
 * row is zero, so pixel 4 stays transparent. */
static void mutate_bg0_transparent_rows(struct pcfx_machine *machine)
{
    machine->king_bg0.scroll_mode = 0U;
    for (uint32_t r = 0U; r < 8U; ++r) {
        machine->king_memory[0][0x8000U + 2U * r] = UINT16_C(0x1000);
        machine->king_memory[0][0x8000U + 2U * r + 1U] = UINT16_C(0x0000);
    }
}

/* BAT bank 0 selects palette entry 1, the same grey the baseline bank 1
 * reaches through entry 17. */
static void mutate_bg0_bank_zero(struct pcfx_machine *machine)
{
    machine->king_memory[0][0x4000] = UINT16_C(0x0000);
}

/* BAT bank 1 with entry 17 made white. */
static void mutate_bg0_bank_one_white(struct pcfx_machine *machine)
{
    machine->video_frame.palette[17] = UINT16_C(0xFF88);
}

/* Offset 1 doubles to a composed index shift of 2: bank 0, pixel 1 lands on
 * palette entry 3. */
static void mutate_bg0_offset_one(struct pcfx_machine *machine)
{
    machine->king_memory[0][0x4000] = UINT16_C(0x0000);
    machine->video_frame.palette_offsets[1] = UINT16_C(1);
    machine->video_frame.palette[3] = UINT16_C(0xFF88);
}

static void mutate_bg0_without_enable(struct pcfx_machine *machine)
{
    machine->video_frame.compositor_control = UINT16_C(0x0100);
}

static void mutate_bg0_hidden_priority(struct pcfx_machine *machine)
{
    machine->video_frame.compositor_priority[1] = UINT16_C(0x000f);
}

static void mutate_bg0_zero_king_priority(struct pcfx_machine *machine)
{
    machine->king_bg0.priority = UINT32_C(0);
}

static void mutate_bg0_program_control_off(struct pcfx_machine *machine)
{
    machine->king_program_control = UINT32_C(0);
}

static void mutate_bg0_mode_one(struct pcfx_machine *machine)
{
    machine->king_background_mode = UINT32_C(0x0001);
}

/* Mode 2 without BAT bit 3, with a microprogram that otherwise matches it, so
 * the decline is the mode requirement itself and not the microprogram scan. */
static void mutate_bg0_mode_two_without_bat_bit(struct pcfx_machine *machine)
{
    static const uint16_t microprogram[16] = {
        UINT16_C(0x0000), UINT16_C(0x0001), UINT16_C(0x0010),
        UINT16_C(0x0100), UINT16_C(0x0100), UINT16_C(0x0100),
        UINT16_C(0x0100), UINT16_C(0x0100), UINT16_C(0x0100),
        UINT16_C(0x0100), UINT16_C(0x0100), UINT16_C(0x0100),
        UINT16_C(0x0100), UINT16_C(0x0100), UINT16_C(0x0100),
        UINT16_C(0x0100)
    };
    machine->king_background_mode = UINT32_C(0x0002);
    for (unsigned i = 0U; i < 16U; ++i) {
        machine->king_bg0.microprogram[i] = microprogram[i];
    }
}

static void mutate_bg0_size_width_out_of_range(struct pcfx_machine *machine)
{
    machine->king_bg0.size = UINT32_C(0x2222);
}

static void mutate_bg0_size_main_sub_mismatch(struct pcfx_machine *machine)
{
    machine->king_bg0.size = UINT32_C(0x3344);
}

static void mutate_bg0_affine_master(struct pcfx_machine *machine)
{
    machine->king_bg0.priority |= UINT32_C(0x1000);
}

static void mutate_bg0_no_bat_fetch(struct pcfx_machine *machine)
{
    machine->king_bg0.microprogram[2] = UINT16_C(0x0100);
}

static void mutate_bg0_skewed_cg_order(struct pcfx_machine *machine)
{
    machine->king_bg0.microprogram[0] = UINT16_C(0x0009);
    machine->king_bg0.microprogram[1] = UINT16_C(0x0008);
}

static void mutate_bg0_endless_sub_base(struct pcfx_machine *machine)
{
    machine->king_bg0.sub_cg_base = UINT32_C(0x21);
}

static void mutate_bg0_mask_on(struct pcfx_machine *machine)
{
    machine->video_frame.bg0_masked = true;
}

static void mutate_bg0_mask_off(struct pcfx_machine *machine)
{
    machine->video_frame.bg0_masked = false;
}

/* Builds the eligible mode-5 fixture, applies one optional mutation and
 * composes one frame. The caller owns the machine. */
static struct pcfx_machine *composed_bg0_16m_fixture(
    void (*mutate)(struct pcfx_machine *machine))
{
    struct pcfx_machine *machine = new_machine();
    if (machine == NULL) {
        return NULL;
    }
    build_bg0_16m_fixture(machine);
    if (mutate != NULL) {
        mutate(machine);
    }
    pcfx_video_compose_frame(machine);
    return machine;
}

/* A bounded (non-endless) mode-5 bitmap: only source lines and columns 0 to 7
 * can draw, so the layer covers exactly the top-left 16x16 output block. */
static void mutate_bg0_16m_scrollless(struct pcfx_machine *machine)
{
    machine->king_bg0.scroll_mode = UINT32_C(0);
}

/* Non-endless, with source pair 0's Y bytes 0 then 0x80 so pixel 0 is
 * transparent and pixel 1 is opaque, sharing the 0x8080 U/V halfword. */
static void mutate_bg0_16m_transparent(struct pcfx_machine *machine)
{
    machine->king_bg0.scroll_mode = UINT32_C(0);
    machine->king_memory[0][0x8000] = UINT16_C(0x0080);
}

/* Non-endless, with source pair 0's Y bytes 0x40 then 0xC0 and an opaque
 * 0x8080 U/V halfword, proving the high/low Y byte order and the shared U/V. */
static void mutate_bg0_16m_pair(struct pcfx_machine *machine)
{
    machine->king_bg0.scroll_mode = UINT32_C(0);
    machine->king_memory[0][0x8000] = UINT16_C(0x40C0);
    machine->king_memory[0][0x8001] = UINT16_C(0x8080);
}

/* Mode 5 with BAT bit 3 set is out of scope and must decline. */
static void mutate_bg0_16m_with_bat_bit(struct pcfx_machine *machine)
{
    machine->king_background_mode = UINT32_C(0x000d);
}

static void mutate_bg0_16m_program_control_off(struct pcfx_machine *machine)
{
    machine->king_program_control = UINT32_C(0);
}

static void mutate_bg0_16m_without_enable(struct pcfx_machine *machine)
{
    machine->video_frame.compositor_control = UINT16_C(0x0100);
}

static void mutate_bg0_16m_hidden_priority(struct pcfx_machine *machine)
{
    machine->video_frame.compositor_priority[1] = UINT16_C(0x000f);
}

static void mutate_bg0_16m_affine_master(struct pcfx_machine *machine)
{
    machine->king_bg0.priority |= UINT32_C(0x1000);
}

static void mutate_bg0_16m_size_out_of_range(struct pcfx_machine *machine)
{
    machine->king_bg0.size = UINT32_C(0x2233);
}

static void mutate_bg0_16m_mask_on(struct pcfx_machine *machine)
{
    machine->video_frame.bg0_masked = true;
}

static void mutate_bg0_16m_mask_off(struct pcfx_machine *machine)
{
    machine->video_frame.bg0_masked = false;
}

static void mutate_bg0_16m_endless(struct pcfx_machine *machine)
{
    machine->king_bg0.scroll_mode = UINT32_C(1);
}

/* The bounded mode-5 bitmap covers exactly a 16x16 output block; everything
 * outside it is the entry-0 backdrop. */
static void test_bg0_16m_bounded_geometry(void)
{
    struct pcfx_machine *machine = composed_bg0_16m_fixture(
        mutate_bg0_16m_scrollless);
    bool passed = machine != NULL && machine->video_frame.valid;
    if (passed) {
        const struct pcfx_video_frame *frame = &machine->video_frame;
        passed = frame_pixel_at(frame, 0U, 0U) == UINT32_C(0x00808080) &&
                 frame_pixel_at(frame, 1U, 1U) == UINT32_C(0x00808080) &&
                 frame_pixel_at(frame, 15U, 15U) == UINT32_C(0x00808080) &&
                 frame_pixel_at(frame, 16U, 0U) == UINT32_C(0x00007C00) &&
                 frame_pixel_at(frame, 0U, 16U) == UINT32_C(0x00007C00);
    }
    report_test("a bounded mode-5 bitmap covers exactly a 16x16 output block",
                passed, NULL);
    free(machine);
}

/* Y 0 is transparent: source pixel 0 shows the backdrop while pixel 1, sharing
 * the same U/V halfword, stays opaque. */
static void test_bg0_16m_transparency(void)
{
    struct pcfx_machine *machine = composed_bg0_16m_fixture(
        mutate_bg0_16m_transparent);
    bool passed = machine != NULL && machine->video_frame.valid;
    if (passed) {
        const struct pcfx_video_frame *frame = &machine->video_frame;
        passed = frame_pixel_at(frame, 0U, 0U) == UINT32_C(0x00007C00) &&
                 frame_pixel_at(frame, 1U, 0U) == UINT32_C(0x00007C00) &&
                 frame_pixel_at(frame, 2U, 0U) == UINT32_C(0x00808080) &&
                 frame_pixel_at(frame, 3U, 0U) == UINT32_C(0x00808080);
    }
    report_test("mode-5 Y 0 is transparent and keeps the shared U/V", passed,
                NULL);
    free(machine);
}

/* The pair halfword packs two Y bytes: the high byte is the even pixel and the
 * low byte the odd pixel, and both share the next halfword's U/V. */
static void test_bg0_16m_pair_packing(void)
{
    struct pcfx_machine *machine = composed_bg0_16m_fixture(
        mutate_bg0_16m_pair);
    bool passed = machine != NULL && machine->video_frame.valid;
    if (passed) {
        const struct pcfx_video_frame *frame = &machine->video_frame;
        passed = frame_pixel_at(frame, 0U, 0U) == UINT32_C(0x00404040) &&
                 frame_pixel_at(frame, 2U, 0U) == UINT32_C(0x00C0C0C0) &&
                 frame_pixel_at(frame, 4U, 0U) == UINT32_C(0x00808080);
    }
    report_test("mode-5 pair packing takes Y high/low bytes and shares U/V",
                passed, NULL);
    free(machine);
}

/* Mode 5 with BAT bit 3 set is the tiled variant, which this renderer does not
 * decode; it must fall back to the backdrop. */
static void test_bg0_16m_mode_5_with_bat_bit_3_declines(void)
{
    struct pcfx_machine *machine = composed_bg0_16m_fixture(
        mutate_bg0_16m_with_bat_bit);
    bool passed = machine != NULL && machine->video_frame.valid &&
                  frame_pixels_equal(&machine->video_frame,
                                     UINT32_C(0x00007C00));
    report_test("mode 5 with BAT bit 3 set declines to the backdrop", passed,
                NULL);
    free(machine);
}

/* Every gate control flips one baseline field and returns the frame to the
 * backdrop. */
static void test_bg0_16m_gate_controls(void)
{
    const uint32_t backdrop = UINT32_C(0x00007C00);
    struct {
        const char *name;
        void (*mutate)(struct pcfx_machine *machine);
    } cases[] = {
        {"a clear KING 0x15 bit 0 declines the mode-5 branch",
         mutate_bg0_16m_program_control_off},
        {"a clear VCE BG0 enable declines the mode-5 branch",
         mutate_bg0_16m_without_enable},
        {"a 0xF VCE priority nibble hides the mode-5 branch",
         mutate_bg0_16m_hidden_priority},
        {"a KING BG0 affine master enable declines the mode-5 branch",
         mutate_bg0_16m_affine_master},
        {"a BGSize nibble of 2 declines the mode-5 branch",
         mutate_bg0_16m_size_out_of_range}
    };
    for (size_t i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        struct pcfx_machine *machine = composed_bg0_16m_fixture(cases[i].mutate);
        bool passed = machine != NULL && machine->video_frame.valid &&
                      frame_pixels_equal(&machine->video_frame, backdrop);
        report_test(cases[i].name, passed, NULL);
        free(machine);
    }
}

/* The host ablation suppresses the mode-5 branch without changing guest state,
 * and clearing it draws the layer again. */
static void test_bg0_16m_host_mask(void)
{
    struct pcfx_machine *masked = composed_bg0_16m_fixture(
        mutate_bg0_16m_mask_on);
    struct pcfx_machine *cleared = composed_bg0_16m_fixture(
        mutate_bg0_16m_mask_off);
    bool passed = masked != NULL && masked->video_frame.valid &&
                  frame_pixels_equal(&masked->video_frame,
                                     UINT32_C(0x00007C00)) &&
                  cleared != NULL && cleared->video_frame.valid &&
                  frame_pixels_equal(&cleared->video_frame,
                                     UINT32_C(0x00808080));
    report_test("the host bg0 mask suppresses the mode-5 branch alone", passed,
                NULL);
    free(cleared);
    free(masked);
}

/* Endless mode-5 scroll repeats the bitmap so the whole frame draws. */
static void test_bg0_16m_endless_repeats(void)
{
    struct pcfx_machine *machine = composed_bg0_16m_fixture(
        mutate_bg0_16m_endless);
    bool passed = machine != NULL && machine->video_frame.valid &&
                  frame_pixels_equal(&machine->video_frame,
                                     UINT32_C(0x00808080));
    report_test("an endless mode-5 bitmap repeats across the whole frame",
                passed, NULL);
    free(machine);
}

/* Two cold machines with the same mode-5 fixture compose byte-identical frame
 * state. */
static void test_bg0_16m_determinism(void)
{
    struct pcfx_machine *first = new_machine();
    struct pcfx_machine *second = new_machine();
    bool passed = first != NULL && second != NULL;
    if (passed) {
        build_bg0_16m_fixture(first);
        build_bg0_16m_fixture(second);
        pcfx_video_compose_frame(first);
        pcfx_video_compose_frame(second);
        passed = first->video_frame.valid && second->video_frame.valid &&
                 first->video_frame.counter == 1U &&
                 second->video_frame.counter == 1U &&
                 memcmp(&first->video_frame, &second->video_frame,
                        sizeof(struct pcfx_video_frame)) == 0;
    }
    report_test("two mode-5 compositions are byte-identical", passed, NULL);
    free(second);
    free(first);
}

/* The 2x mapping: source line 0 is output rows 0 and 1, source column 0 is
 * output columns 0 and 1, and an 8x8 source tile is a 16x16 output block.
 * Everything outside it is the entry-0 backdrop. */
static void test_bg0_bounded_geometry(void)
{
    struct pcfx_machine *machine = composed_bg0_fixture(mutate_bg0_scrollless);
    bool passed = machine != NULL && machine->video_frame.valid;
    if (passed) {
        const struct pcfx_video_frame *frame = &machine->video_frame;
        passed = frame_pixel_at(frame, 0U, 0U) == UINT32_C(0x00808080) &&
                 frame_pixel_at(frame, 1U, 1U) == UINT32_C(0x00808080) &&
                 frame_pixel_at(frame, 15U, 15U) == UINT32_C(0x00808080) &&
                 frame_pixel_at(frame, 16U, 0U) == UINT32_C(0x00007C00) &&
                 frame_pixel_at(frame, 0U, 16U) == UINT32_C(0x00007C00) &&
                 frame_count_not_equal(frame, UINT32_C(0x00007C00)) == 256U;
    }
    report_test("a bounded 1x1 BAT covers exactly a 16x16 output block", passed,
                NULL);
    free(machine);
}

/* Palette index 0 is transparent: pixel 0 of each row is index 1, pixel 4
 * stays the backdrop. */
static void test_bg0_transparency(void)
{
    struct pcfx_machine *machine =
        composed_bg0_fixture(mutate_bg0_transparent_rows);
    bool passed = machine != NULL && machine->video_frame.valid;
    if (passed) {
        const struct pcfx_video_frame *frame = &machine->video_frame;
        passed = frame_pixel_at(frame, 0U, 0U) == UINT32_C(0x00808080) &&
                 frame_pixel_at(frame, 1U, 0U) == UINT32_C(0x00808080) &&
                 frame_pixel_at(frame, 2U, 0U) == UINT32_C(0x00007C00) &&
                 frame_pixel_at(frame, 8U, 0U) == UINT32_C(0x00007C00) &&
                 frame_pixel_at(frame, 15U, 0U) == UINT32_C(0x00007C00);
    }
    report_test("BG0 pixel index 0 is transparent and shows the backdrop", passed,
                NULL);
    free(machine);
}

/* Sets a non-endless 2x2 BAT: row 0 holds bank 1 tile 0 (index 1, grey) then
 * tile 1 (index 2, white); row 1 is written by the YScroll case. */
static void build_bg0_scroll_fixture(struct pcfx_machine *machine)
{
    build_bg0_fixture(machine);
    machine->king_bg0.size = UINT32_C(0x4444);
    machine->king_bg0.scroll_mode = UINT32_C(0);
    machine->king_memory[0][0x4000] = UINT16_C(0x1000);
    machine->king_memory[0][0x4001] = UINT16_C(0x1001);
    machine->video_frame.palette[17] = UINT16_C(0x8088);
    machine->video_frame.palette[18] = UINT16_C(0xFF88);
    for (uint32_t i = 0U; i < 16U; ++i) {
        machine->king_memory[0][0x8000U + i] = UINT16_C(0x1111);
        machine->king_memory[0][0x8010U + i] = UINT16_C(0x2222);
    }
}

/* XScroll and YScroll shift the source window; a non-endless tile past the BAT
 * is transparent and shows the backdrop. */
static void test_bg0_scroll_window(void)
{
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL;
    if (passed) {
        build_bg0_scroll_fixture(machine);
        pcfx_video_compose_frame(machine);
        passed = machine->video_frame.valid &&
                 frame_pixel_at(&machine->video_frame, 0U, 0U) ==
                     UINT32_C(0x00808080) &&
                 frame_pixel_at(&machine->video_frame, 16U, 0U) ==
                     UINT32_C(0x00FFFFFF) &&
                 frame_pixel_at(&machine->video_frame, 32U, 0U) ==
                     UINT32_C(0x00007C00);
    }
    report_test("x scroll 0 maps tile 0 to columns 0-15 and tile 1 to 16-31",
                passed, NULL);
    if (passed) {
        machine->king_bg0.x_scroll = UINT32_C(8);
        pcfx_video_compose_frame(machine);
        passed = frame_pixel_at(&machine->video_frame, 0U, 0U) ==
                     UINT32_C(0x00FFFFFF) &&
                 frame_pixel_at(&machine->video_frame, 16U, 0U) ==
                     UINT32_C(0x00007C00);
    }
    report_test("x scroll 8 starts the window at tile 1", passed, NULL);
    if (passed) {
        machine->king_bg0.x_scroll = UINT32_C(0);
        machine->king_bg0.y_scroll = UINT32_C(8);
        machine->king_memory[0][0x4002] = UINT16_C(0x1001);
        machine->king_memory[0][0x4003] = UINT16_C(0x1001);
        pcfx_video_compose_frame(machine);
        passed = frame_pixel_at(&machine->video_frame, 0U, 0U) ==
                     UINT32_C(0x00FFFFFF) &&
                 frame_pixel_at(&machine->video_frame, 0U, 15U) ==
                     UINT32_C(0x00FFFFFF) &&
                 frame_pixel_at(&machine->video_frame, 0U, 16U) ==
                     UINT32_C(0x00007C00);
    }
    report_test("y scroll 8 selects the second BAT row and stops at row 16",
                passed, NULL);
    free(machine);
}

/* Every gate control flips one baseline field and returns the frame to the
 * backdrop. */
static void test_bg0_gate_controls(void)
{
    check_bg0_frame("a clear VCE BG0 enable leaves only the backdrop",
                    mutate_bg0_without_enable, UINT32_C(0x00007C00));
    check_bg0_frame("a 0xF VCE priority nibble hides BG0",
                    mutate_bg0_hidden_priority, UINT32_C(0x00007C00));
    check_bg0_frame("a zero KING 0x12 BG0 priority is never drawn",
                    mutate_bg0_zero_king_priority, UINT32_C(0x00007C00));
    check_bg0_frame("a clear KING 0x15 bit 0 stops the microprogram",
                    mutate_bg0_program_control_off, UINT32_C(0x00007C00));
    check_bg0_frame("mode 1 declines to the backdrop", mutate_bg0_mode_one,
                    UINT32_C(0x00007C00));
    check_bg0_frame("mode 2 without BAT bit 3 declines to the backdrop",
                    mutate_bg0_mode_two_without_bat_bit,
                    UINT32_C(0x00007C00));
    check_bg0_frame("a BGSize width nibble of 2 is out of range",
                    mutate_bg0_size_width_out_of_range,
                    UINT32_C(0x00007C00));
    check_bg0_frame("BGSize main not equal to sub declines",
                    mutate_bg0_size_main_sub_mismatch, UINT32_C(0x00007C00));
    check_bg0_frame("the affine master enable declines",
                    mutate_bg0_affine_master, UINT32_C(0x00007C00));
    check_bg0_frame("a microprogram with no BAT fetch declines",
                    mutate_bg0_no_bat_fetch, UINT32_C(0x00007C00));
    check_bg0_frame("a skewed CG fetch order declines",
                    mutate_bg0_skewed_cg_order, UINT32_C(0x00007C00));
    check_bg0_frame("an endless sub-base mismatch declines",
                    mutate_bg0_endless_sub_base, UINT32_C(0x00007C00));
}

/* The BAT high nibble selects the palette bank; the VCE 0x05 offset shifts the
 * composed index. */
static void test_bg0_palette_bank_and_offset(void)
{
    check_bg0_frame("BAT bank 0 selects palette entry 1",
                    mutate_bg0_bank_zero, UINT32_C(0x00808080));
    check_bg0_frame("BAT bank 1 selects palette entry 17",
                    mutate_bg0_bank_one_white, UINT32_C(0x00FFFFFF));
    check_bg0_frame("a zero palette offset uses palette entry 1",
                    mutate_bg0_bank_zero, UINT32_C(0x00808080));
    check_bg0_frame("palette offset 1 shifts the composed index to entry 3",
                    mutate_bg0_offset_one, UINT32_C(0x00FFFFFF));
}

/* The host ablation is composition-only: it changes no machine state, and the
 * same fixture draws again when it is clear. */
static void test_bg0_host_mask(void)
{
    check_bg0_frame("the host bg0 mask composes only the entry-0 backdrop",
                    mutate_bg0_mask_on, UINT32_C(0x00007C00));
    check_bg0_frame("clearing the host bg0 mask composes the layer",
                    mutate_bg0_mask_off, UINT32_C(0x00808080));
}

/* One authored conversion fixture. The literal expected pixel is the oracle;
 * the implementation is never asked to derive it. */
static void test_conversion_fixture(const char *name,
                                    uint16_t entry,
                                    uint32_t expected)
{
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL;
    if (passed) {
        machine->video_frame.palette[0] = entry;
        machine->video_frame.compositor_control = UINT16_C(0x0100);
        pcfx_video_compose_frame(machine);
        passed = machine->video_frame.valid &&
                 machine->video_frame.counter == 1U &&
                 machine->video_frame.width == (uint16_t)512U &&
                 machine->video_frame.height == (uint16_t)480U &&
                 frame_pixels_equal(&machine->video_frame, expected);
    }
    report_test(name, passed, NULL);
    free(machine);
}

/* Ten literal Y8U4V4 -> 0x00RRGGBB fixtures from the pinned reference. */
static void test_conversion_fixtures(void)
{
    test_conversion_fixture("entry 0x0000 converts to 0x00007C00", 0x0000U,
                            UINT32_C(0x00007C00));
    test_conversion_fixture("entry 0x0088 converts to 0x00000000", 0x0088U,
                            UINT32_C(0x00000000));
    test_conversion_fixture("entry 0x8088 converts to 0x00808080", 0x8088U,
                            UINT32_C(0x00808080));
    test_conversion_fixture("entry 0xFF88 converts to 0x00FFFFFF", 0xFF88U,
                            UINT32_C(0x00FFFFFF));
    test_conversion_fixture("entry 0x80A8 converts to 0x008074C1", 0x80A8U,
                            UINT32_C(0x008074C1));
    test_conversion_fixture("entry 0x80C8 converts to 0x008067FF", 0x80C8U,
                            UINT32_C(0x008067FF));
    test_conversion_fixture("entry 0x8008 converts to 0x0080B200", 0x8008U,
                            UINT32_C(0x0080B200));
    test_conversion_fixture("entry 0x8018 converts to 0x0080AC00", 0x8018U,
                            UINT32_C(0x0080AC00));
    test_conversion_fixture("entry 0xFFFF converts to 0x00FF92FF", 0xFFFFU,
                            UINT32_C(0x00FF92FF));
    test_conversion_fixture("entry 0x1234 converts to 0x00005600", 0x1234U,
                            UINT32_C(0x00005600));
}

static void test_backdrop_zero_palette_is_not_black(void)
{
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL;
    if (passed) {
        /* Entry 0 stays 0x0000 from the cold reset. */
        machine->video_frame.compositor_control = UINT16_C(0x0100);
        pcfx_video_compose_frame(machine);
        passed = machine->video_frame.valid &&
                 frame_pixels_equal(&machine->video_frame,
                                    UINT32_C(0x00007C00));
    }
    report_test("a layer over an unwritten palette is 0x00007C00, not black",
                passed, NULL);
    free(machine);
}

static void test_backdrop_uses_entry_zero_not_entry_one(void)
{
    static const struct authored_write writes[] = {
        {UINT32_C(0x0300), UINT16_C(0x0001)},
        {UINT32_C(0x0304), UINT16_C(0x0000)},
        {UINT32_C(0x0300), UINT16_C(0x0002)},
        {UINT32_C(0x0304), UINT16_C(0x8088)}, /* entry 0 */
        {UINT32_C(0x0304), UINT16_C(0x80A8)}, /* entry 1 */
        {UINT32_C(0x0300), UINT16_C(0x0000)},
        {UINT32_C(0x0304), UINT16_C(0x0100)}  /* layer bit */
    };
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = rom != NULL && machine != NULL &&
                  build_writes(rom, writes,
                               sizeof(writes) / sizeof(writes[0])) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        machine->video_frame.enabled = true;
        (void)run_until_valid(machine, ONE_WRAP_BUDGET);
        passed = machine->video_frame.valid &&
                 machine->video_frame.counter == 1U &&
                 frame_pixels_equal(&machine->video_frame,
                                    UINT32_C(0x00808080));
    }
    report_test("the backdrop is entry 0, not the distinct entry 1", passed,
                NULL);
    free(machine);
    free(rom);
}

static void test_video_disabled_composes_black(void)
{
    struct pcfx_machine *machine = new_machine();
    bool passed = machine != NULL;
    if (passed) {
        machine->video_frame.palette[0] = UINT16_C(0x8088);
        pcfx_video_compose_frame(machine);
        passed = machine->video_frame.valid &&
                 frame_pixels_are_zero(&machine->video_frame);
    }
    report_test("no layer bit composes 0x00000000 with a non-zero palette",
                passed, NULL);
    free(machine);
}

static void test_two_run_determinism(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *first = new_machine();
    struct pcfx_machine *second = new_machine();
    bool passed = rom != NULL && first != NULL && second != NULL &&
                  build_loop(rom) &&
                  pcfx_machine_reset(first, rom, PCFX_ROM_SIZE) &&
                  pcfx_machine_reset(second, rom, PCFX_ROM_SIZE);
    if (passed) {
        unsigned used;
        /* Both machines get the same direct BG0 state, so the whole-frame
         * comparison covers the composed layer's pixels too. */
        build_bg0_fixture(first);
        build_bg0_fixture(second);
        first->video_frame.enabled = true;
        second->video_frame.enabled = true;
        used = run_until_wrap(first, ONE_WRAP_BUDGET);
        passed = used != 0U && step_n(second, used);
        /* Non-vacuity first: both runs must have composed a frame. */
        passed = passed && first->video_frame.valid &&
                 second->video_frame.valid &&
                 first->video_frame.counter >= 1U &&
                 second->video_frame.counter >= 1U &&
                 first->video_frame.counter == second->video_frame.counter &&
                 first->video_frame.width == second->video_frame.width &&
                 first->video_frame.height == second->video_frame.height &&
                 memcmp(&first->video_frame, &second->video_frame,
                        sizeof(struct pcfx_video_frame)) == 0;
    }
    report_test("two cold runs compose byte-identical frame state", passed,
                NULL);
    free(second);
    free(first);
    free(rom);
}

static void test_frame_comparison_is_live(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct pcfx_video_frame *copy =
        (struct pcfx_video_frame *)malloc(sizeof(struct pcfx_video_frame));
    bool passed = rom != NULL && machine != NULL && copy != NULL &&
                  build_loop(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        machine->video_frame.enabled = true;
        (void)run_until_wrap(machine, ONE_WRAP_BUDGET);
        passed = machine->video_frame.valid;
        if (passed) {
            unsigned char *bytes = (unsigned char *)copy;
            memcpy(copy, &machine->video_frame,
                   sizeof(struct pcfx_video_frame));
            /* The byte comparison must be able to tell a mutated copy apart. */
            bytes[0] = (unsigned char)(bytes[0] ^ 0xffU);
            passed = memcmp(copy, &machine->video_frame,
                            sizeof(struct pcfx_video_frame)) != 0;
        }
    }
    report_test("a one-byte frame mutation is detected, so the compare is live",
                passed, NULL);
    free(copy);
    free(machine);
    free(rom);
}

/* Three real composed frames: the pair spanning a palette change is unstable,
 * the settled pair is stable at the known frame 3, and a one-pixel change to
 * the settled frame flips the predicate back. The exact counters and pixel
 * words keep an all-true predicate from passing. */
static void test_stable_frame_predicate_settles_and_changes(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    uint32_t *a = new_pixels();
    uint32_t *b = new_pixels();
    uint32_t *c = new_pixels();
    uint32_t *mutated = new_pixels();
    struct pcfx_video_frame_view view;
    bool settled = false;
    bool flipped = false;
    bool passed = rom != NULL && machine != NULL && a != NULL && b != NULL &&
                  c != NULL && mutated != NULL && build_loop(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        machine->video_frame.enabled = true;
        machine->video_frame.compositor_control = UINT16_C(0x0100);
        passed = run_until_counter(machine, 1U, ONE_WRAP_BUDGET) != 0U &&
                 pcfx_machine_capture_frame(machine, a,
                                            PCFX_VIDEO_FRAME_MAX_PIXELS,
                                            &view) &&
                 view.counter == 1U && a[0] == UINT32_C(0x00007C00);
        machine->video_frame.palette[0] = UINT16_C(0x8088);
        passed = passed &&
                 run_until_counter(machine, 2U, TWO_WRAP_BUDGET) != 0U &&
                 pcfx_machine_capture_frame(machine, b,
                                            PCFX_VIDEO_FRAME_MAX_PIXELS,
                                            &view) &&
                 view.counter == 2U && b[0] == UINT32_C(0x00808080) &&
                 !pcfx_video_frame_stable(a, b, view.pixel_count);
        settled = passed &&
                  run_until_counter(machine, 3U, TWO_WRAP_BUDGET) != 0U &&
                  pcfx_machine_capture_frame(machine, c,
                                             PCFX_VIDEO_FRAME_MAX_PIXELS,
                                             &view) &&
                  view.counter == 3U && c[0] == UINT32_C(0x00808080) &&
                  pcfx_video_frame_stable(b, c, view.pixel_count);
        if (settled) {
            memcpy(mutated, c, view.pixel_count * sizeof(*mutated));
            mutated[12345] ^= UINT32_C(1);
            flipped = !pcfx_video_frame_stable(c, mutated, view.pixel_count);
            mutated[12345] ^= UINT32_C(1);
            /* The final word too, so a predicate that ignores trailing pixels
             * cannot pass on the interior mutation alone. */
            mutated[view.pixel_count - 1U] ^= UINT32_C(1);
            flipped = flipped &&
                      !pcfx_video_frame_stable(c, mutated, view.pixel_count);
        }
    }
    report_test("the stable predicate flips unstable to stable at frame 3",
                settled, NULL);
    report_test("a one-pixel change to the settled frame flips the predicate back",
                flipped, NULL);
    free(mutated);
    free(c);
    free(b);
    free(a);
    free(machine);
    free(rom);
}

/* Four authored words per buffer, allocated exactly, so the sanitized build
 * catches any read past pixel_count. Pins equality, one changed word, both null
 * pointers and the trivially stable zero count. */
static void test_stable_frame_predicate_contract(void)
{
    uint32_t *left = (uint32_t *)malloc(4U * sizeof(uint32_t));
    uint32_t *right = (uint32_t *)malloc(4U * sizeof(uint32_t));
    bool passed = left != NULL && right != NULL;
    if (passed) {
        static const uint32_t words[4] = {
            UINT32_C(0x00007C00), UINT32_C(0x00808080),
            UINT32_C(0x00FFFFFF), UINT32_C(0x00000000)
        };
        for (size_t i = 0U; i < 4U; ++i) {
            left[i] = words[i];
            right[i] = words[i];
        }
        passed = pcfx_video_frame_stable(left, right, 4U);
        /* Flip each of the four words in turn: a prefix-only or off-by-one tail
         * loop is caught at every position, including the final word. */
        for (size_t i = 0U; i < 4U; ++i) {
            right[i] ^= UINT32_C(1);
            passed = passed && !pcfx_video_frame_stable(left, right, 4U);
            right[i] ^= UINT32_C(1);
        }
        passed = passed && !pcfx_video_frame_stable(NULL, right, 4U) &&
                 !pcfx_video_frame_stable(left, NULL, 4U);
        /* Zero count is trivially stable: assert it while every word still
         * differs, so an implementation that compares any word regardless of
         * the count cannot pass. */
        for (size_t i = 0U; i < 4U; ++i) {
            right[i] ^= UINT32_C(0xffffffff);
        }
        passed = passed && pcfx_video_frame_stable(left, right, 0U);
        for (size_t i = 0U; i < 4U; ++i) {
            right[i] ^= UINT32_C(0xffffffff);
        }
    }
    report_test("the stable predicate rejects null and reads exactly the given count",
                passed, NULL);
    free(right);
    free(left);
}

static void test_counter_liveness(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = rom != NULL && machine != NULL && build_loop(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        uint64_t before;
        machine->video_frame.enabled = true;
        passed = run_until_wrap(machine, ONE_WRAP_BUDGET) != 0U &&
                 machine->video_frame.valid;
        before = machine->video_frame.counter;
        passed = passed && before >= 1U &&
                 run_until_wrap(machine, TWO_WRAP_BUDGET) != 0U &&
                 machine->video_frame.counter == before + 1U;
    }
    report_test("one more frame boundary advances the counter by exactly one",
                passed, NULL);
    free(machine);
    free(rom);
}

static void test_enabled_seam_is_guest_invisible(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *baseline = new_machine();
    struct pcfx_machine *enabled = new_machine();
    bool passed = rom != NULL && baseline != NULL && enabled != NULL &&
                  build_guest_program(rom) &&
                  pcfx_machine_reset(baseline, rom, PCFX_ROM_SIZE) &&
                  pcfx_machine_reset(enabled, rom, PCFX_ROM_SIZE);
    if (passed) {
        unsigned used;
        enabled->video_frame.enabled = true;
        used = run_until_wrap(enabled, ONE_WRAP_BUDGET);
        passed = used != 0U && step_n(baseline, used);
        /* The enabled run must have composed a frame, or the test is vacuous. */
        passed = passed && enabled->video_frame.valid &&
                 enabled->video_frame.counter >= 1U &&
                 guest_state_matches(baseline, enabled);
    }
    report_test("enabling the seam leaves guest-visible state identical",
                passed, NULL);
    free(enabled);
    free(baseline);
    free(rom);
}

static void test_disabled_seam_never_validates(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    bool passed = rom != NULL && machine != NULL && build_loop(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        /* Observation enabled, frame not: the boundary is crossed but the seam
         * must never publish a frame. */
        machine->video_observation.enabled = true;
        passed = run_until_wrap(machine, ONE_WRAP_BUDGET) != 0U &&
                 !machine->video_frame.valid &&
                 machine->video_frame.counter == 0U &&
                 frame_is_clear(&machine->video_frame);
    }
    report_test("a seam left disabled never validates across a frame boundary",
                passed, NULL);
    free(machine);
    free(rom);
}

static void test_capture_without_frame_refuses(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    uint32_t *pixels = new_pixels();
    struct pcfx_video_frame_view view;
    fill_view(&view);
    bool passed = rom != NULL && machine != NULL && pixels != NULL &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        machine->video_frame.enabled = true;
        fill_pixels(pixels);
        fill_view(&view);
        passed = !pcfx_machine_capture_frame(machine, pixels,
                                             PCFX_VIDEO_FRAME_MAX_PIXELS,
                                             &view) &&
                 pixels_unchanged(pixels) && view_unchanged(&view);
    }
    report_test("a capture without a completed frame refuses and writes nothing",
                passed, NULL);
    free(pixels);
    free(machine);
    free(rom);
}

static void test_capture_copies_the_frame(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    uint32_t *pixels = new_pixels();
    struct pcfx_video_frame_view view;
    bool passed = rom != NULL && machine != NULL && pixels != NULL &&
                  build_loop(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        machine->video_frame.enabled = true;
        (void)run_until_valid(machine, ONE_WRAP_BUDGET);
        passed = machine->video_frame.valid &&
                 pcfx_machine_capture_frame(machine, pixels,
                                            PCFX_VIDEO_FRAME_MAX_PIXELS,
                                            &view) &&
                 view.width == (size_t)PCFX_VIDEO_FRAME_MAX_WIDTH &&
                 view.height == (size_t)PCFX_VIDEO_FRAME_MAX_HEIGHT &&
                 view.pixel_count ==
                     (size_t)PCFX_VIDEO_FRAME_MAX_PIXELS &&
                 view.counter == machine->video_frame.counter &&
                 memcmp(pixels, machine->video_frame.pixels,
                        sizeof(machine->video_frame.pixels)) == 0;
    }
    report_test("a composed frame copies out with its view and every pixel",
                passed, NULL);
    free(pixels);
    free(machine);
    free(rom);
}

static void test_capture_changes_no_byte(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    struct pcfx_machine *snapshot =
        (struct pcfx_machine *)malloc(sizeof(struct pcfx_machine));
    uint32_t *pixels = new_pixels();
    struct pcfx_video_frame_view view;
    bool passed = rom != NULL && machine != NULL && snapshot != NULL &&
                  pixels != NULL && build_loop(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        machine->video_frame.enabled = true;
        (void)run_until_valid(machine, ONE_WRAP_BUDGET);
        memcpy(snapshot, machine, sizeof(*machine));
        passed = machine->video_frame.valid &&
                 pcfx_machine_capture_frame(machine, pixels,
                                            PCFX_VIDEO_FRAME_MAX_PIXELS,
                                            &view) &&
                 memcmp(snapshot, machine, sizeof(*machine)) == 0;
        /* Liveness: one more frame boundary makes the same comparison differ. */
        passed = passed && run_until_wrap(machine, TWO_WRAP_BUDGET) != 0U &&
                 memcmp(snapshot, machine, sizeof(*machine)) != 0;
    }
    report_test("a capture changes no byte of the machine, and the compare is live",
                passed, NULL);
    free(pixels);
    free(snapshot);
    free(machine);
    free(rom);
}

static void test_capture_does_not_consume_the_frame(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    uint32_t *first_pixels = new_pixels();
    uint32_t *second_pixels = new_pixels();
    struct pcfx_video_frame_view first_view;
    struct pcfx_video_frame_view second_view;
    bool passed = rom != NULL && machine != NULL && first_pixels != NULL &&
                  second_pixels != NULL && build_loop(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        machine->video_frame.enabled = true;
        (void)run_until_valid(machine, ONE_WRAP_BUDGET);
        passed = machine->video_frame.valid &&
                 pcfx_machine_capture_frame(machine, first_pixels,
                                            PCFX_VIDEO_FRAME_MAX_PIXELS,
                                            &first_view) &&
                 pcfx_machine_capture_frame(machine, second_pixels,
                                            PCFX_VIDEO_FRAME_MAX_PIXELS,
                                            &second_view) &&
                 memcmp(&first_view, &second_view, sizeof(first_view)) == 0 &&
                 memcmp(first_pixels, second_pixels,
                        sizeof(machine->video_frame.pixels)) == 0;
    }
    report_test("two consecutive captures return the same counter and pixels",
                passed, NULL);
    free(second_pixels);
    free(first_pixels);
    free(machine);
    free(rom);
}

static void test_disabled_seam_refuses_capture(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    uint32_t *pixels = new_pixels();
    struct pcfx_video_frame_view view;
    bool passed = rom != NULL && machine != NULL && pixels != NULL &&
                  build_loop(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        machine->video_frame.enabled = true;
        (void)run_until_valid(machine, ONE_WRAP_BUDGET);
        machine->video_frame.enabled = false;
        fill_pixels(pixels);
        fill_view(&view);
        passed = machine->video_frame.valid &&
                 !pcfx_machine_capture_frame(machine, pixels,
                                             PCFX_VIDEO_FRAME_MAX_PIXELS,
                                             &view) &&
                 pixels_unchanged(pixels) && view_unchanged(&view);
    }
    report_test("a seam disabled after composition refuses and writes nothing",
                passed, NULL);
    free(pixels);
    free(machine);
    free(rom);
}

static void test_null_arguments_refuse_capture(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    uint32_t *pixels = new_pixels();
    struct pcfx_video_frame_view view;
    bool passed = rom != NULL && machine != NULL && pixels != NULL &&
                  build_loop(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        machine->video_frame.enabled = true;
        (void)run_until_valid(machine, ONE_WRAP_BUDGET);
        fill_pixels(pixels);
        fill_view(&view);
        passed = machine->video_frame.valid &&
                 !pcfx_machine_capture_frame(NULL, pixels,
                                             PCFX_VIDEO_FRAME_MAX_PIXELS,
                                             &view) &&
                 !pcfx_machine_capture_frame(machine, NULL,
                                             PCFX_VIDEO_FRAME_MAX_PIXELS,
                                             &view) &&
                 !pcfx_machine_capture_frame(machine, pixels,
                                             PCFX_VIDEO_FRAME_MAX_PIXELS,
                                             NULL) &&
                 pixels_unchanged(pixels) && view_unchanged(&view);
    }
    report_test("a null machine, pixels or view refuses and writes nothing",
                passed, NULL);
    free(pixels);
    free(machine);
    free(rom);
}

static void test_short_capacity_refuses_capture(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    uint32_t *pixels = new_pixels();
    struct pcfx_video_frame_view view;
    bool passed = rom != NULL && machine != NULL && pixels != NULL &&
                  build_loop(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        machine->video_frame.enabled = true;
        (void)run_until_valid(machine, ONE_WRAP_BUDGET);
        fill_pixels(pixels);
        fill_view(&view);
        passed = machine->video_frame.valid &&
                 !pcfx_machine_capture_frame(machine, pixels, 0U, &view) &&
                 pixels_unchanged(pixels) && view_unchanged(&view);
        fill_pixels(pixels);
        fill_view(&view);
        passed = passed &&
                 !pcfx_machine_capture_frame(
                     machine, pixels,
                     (size_t)PCFX_VIDEO_FRAME_MAX_PIXELS - 1U, &view) &&
                 pixels_unchanged(pixels) && view_unchanged(&view);
        passed = passed &&
                 pcfx_machine_capture_frame(
                     machine, pixels,
                     (size_t)PCFX_VIDEO_FRAME_MAX_PIXELS, &view) &&
                 view.pixel_count ==
                     (size_t)PCFX_VIDEO_FRAME_MAX_PIXELS;
    }
    report_test("capacity 0 and one short refuse, the exact capacity succeeds",
                passed, NULL);
    free(pixels);
    free(machine);
    free(rom);
}

static void test_post_second_reset_refuses_capture(void)
{
    uint8_t *rom = new_rom();
    struct pcfx_machine *machine = new_machine();
    uint32_t *pixels = new_pixels();
    struct pcfx_video_frame_view view;
    bool passed = rom != NULL && machine != NULL && pixels != NULL &&
                  build_loop(rom) &&
                  pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
    if (passed) {
        machine->video_frame.enabled = true;
        (void)run_until_valid(machine, ONE_WRAP_BUDGET);
        passed = machine->video_frame.valid &&
                 pcfx_machine_reset(machine, rom, PCFX_ROM_SIZE);
        fill_pixels(pixels);
        fill_view(&view);
        passed = passed &&
                 !pcfx_machine_capture_frame(machine, pixels,
                                             PCFX_VIDEO_FRAME_MAX_PIXELS,
                                             &view) &&
                 pixels_unchanged(pixels) && view_unchanged(&view);
    }
    report_test("a second cold reset refuses capture and leaves the output untouched",
                passed, NULL);
    free(pixels);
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
    test_first_wrap_composes_backdrop();
    test_second_wrap_advances_counter();
    test_second_reset_clears_frame();
    test_palette_and_compositor_stay_zero();
    test_encoder_picture_mode_retains_all_bits();
    test_palette_offset_masks_to_nine_bits();
    test_palette_write_wraps_from_511_to_zero();
    test_palette_auto_increment_from_cold_reset();
    test_palette_offsets_keep_full_and_masked_bits();
    test_discarded_writes_kept_and_unkept();
    test_bg0_retention_path();
    test_bg0_masks_are_exact();
    test_vce_priority_masks_are_exact();
    test_microprogram_increment_wraps_from_15_to_0();
    test_microprogram_every_entry_and_high_half_no_op();
    test_bg0_registers_are_not_guest_readable();
    test_previously_readable_king_registers_still_read();
    test_second_reset_clears_bg0_state();
    test_bg0_retention_ignores_host_flags();
    test_bg0_draws_end_to_end();
    test_bg0_16m_draws_end_to_end();
    test_bg0_16m_bounded_geometry();
    test_bg0_16m_transparency();
    test_bg0_16m_pair_packing();
    test_bg0_16m_mode_5_with_bat_bit_3_declines();
    test_bg0_16m_gate_controls();
    test_bg0_16m_host_mask();
    test_bg0_16m_endless_repeats();
    test_bg0_16m_determinism();
    test_bg0_bounded_geometry();
    test_bg0_transparency();
    test_bg0_scroll_window();
    test_bg0_palette_bank_and_offset();
    test_bg0_gate_controls();
    test_bg0_host_mask();
    test_refused_encoder_selects_stop_the_guest();
    test_vce_decode_accessors();
    test_vce_frame_lines_accessor();
    test_second_reset_clears_vce_state();
    test_conversion_fixtures();
    test_backdrop_zero_palette_is_not_black();
    test_backdrop_uses_entry_zero_not_entry_one();
    test_video_disabled_composes_black();
    test_two_run_determinism();
    test_frame_comparison_is_live();
    test_stable_frame_predicate_settles_and_changes();
    test_stable_frame_predicate_contract();
    test_counter_liveness();
    test_enabled_seam_is_guest_invisible();
    test_disabled_seam_never_validates();
    test_capture_without_frame_refuses();
    test_capture_copies_the_frame();
    test_capture_changes_no_byte();
    test_capture_does_not_consume_the_frame();
    test_disabled_seam_refuses_capture();
    test_null_arguments_refuse_capture();
    test_short_capacity_refuses_capture();
    test_post_second_reset_refuses_capture();
    if (!quiet) {
        printf("1..%u\n", test_number);
    }
    /* A run that checked nothing has not passed. */
    return failures == 0 && test_number != 0U ? EXIT_SUCCESS
                                             : EXIT_FAILURE;
}
