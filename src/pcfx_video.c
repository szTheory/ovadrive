/* The raster, the two video display controllers and the video encoder
 * registers. Times are master clock ticks. */
#include "pcfx_video.h"

#include <string.h>

/* Video controller control bit 3 and status bit 5: vertical blank. */
#define PCFX_VDC_BLANK_ENABLE UINT16_C(0x0008)
#define PCFX_VDC_BLANK_STATUS UINT8_C(0x20)
/* The other control interrupt enables, which stay refused. */
#define PCFX_VDC_REFUSED_ENABLES UINT16_C(0x0007)
/* Transfer control bits 0 and 4, and status bit 3: sprite table transfer. */
#define PCFX_VDC_TABLE_ENABLE UINT16_C(0x0001)
#define PCFX_VDC_TABLE_REPEAT UINT16_C(0x0010)
#define PCFX_VDC_TABLE_STATUS UINT8_C(0x08)
/* Transfer control bits 1 to 3, and status bit 4: video memory copy. */
#define PCFX_VDC_COPY_ENABLE UINT16_C(0x0002)
#define PCFX_VDC_SOURCE_DOWN UINT16_C(0x0004)
#define PCFX_VDC_DESTINATION_DOWN UINT16_C(0x0008)
#define PCFX_VDC_COPY_STATUS UINT8_C(0x10)
/* Status bit 6, live: a data write is held. */
#define PCFX_VDC_BUSY_STATUS UINT8_C(0x40)
/* Control bits 6 and 7: sprites and background shown. */
#define PCFX_VDC_DISPLAY_BITS UINT16_C(0x00c0)
/* Video clocks a copied halfword takes. */
#define PCFX_VDC_COPY_CLOCKS UINT32_C(4)
/* Every latched status bit: the interrupt line is up while one is set. */
#define PCFX_VDC_LATCHED_STATUS UINT8_C(0x38)
/* Video clocks one sprite table transfer takes. */
#define PCFX_VDC_TABLE_CLOCKS UINT32_C(1024)
/* Encoder picture mode bits 8 and 9: the VCE composes VDC background and
 * sprites. Bits 10 to 13: KING backgrounds 0 to 3. Bit 14: RAINBOW. */
#define PCFX_VCE_VDC_BG_ENABLE UINT32_C(0x00000100)
#define PCFX_VCE_VDC_SPR_ENABLE UINT32_C(0x00000200)
#define PCFX_VCE_BG0_ENABLE UINT32_C(0x00000400)
#define PCFX_VCE_RAINBOW_ENABLE UINT32_C(0x00004000)
/* Encoder layer-priority registers, masked as the pinned reference masks them:
 * 0x08 keeps bits 0, 1, 2, 4, 5, 6, 7, 8, 9 and 10 (0x0777) and 0x09 keeps
 * every fourth bit (0x7777). */
#define PCFX_VCE_PRIORITY0_MASK UINT32_C(0x00000777)
#define PCFX_VCE_PRIORITY1_MASK UINT32_C(0x00007777)
/* Halfwords scanned at each retained KING BG BAT/CG base: derived evidence of
 * layer content, not pixel fidelity. */
#define PCFX_OBSERVE_BG_WINDOW UINT32_C(1024)
/* Fixed-point scale and per-channel coefficients for the reference-derived
 * Y8U4V4 conversion, in units of 1/65536. Each product pair stays under 30
 * million, so int32_t cannot overflow. */
#define PCFX_YUV_SCALE INT32_C(65536)
#define PCFX_YUV_R_U INT32_C(-3)
#define PCFX_YUV_R_V INT32_C(74700)
#define PCFX_YUV_G_U INT32_C(-25861)
#define PCFX_YUV_G_V INT32_C(-38044)
#define PCFX_YUV_B_U INT32_C(133169)
#define PCFX_YUV_B_V INT32_C(-32)

/* Steps the raster line by line to the clock under the current mode. Mode bit
 * 0 sets the frame length at each step; bit 1 is sampled when the line wraps,
 * and the field alternates only between two interlaced frames. */
static void advance_video(struct pcfx_video_raster *raster, uint64_t clock)
{
    while (clock >= raster->line_start + PCFX_LINE_CLOCKS) {
        uint32_t frame_lines =
            PCFX_FRAME_LINES - (uint32_t)(raster->mode & 1U);
        raster->line_start += PCFX_LINE_CLOCKS;
        raster->line = (uint16_t)((raster->line + 1U) % frame_lines);
        if (raster->line == 0U) {
            bool was_interlaced = raster->interlaced;
            raster->interlaced = (raster->mode & 2U) != 0U;
            if (!raster->interlaced) {
                raster->field_is_odd = false;
            } else if (was_interlaced) {
                raster->field_is_odd = !raster->field_is_odd;
            }
        }
    }
}

uint16_t pcfx_video_status(struct pcfx_video_raster *raster, uint64_t clock)
{
    uint32_t line;
    uint64_t tick;
    uint16_t status;

    advance_video(raster, clock);
    line = raster->line;
    tick = clock - raster->line_start;
    status = (uint16_t)(line << 5);
    if (raster->field_is_odd) {
        status |= UINT16_C(0x4000);
    }
    if (line >= PCFX_ACTIVE_FIRST_LINE && line <= PCFX_ACTIVE_LAST_LINE &&
        tick >= PCFX_ACTIVE_FIRST_TICK && tick <= PCFX_ACTIVE_LAST_TICK) {
        status |= UINT16_C(0x8000);
    }
    return status;
}

/* The raster line on which a controller's vertical blank begins: the first
 * line after its display window, which starts after the sync and start
 * spans. A window that runs past the frame ends at line 0 of the next one.
 * Returns the frame length when the window never opens. */
static uint32_t vdc_blank_line(const struct pcfx_vdc *vdc,
                               uint32_t frame_lines)
{
    uint32_t window = ((uint32_t)vdc->vertical_sync & UINT32_C(0x1f)) +
                      ((uint32_t)vdc->vertical_sync >> 8) + UINT32_C(2);
    uint32_t end = window +
                   ((uint32_t)vdc->display_height & UINT32_C(0x1ff)) +
                   UINT32_C(2);
    if (end < frame_lines) {
        return end;
    }
    return window < frame_lines ? 0U : frame_lines;
}

static uint32_t frame_lines_of(const struct pcfx_video_raster *raster)
{
    return PCFX_FRAME_LINES - (uint32_t)(raster->mode & 1U);
}

/* Whether the raster's current line begins this controller's vertical
 * blank. */
static bool vdc_blanks_here(const struct pcfx_vdc *vdc,
                            const struct pcfx_video_raster *raster)
{
    return raster->line == vdc_blank_line(vdc, frame_lines_of(raster));
}

/* The raster line on which the display window opens, or the frame length
 * when it never does. */
static uint32_t vdc_display_line(const struct pcfx_vdc *vdc,
                                 uint32_t frame_lines)
{
    uint32_t line = ((uint32_t)vdc->vertical_sync & UINT32_C(0x1f)) +
                    ((uint32_t)vdc->vertical_sync >> 8) + UINT32_C(3);
    return line < frame_lines ? line : frame_lines;
}

static uint32_t master_clocks_per_video_clock(
    const struct pcfx_machine *machine)
{
    return machine->video_fast_dots ? 3U : 4U;
}

/* One channel's offset from the reference's fixed-point chroma terms, truncated
 * toward zero exactly as the reference's (int) cast truncates. */
static int32_t yuv_channel_offset(int32_t cu,
                                  int32_t cv,
                                  int32_t u,
                                  int32_t v)
{
    int32_t sum = cu * u + cv * v;
    return sum >= 0 ? sum / PCFX_YUV_SCALE : -((-sum) / PCFX_YUV_SCALE);
}

static uint8_t clamp_channel(int32_t value)
{
    if (value < 0) {
        return 0U;
    }
    if (value > 255) {
        return 255U;
    }
    return (uint8_t)value;
}

/* Reference-derived Y8U4V4 to 0x00RRGGBB: Y is the high byte, U the high nibble
 * and V the low nibble, each expanded to eight bits. Integer only, no floating
 * point, deterministic. Pinned beetle-pcfx FXVCE palette conversion
 * (king.cpp:346-355, 2045-2066, 2094-2104), reproduced by the fixed-point
 * coefficients above. */
static uint32_t pcfx_vce_entry_to_xrgb(uint16_t entry)
{
    int32_t y = (int32_t)((entry >> 8) & UINT16_C(0x00ff));
    int32_t u = (int32_t)(entry & UINT16_C(0x00f0)) - 128;
    int32_t v = (int32_t)((entry & UINT16_C(0x000f)) << 4) - 128;
    uint8_t r = clamp_channel(y + yuv_channel_offset(PCFX_YUV_R_U,
                                                     PCFX_YUV_R_V, u, v));
    uint8_t g = clamp_channel(y + yuv_channel_offset(PCFX_YUV_G_U,
                                                     PCFX_YUV_G_V, u, v));
    uint8_t b = clamp_channel(y + yuv_channel_offset(PCFX_YUV_B_U,
                                                     PCFX_YUV_B_V, u, v));
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

/* Reference-derived YUV888 to 0x00RRGGBB: Y, U and V are full bytes, U and V
 * are biased by 128, and each output channel uses the same fixed-point terms
 * and truncation as the palette converter above. Integer only, no floating
 * point, deterministic. Pinned beetle-pcfx 16M blit assembly and UVLUT
 * (king.cpp:1634-1644, 2045-2073, 2094-2104): the low halfword of each pair is
 * U in the high byte and V in the low byte. */
static uint32_t pcfx_yuv888_to_xrgb(uint32_t y_u8,
                                    uint32_t u_u8,
                                    uint32_t v_u8)
{
    int32_t y = (int32_t)(y_u8 & UINT32_C(0xff));
    int32_t u = (int32_t)(u_u8 & UINT32_C(0xff)) - 128;
    int32_t v = (int32_t)(v_u8 & UINT32_C(0xff)) - 128;
    uint8_t r = clamp_channel(y + yuv_channel_offset(PCFX_YUV_R_U,
                                                     PCFX_YUV_R_V, u, v));
    uint8_t g = clamp_channel(y + yuv_channel_offset(PCFX_YUV_G_U,
                                                     PCFX_YUV_G_V, u, v));
    uint8_t b = clamp_channel(y + yuv_channel_offset(PCFX_YUV_B_U,
                                                     PCFX_YUV_B_V, u, v));
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

bool pcfx_vce_any_layer(uint16_t control)
{
    return (control & PCFX_VCE_LAYER_BITS) != 0U;
}

uint16_t pcfx_vce_layer_bits(uint16_t control)
{
    return (uint16_t)(control & PCFX_VCE_LAYER_BITS);
}

bool pcfx_vce_fast_dot_clock(uint16_t control)
{
    return (control & PCFX_VCE_DOT_CLOCK_FAST) != 0U;
}

bool pcfx_vce_interlaced(uint16_t control)
{
    return (control & PCFX_VCE_INTERLACE) != 0U;
}

uint16_t pcfx_vce_frame_lines(uint16_t control)
{
    return (control & PCFX_VCE_262_LINES) != 0U ? UINT16_C(262)
                                                : UINT16_C(263);
}

uint16_t pcfx_vce_vdc_combine(uint16_t control)
{
    return (uint16_t)(control & PCFX_VCE_VDC_COMBINE);
}

static void release_held_write(struct pcfx_machine *machine, unsigned chip)
{
    struct pcfx_vdc *vdc = &machine->vdc[chip];
    if (vdc->write_held) {
        machine->video_memory[chip][vdc->held_address] = vdc->held_value;
        vdc->write_held = false;
    }
}

static void start_requested_copy(struct pcfx_machine *machine,
                                 unsigned chip,
                                 uint64_t clock)
{
    struct pcfx_vdc *vdc = &machine->vdc[chip];
    if (vdc->copy_requested && vdc->copy_gate) {
        vdc->copy_requested = false;
        vdc->copy_running = true;
        vdc->copy_step_clocks =
            PCFX_VDC_COPY_CLOCKS * master_clocks_per_video_clock(machine);
        vdc->copy_due = clock + vdc->copy_step_clocks;
    }
}

/* One halfword of the running copy, and its end. */
static void copy_halfword(struct pcfx_machine *machine, unsigned chip)
{
    struct pcfx_vdc *vdc = &machine->vdc[chip];
    uint16_t *memory = machine->video_memory[chip];
    memory[vdc->copy_destination] = memory[vdc->copy_source];
    vdc->copy_source = (uint16_t)(
        vdc->copy_source +
        ((vdc->transfer_control & PCFX_VDC_SOURCE_DOWN) != 0U ? -1 : 1));
    vdc->copy_destination = (uint16_t)(
        vdc->copy_destination +
        ((vdc->transfer_control & PCFX_VDC_DESTINATION_DOWN) != 0U ? -1 : 1));
    vdc->copy_length = (uint16_t)(vdc->copy_length - 1U);
    if (vdc->copy_length == UINT16_MAX) {
        vdc->copy_running = false;
        if ((vdc->transfer_control & PCFX_VDC_COPY_ENABLE) != 0U) {
            vdc->status |= PCFX_VDC_COPY_STATUS;
        }
        if (!vdc->table_running) {
            release_held_write(machine, chip);
        }
    }
}

/* The sprite table transfer ends and opens the copy gate. A copy it paused
 * goes on from here. */
static void end_table(struct pcfx_machine *machine,
                      unsigned chip,
                      uint64_t clock)
{
    struct pcfx_vdc *vdc = &machine->vdc[chip];
    vdc->table_running = false;
    if ((vdc->transfer_control & PCFX_VDC_TABLE_ENABLE) != 0U) {
        vdc->status |= PCFX_VDC_TABLE_STATUS;
    }
    if (vdc->copy_running) {
        vdc->copy_due = clock + vdc->copy_step_clocks;
    } else {
        release_held_write(machine, chip);
    }
    vdc->copy_gate = true;
    start_requested_copy(machine, chip, clock);
}

/* A sprite table transfer reads its whole block as it starts, and nothing
 * past the end of video memory. */
static void start_table(struct pcfx_machine *machine,
                        unsigned chip,
                        uint64_t clock)
{
    struct pcfx_vdc *vdc = &machine->vdc[chip];
    uint32_t source = vdc->table_source;
    uint32_t count = PCFX_VIDEO_HALFWORDS - source;
    if (count > PCFX_SPRITE_HALFWORDS) {
        count = PCFX_SPRITE_HALFWORDS;
    }
    memcpy(machine->sprite_table[chip], &machine->video_memory[chip][source],
           count * sizeof(uint16_t));
    vdc->table_requested = false;
    vdc->table_running = true;
    vdc->table_done = clock + PCFX_VDC_TABLE_CLOCKS *
                                  master_clocks_per_video_clock(machine);
}

/* Completes whatever transfer work is due by a clock. A copy does not move
 * while a sprite table transfer runs. */
static void finish_transfers(struct pcfx_machine *machine,
                             unsigned chip,
                             uint64_t clock)
{
    struct pcfx_vdc *vdc = &machine->vdc[chip];
    if (vdc->table_running && vdc->table_done <= clock) {
        end_table(machine, chip, vdc->table_done);
    }
    while (vdc->copy_running && !vdc->table_running &&
           vdc->copy_due <= clock) {
        vdc->copy_due += vdc->copy_step_clocks;
        copy_halfword(machine, chip);
    }
}

/* The first display line opens the copy gate when nothing is shown, and
 * otherwise closes it, ending both transfers with no status. */
static void start_display(struct pcfx_machine *machine,
                          unsigned chip,
                          uint64_t clock)
{
    struct pcfx_vdc *vdc = &machine->vdc[chip];
    vdc->copy_gate = (vdc->control & PCFX_VDC_DISPLAY_BITS) == 0U;
    if (vdc->copy_gate) {
        start_requested_copy(machine, chip, clock);
    } else {
        vdc->table_running = false;
        vdc->copy_running = false;
        release_held_write(machine, chip);
    }
}

/* The events a controller has at the start of the raster's current line. */
static void start_line(struct pcfx_machine *machine, unsigned chip)
{
    const struct pcfx_video_raster *raster = &machine->video_raster;
    struct pcfx_vdc *vdc = &machine->vdc[chip];
    if (raster->line == vdc_display_line(vdc, frame_lines_of(raster))) {
        start_display(machine, chip, raster->line_start);
    }
    if (!vdc_blanks_here(vdc, raster)) {
        return;
    }
    if ((vdc->control & PCFX_VDC_BLANK_ENABLE) != 0U) {
        vdc->status |= PCFX_VDC_BLANK_STATUS;
    }
    if (vdc->table_requested ||
        (vdc->transfer_control & PCFX_VDC_TABLE_REPEAT) != 0U) {
        start_table(machine, chip, raster->line_start);
    }
}

/* A data write while a transfer runs is held. A second one ends the running
 * transfers at once and no time is charged. */
static void write_video_memory(struct pcfx_machine *machine,
                               unsigned chip,
                               uint16_t value)
{
    static const uint16_t steps[4] = {1U, 32U, 64U, 128U};
    struct pcfx_vdc *vdc = &machine->vdc[chip];
    uint16_t address = vdc->write_address;
    vdc->write_address =
        (uint16_t)(address + steps[(vdc->control >> 11) & 3U]);
    if (!vdc->table_running && !vdc->copy_running) {
        machine->video_memory[chip][address] = value;
    } else if (!vdc->write_held) {
        vdc->write_held = true;
        vdc->held_address = address;
        vdc->held_value = value;
    } else {
        bool table = vdc->table_running;
        while (vdc->copy_running) {
            copy_halfword(machine, chip);
        }
        release_held_write(machine, chip);
        machine->video_memory[chip][address] = value;
        if (table) {
            end_table(machine, chip, machine->clock);
        }
    }
}

void pcfx_video_advance(struct pcfx_machine *machine, uint64_t clock)
{
    struct pcfx_video_raster *raster = &machine->video_raster;
    while (clock >= raster->line_start + PCFX_LINE_CLOCKS) {
        uint64_t next = raster->line_start + PCFX_LINE_CLOCKS;
        /* Work due by the line boundary comes before the line's events. */
        for (unsigned chip = 0U; chip < 2U; ++chip) {
            finish_transfers(machine, chip, next);
        }
        advance_video(raster, next);
        if (raster->line == 0U) {
            if (machine->video_observation.enabled) {
                pcfx_video_observe_frame(machine);
            }
            if (machine->video_frame.enabled) {
                pcfx_video_compose_frame(machine);
            }
        }
        for (unsigned chip = 0U; chip < 2U; ++chip) {
            start_line(machine, chip);
        }
        if (machine->king_raster_enabled &&
            raster->line == machine->king_raster_line) {
            machine->king_raster_pending = true;
        }
    }
    for (unsigned chip = 0U; chip < 2U; ++chip) {
        finish_transfers(machine, chip, clock);
    }
}

void pcfx_video_observe_vdc_control(struct pcfx_machine *machine,
                                    unsigned chip,
                                    uint16_t word)
{
    struct pcfx_video_observation *observation = &machine->video_observation;
    bool enabled = (word & PCFX_VDC_DISPLAY_BITS) != 0U;

    observation->write_pc = machine->pc;
    observation->vdc_enabled[chip] = enabled;
    if (enabled && !observation->enable_seen) {
        observation->enable_seen = true;
        observation->enable_attempt = observation->attempt;
        observation->enable_pc = machine->pc;
        observation->enable_layers |=
            chip == 0U ? PCFX_OBSERVE_VDC_A : PCFX_OBSERVE_VDC_B;
    }
}

void pcfx_video_observe_vce_mode(struct pcfx_machine *machine, uint32_t word)
{
    struct pcfx_video_observation *observation = &machine->video_observation;
    bool rainbow = (word & PCFX_VCE_RAINBOW_ENABLE) != 0U;
    uint32_t risen = 0U;

    for (unsigned n = 0U; n < 4U; ++n) {
        bool enabled = (word & (PCFX_VCE_BG0_ENABLE << n)) != 0U;
        if (enabled && !observation->bg_enabled[n]) {
            risen |= PCFX_OBSERVE_BG0 << n;
        }
        observation->bg_enabled[n] = enabled;
    }
    observation->vce_vdc_bg_enable =
        (word & PCFX_VCE_VDC_BG_ENABLE) != 0U;
    observation->vce_vdc_spr_enable =
        (word & PCFX_VCE_VDC_SPR_ENABLE) != 0U;
    if (rainbow != observation->rainbow_layer_enable) {
        observation->rainbow_counts_valid = false;
        observation->rainbow_layer_enable = rainbow;
        if (rainbow && observation->rainbow_transfer_enable) {
            risen |= PCFX_OBSERVE_RAINBOW;
        }
    }
    /* A BG-first boot must still report its first layer. */
    if (risen != 0U && !observation->enable_seen) {
        observation->enable_seen = true;
        observation->enable_attempt = observation->attempt;
        observation->enable_pc = machine->pc;
        observation->enable_layers |= risen;
    }
}

/* Counts the non-zero halfwords in one bounded KING window, and how many
 * differ from the first one seen. Bounds are the page's; no allocation. The
 * base is a halfword index into the page the retained page setting selects,
 * the same page the renderer draws from. It is always a main BG base; the BG0
 * sub bases gate the endless-scroll path but are never scanned here. */
static void scan_king_window(const struct pcfx_machine *machine,
                             uint32_t base,
                             uint32_t *nonzero,
                             uint32_t *distinct,
                             uint16_t *first,
                             bool *have_first)
{
    unsigned page =
        (machine->king_page_setting & UINT32_C(0x10)) != 0U ? 1U : 0U;
    uint32_t end = base + PCFX_OBSERVE_BG_WINDOW;
    if (end > PCFX_KING_PAGE_HALFWORDS || end < base) {
        end = PCFX_KING_PAGE_HALFWORDS;
    }
    for (uint32_t i = base; i < end; ++i) {
        uint16_t halfword = machine->king_memory[page][i];
        if (halfword == 0U) {
            continue;
        }
        ++*nonzero;
        if (!*have_first) {
            *first = halfword;
            *have_first = true;
        } else if (halfword != *first) {
            ++*distinct;
        }
    }
}

void pcfx_video_observe_frame(struct pcfx_machine *machine)
{
    struct pcfx_video_observation *observation = &machine->video_observation;
    uint32_t layers = 0U;

    for (unsigned chip = 0U; chip < 2U; ++chip) {
        uint32_t nonzero = 0U;
        uint32_t distinct = 0U;
        uint16_t first_nonzero = 0U;
        bool have_first = false;
        for (uint32_t i = 0U; i < PCFX_VIDEO_HALFWORDS; ++i) {
            uint16_t halfword = machine->video_memory[chip][i];
            if (halfword == 0U) {
                continue;
            }
            ++nonzero;
            if (!have_first) {
                first_nonzero = halfword;
                have_first = true;
            } else if (halfword != first_nonzero) {
                ++distinct;
            }
        }
        observation->vdc_nonzero[chip] = nonzero;
        observation->vdc_distinct[chip] = distinct;
        if (observation->vdc_enabled[chip] && nonzero >= 2U && distinct != 0U) {
            layers |= chip == 0U ? PCFX_OBSERVE_VDC_A : PCFX_OBSERVE_VDC_B;
        }
    }
    /* KING BG windows: derived evidence from the retained BAT/CG bases. */
    for (unsigned n = 0U; n < 4U; ++n) {
        uint32_t nonzero = 0U;
        uint32_t distinct = 0U;
        uint16_t first = 0U;
        bool have_first = false;
        if (observation->bg_enabled[n]) {
            /* A BG whose bases were never written displays from the reset
             * default of 0, so it is sampled once at that default and not
             * skipped. A register that was never written must not be scanned
             * at 0 as if it were its own window, so each seen flag gates only
             * the window it recorded. */
            bool bat_seen = observation->king_bg_bat_seen[n];
            bool cg_seen = observation->king_bg_cg_seen[n];
            if (!bat_seen && !cg_seen) {
                scan_king_window(machine, 0U, &nonzero, &distinct, &first,
                                 &have_first);
            } else {
                if (bat_seen) {
                    scan_king_window(machine, observation->king_bg_bat[n],
                                     &nonzero, &distinct, &first, &have_first);
                }
                if (cg_seen &&
                    (!bat_seen ||
                     observation->king_bg_cg[n] != observation->king_bg_bat[n])) {
                    scan_king_window(machine, observation->king_bg_cg[n],
                                     &nonzero, &distinct, &first, &have_first);
                }
            }
        }
        observation->bg_nonzero[n] = nonzero;
        observation->bg_distinct[n] = distinct;
        if (observation->bg_enabled[n] && nonzero >= 2U && distinct != 0U) {
            layers |= PCFX_OBSERVE_BG0 << n;
        }
    }
    /* The RAINBOW layer needs both the VCE layer enable and the KING transfer
     * enable; its counts cover both KING pages and are rescanned only when a
     * KING memory write or an enable change made them stale. */
    if (observation->rainbow_transfer_enable &&
        observation->rainbow_layer_enable) {
        if (!observation->rainbow_counts_valid ||
            observation->king_writes_since_sample != 0U) {
            uint32_t nonzero = 0U;
            uint32_t distinct = 0U;
            uint16_t first = 0U;
            bool have_first = false;
            for (unsigned page = 0U; page < PCFX_KING_PAGES; ++page) {
                for (uint32_t i = 0U; i < PCFX_KING_PAGE_HALFWORDS; ++i) {
                    uint16_t halfword = machine->king_memory[page][i];
                    if (halfword == 0U) {
                        continue;
                    }
                    ++nonzero;
                    if (!have_first) {
                        first = halfword;
                        have_first = true;
                    } else if (halfword != first) {
                        ++distinct;
                    }
                }
            }
            observation->rainbow_nonzero = nonzero;
            observation->rainbow_distinct = distinct;
            observation->rainbow_counts_valid = true;
        }
        if (observation->rainbow_nonzero >= 2U &&
            observation->rainbow_distinct != 0U) {
            layers |= PCFX_OBSERVE_RAINBOW;
        }
    }
    observation->king_writes_since_sample = 0U;
    if (!observation->nonuniform_seen && layers != 0U) {
        observation->nonuniform_seen = true;
        observation->nonuniform_attempt = observation->attempt;
        observation->nonuniform_pc = machine->pc;
        observation->nonuniform_layers = layers;
    }
}

/* Reference-derived KING BG0 fast path. The pinned beetle-pcfx draws a BG only
 * through DrawBG_Fast, and only when CanDrawBG_Fast accepts it
 * (king-bgfast.inc:9-131); these helpers reproduce that gate for BG0 and the
 * mode-2 BAT-tiled blit (king-bgfast-blit.inc:25-39, king.cpp:1597-1608,
 * 1671-1702, 1792-1802). An unconventional mode, size, base relationship or
 * microprogram therefore declines to the backdrop instead of being guessed at.
 * All of this reads retained state only: no port, no status, no host call, no
 * allocation and no floating point. */
static const uint32_t cg_per_mode[8] = {0U, 1U, 2U, 4U, 8U, 8U, 8U, 8U};

/* The scroll registers are eleven bits and are sign-extended as the
 * reference's sign_x_to_s32(11, ...) (math_ops.h:37). */
static uint32_t sign_extend_11(uint32_t value)
{
    uint32_t v = value & UINT32_C(0x7ff);
    return (v & UINT32_C(0x400)) != 0U ? v | UINT32_C(0xfffff800) : v;
}

/* CanDrawBG_Fast's microprogram scan for BG0: every non-NOP entry selecting
 * this BG must fetch either the matching BAT page or the next CG entry in the
 * canonical order, with the count and the BAT requirement mode 2 demands. */
static bool pcfx_bg0_microprogram_is_conventional(
    const struct pcfx_machine *machine)
{
    const struct pcfx_king_bg0 *bg = &machine->king_bg0;
    uint32_t mode = machine->king_background_mode & UINT32_C(0xf);
    uint32_t bat_offset = bg->bat_base * UINT32_C(1024);
    uint32_t cg_offset = bg->cg_base * UINT32_C(1024);
    uint32_t remap = 0U;
    bool bat_fetch = false;

    for (unsigned x = 0U; x < 16U; ++x) {
        uint32_t mpd = bg->microprogram[x];
        if (((mpd >> 6) & UINT32_C(3)) != 0U ||
            (mpd & UINT32_C(0x100)) != 0U) {
            continue; /* another BG's entry, or a NOP */
        }
        if ((mpd & UINT32_C(0x20)) != 0U) {
            return false; /* affine fetch: not the simple mapping */
        }
        if ((mpd & UINT32_C(0x10)) != 0U) {
            if (((bat_offset & UINT32_C(0x20000)) >> 14) != (x & 8U)) {
                return false;
            }
            bat_fetch = true;
            continue;
        }
        if (((cg_offset & UINT32_C(0x20000)) >> 14) != (x & 8U) ||
            (mpd & UINT32_C(0x8)) != (mode & UINT32_C(0x8)) ||
            (mpd & UINT32_C(0x7)) != remap) {
            return false;
        }
        ++remap;
    }
    if (remap != cg_per_mode[mode & UINT32_C(0x7)]) {
        return false;
    }
    /* Mode 2 with bit 3 reads a BAT; without one there is no tile to fetch. */
    return (mode & UINT32_C(0x8)) == 0U || bat_fetch;
}

/* The three reference gates plus every CanDrawBG_Fast condition for BG0. The
 * layer is drawn only when all of them hold; anything else is the backdrop,
 * never an approximation. This reproduces CanDrawBG_Fast for the two branches
 * this renderer decodes: mode 2 with BAT bit 3 and mode 5 without it. A mode-5
 * state with BAT bit 3 set still declines. */
bool pcfx_bg0_simple_eligible(const struct pcfx_machine *machine)
{
    const struct pcfx_video_frame *frame = &machine->video_frame;
    const struct pcfx_king_bg0 *bg = &machine->king_bg0;
    uint32_t mode = machine->king_background_mode & UINT32_C(0xf);
    bool mode2_bat = (mode & UINT32_C(0x7)) == UINT32_C(0x2) &&
                     (mode & UINT32_C(0x8)) != 0U;
    bool mode5_linear = mode == UINT32_C(0x5);
    uint32_t width = (bg->size >> 4) & UINT32_C(0xf);
    uint32_t height = bg->size & UINT32_C(0xf);

    /* VCE picture-mode bit 10 enables the layer; a 0xF VCE priority nibble
     * hides it; KING 0x15 bit 0 and a non-zero KING 0x12 BG0 nibble gate the
     * draw. */
    if ((frame->compositor_control & (uint16_t)PCFX_VCE_BG0_ENABLE) == 0U ||
        (frame->compositor_priority[1] & UINT16_C(0xf)) == UINT16_C(0xf) ||
        (bg->priority & UINT32_C(0x7)) == 0U ||
        (machine->king_program_control & UINT32_C(1)) == 0U) {
        return false;
    }
    /* Both decoded branches are conventional fast paths: mode 2 4bpp BAT and
     * mode 5 16M linear. A bare 1..5 mode range would mis-decode the others. */
    if (!mode2_bat && !mode5_linear) {
        return false;
    }
    /* Both BGSize nibbles stay in CanDrawBG_Fast's 3..10 range, so every shift
     * below is bounded. */
    if (width < 3U || width > 10U || height < 3U || height > 10U) {
        return false;
    }
    if ((bg->priority & UINT32_C(0x1000)) != 0U) {
        return false; /* affine master enable */
    }
    if ((bg->size & UINT32_C(0xff)) != (bg->size >> 8)) {
        return false; /* main and sub sizes must agree */
    }
    /* An endless scroll reads main and sub bases as one map. */
    if ((bg->scroll_mode & UINT32_C(1)) != 0U &&
        (bg->cg_base != bg->sub_cg_base ||
         ((mode & UINT32_C(0x8)) != 0U &&
          bg->bat_base != bg->sub_bat_base))) {
        return false;
    }
    return pcfx_bg0_microprogram_is_conventional(machine);
}

/* Draws mode-5 16M direct-colour BG0 from the retained main-page CG window on
 * the reference's non-BAT fast path: 240 source lines by 256 source columns,
 * each source pixel covering a 2x2 output block, exactly as the mode-2 draw.
 * The bitmap is linear: eight source pixels per group read eight halfwords at
 * cg_offset + group * 8 + row_base, packed as four Y-pair/U-V pairs. The pair
 * halfword's high byte is the even pixel's Y and its low byte the odd pixel's;
 * the next halfword is U in the high byte and V in the low byte, shared by the
 * pair. Y 0 is transparent. Reproduces DrawBG_Fast case 0x05 with
 * BGFAST_BATMODE 0 (king-bgfast.inc:134-195, king-bgfast-blit.inc:86-102) and
 * DRAWBG8x1_16M (king.cpp:1634-1644). Every guest-derived index is masked
 * before the access: the 17-bit base-plus-index form, 0x3ffff into KING
 * memory, the group mask, the row mask and the pair 0..3. No palette lookup, no
 * allocation, no host call and no floating point. */
static void pcfx_bg0_draw_16m_linear(struct pcfx_machine *machine)
{
    struct pcfx_video_frame *frame = &machine->video_frame;
    const struct pcfx_king_bg0 *bg = &machine->king_bg0;
    uint32_t xs = sign_extend_11(bg->x_scroll);
    uint32_t ys = sign_extend_11(bg->y_scroll);
    bool endless = (bg->scroll_mode & UINT32_C(1)) != 0U;
    uint32_t width_shift = (bg->size >> 4) & UINT32_C(0xf);
    uint32_t height_shift = bg->size & UINT32_C(0xf);
    uint32_t width_pixels = UINT32_C(1) << width_shift;
    uint32_t height_pixels = UINT32_C(1) << height_shift;
    uint32_t group_mask = endless ? (width_pixels >> 3) - 1U : UINT32_C(255);
    uint32_t row_mask = height_pixels - 1U;
    uint32_t cg_offset = bg->cg_base * UINT32_C(1024);
    unsigned page =
        (machine->king_page_setting & UINT32_C(0x10)) != 0U ? 1U : 0U;

    for (uint32_t sy = 0U; sy < 240U; ++sy) {
        uint32_t yoff = (ys + sy) & UINT32_C(0xffff);
        uint32_t bat_y =
            (yoff >> 3) & (endless ? (height_pixels >> 3) - 1U
                                   : UINT32_C(255));
        uint32_t row;
        uint32_t row_base;
        if (!endless && bat_y >= (height_pixels >> 3)) {
            continue; /* this source line lies past the bitmap */
        }
        row = yoff & row_mask;
        row_base = row * width_pixels;
        for (uint32_t sx = 0U; sx < 256U; ++sx) {
            uint32_t ax = xs + sx;
            uint32_t group;
            uint32_t cg_addr;
            uint32_t pair;
            uint32_t y;
            uint16_t y_pair;
            uint16_t uv;
            uint32_t pixel;
            if (!endless && ((ax >> 3) & group_mask) >= (width_pixels >> 3)) {
                continue; /* this source column lies past the bitmap */
            }
            group = (ax >> 3) & group_mask;
            cg_addr = (cg_offset & UINT32_C(0x20000)) +
                      ((cg_offset + group * UINT32_C(8) + row_base) &
                       UINT32_C(0x1ffff));
            pair = (ax & UINT32_C(7)) >> 1;
            y_pair = machine->king_memory[page]
                [(cg_addr + pair * UINT32_C(2)) & UINT32_C(0x3ffff)];
            uv = machine->king_memory[page]
                [(cg_addr + pair * UINT32_C(2) + 1U) & UINT32_C(0x3ffff)];
            y = (ax & UINT32_C(1)) != 0U ? (y_pair & UINT32_C(0xff))
                                         : (y_pair >> 8);
            if (y == 0U) {
                continue; /* Y 0 is transparent */
            }
            pixel = pcfx_yuv888_to_xrgb(y, uv >> 8, uv & UINT32_C(0xff));
            frame->pixels[(2U * sy) * PCFX_VIDEO_FRAME_MAX_WIDTH +
                          2U * sx] = pixel;
            frame->pixels[(2U * sy) * PCFX_VIDEO_FRAME_MAX_WIDTH +
                          2U * sx + 1U] = pixel;
            frame->pixels[(2U * sy + 1U) * PCFX_VIDEO_FRAME_MAX_WIDTH +
                          2U * sx] = pixel;
            frame->pixels[(2U * sy + 1U) * PCFX_VIDEO_FRAME_MAX_WIDTH +
                          2U * sx + 1U] = pixel;
        }
    }
}

/* Draws mode-2 4bpp BG0 from the retained main-page BAT/CG windows: 240 source
 * lines by 256 source columns, each source pixel covering a 2x2 output block
 * because the 512x480 seam is exactly twice the reference's 256x240 window.
 * Palette index 0 is transparent. Every guest-derived index is masked before
 * the access: the 17-bit base-plus-index form and 0x3ffff into KING memory, the
 * 12-bit tile, ysmall * 2 and the 0x1ff palette index. */
static void pcfx_bg0_draw(struct pcfx_machine *machine)
{
    struct pcfx_video_frame *frame = &machine->video_frame;
    const struct pcfx_king_bg0 *bg = &machine->king_bg0;
    uint32_t mode = machine->king_background_mode & UINT32_C(0x7);
    uint32_t xs = sign_extend_11(bg->x_scroll);
    uint32_t ys = sign_extend_11(bg->y_scroll);
    bool endless = (bg->scroll_mode & UINT32_C(1)) != 0U;
    uint32_t wshift = (bg->size >> 4) & UINT32_C(0xf);
    uint32_t hshift = bg->size & UINT32_C(0xf);
    uint32_t bwidth = (UINT32_C(1) << wshift) >> 3;
    uint32_t bheight = (UINT32_C(1) << hshift) >> 3;
    uint32_t wmask = endless ? bwidth - 1U : UINT32_C(255);
    uint32_t hmask = endless ? bheight - 1U : UINT32_C(255);
    uint32_t bat_offset = bg->bat_base * UINT32_C(1024);
    uint32_t cg_offset = bg->cg_base * UINT32_C(1024);
    unsigned page =
        (machine->king_page_setting & UINT32_C(0x10)) != 0U ? 1U : 0U;
    uint32_t palette_offset =
        ((uint32_t)frame->palette_offsets[1] << 1) & UINT32_C(0x1ff);

    /* Additive branch dispatch: the proven mode-2 body below is unchanged. */
    if (mode == UINT32_C(0x5)) {
        pcfx_bg0_draw_16m_linear(machine);
        return;
    }

    for (uint32_t sy = 0U; sy < 240U; ++sy) {
        uint32_t yoff = (ys + sy) & UINT32_C(0xffff);
        uint32_t ysmall = yoff & UINT32_C(7);
        uint32_t bat_y = (yoff >> 3) & hmask;
        uint32_t bat_row;
        if (!endless && bat_y >= bheight) {
            continue; /* this source line lies past the BAT */
        }
        bat_row = (bat_y << wshift) >> 3;
        for (uint32_t sx = 0U; sx < 256U; ++sx) {
            uint32_t ax = xs + sx;
            uint32_t bx = (ax >> 3) & wmask;
            uint32_t bat_addr;
            uint32_t bank;
            uint32_t tile;
            uint32_t cg_addr;
            uint32_t px;
            uint32_t index;
            uint16_t bat;
            uint16_t word;
            uint32_t pixel;
            if (!endless && bx >= bwidth) {
                continue; /* this source column lies past the BAT */
            }
            bat_addr = (bat_offset & UINT32_C(0x20000)) +
                       ((bat_offset + bx + bat_row) & UINT32_C(0x1ffff));
            bat = machine->king_memory[page][bat_addr & UINT32_C(0x3ffff)];
            bank = ((uint32_t)(bat >> 12)) << 4;
            tile = bat & UINT32_C(0xfff);
            cg_addr = (cg_offset & UINT32_C(0x20000)) +
                      ((cg_offset + tile * UINT32_C(16) +
                        ysmall * UINT32_C(2)) & UINT32_C(0x1ffff));
            px = ax & UINT32_C(7);
            word = machine->king_memory[page]
                [(cg_addr + (px >> 2)) & UINT32_C(0x3ffff)];
            index = (word >> ((3U - (px & 3U)) * 4U)) & UINT32_C(0xf);
            if (index == 0U) {
                continue; /* palette index 0 is transparent */
            }
            pixel = pcfx_vce_entry_to_xrgb(
                frame->palette[(palette_offset + bank + index) &
                               UINT32_C(0x1ff)]);
            frame->pixels[(2U * sy) * PCFX_VIDEO_FRAME_MAX_WIDTH +
                          2U * sx] = pixel;
            frame->pixels[(2U * sy) * PCFX_VIDEO_FRAME_MAX_WIDTH +
                          2U * sx + 1U] = pixel;
            frame->pixels[(2U * sy + 1U) * PCFX_VIDEO_FRAME_MAX_WIDTH +
                          2U * sx] = pixel;
            frame->pixels[(2U * sy + 1U) * PCFX_VIDEO_FRAME_MAX_WIDTH +
                          2U * sx + 1U] = pixel;
        }
    }
}

void pcfx_video_compose_frame(struct pcfx_machine *machine)
{
    struct pcfx_video_frame *frame = &machine->video_frame;
    uint32_t width = PCFX_VIDEO_FRAME_MAX_WIDTH;
    uint32_t height = PCFX_VIDEO_FRAME_MAX_HEIGHT;
    uint32_t count = width * height;
    /* With any layer enabled every uncovered pixel is converted palette entry
     * 0; with none it is 0x00000000. This reads retained state only: no port,
     * no status, no host call, no allocation. */
    uint32_t pixel = UINT32_C(0x00000000);
    if (pcfx_vce_any_layer(frame->compositor_control)) {
        pixel = pcfx_vce_entry_to_xrgb(frame->palette[0]);
    }
    for (uint32_t i = 0U; i < count; ++i) {
        frame->pixels[i] = pixel;
    }
    /* KING BG0 over the backdrop, when the retained state passes every gate.
     * The host mask suppresses it without changing any machine state. */
    if (!frame->bg0_masked && pcfx_bg0_simple_eligible(machine)) {
        pcfx_bg0_draw(machine);
    }
    frame->width = (uint16_t)width;
    frame->height = (uint16_t)height;
    /* Publish last: a consumer that sees valid/counter sees complete pixels. */
    frame->valid = true;
    ++frame->counter;
}

bool pcfx_machine_capture_frame(const struct pcfx_machine *machine,
                                uint32_t *pixels,
                                size_t capacity,
                                struct pcfx_video_frame_view *view)
{
    const struct pcfx_video_frame *frame;
    size_t width;
    size_t height;
    size_t count;

    if (machine == NULL || pixels == NULL || view == NULL) {
        return false;
    }
    frame = &machine->video_frame;
    if (!frame->enabled || !frame->valid) {
        return false;
    }
    width = frame->width;
    height = frame->height;
    if (width == 0U || height == 0U ||
        width > (size_t)PCFX_VIDEO_FRAME_MAX_WIDTH ||
        height > (size_t)PCFX_VIDEO_FRAME_MAX_HEIGHT) {
        return false;
    }
    /* Bounded by the fixed maxima, so the product cannot overflow. */
    count = width * height;
    if (count > capacity) {
        return false;
    }
    memcpy(pixels, frame->pixels, count * sizeof(*pixels));
    /* The view is written last, after every pixel, like the publish order. */
    view->width = width;
    view->height = height;
    view->pixel_count = count;
    view->counter = frame->counter;
    return true;
}

/* A pure comparison over exactly pixel_count XRGB8888 words: no byte-length
 * multiplication can overflow, and nothing outside the two buffers is read. */
bool pcfx_video_frame_stable(const uint32_t *previous,
                             const uint32_t *current,
                             size_t pixel_count)
{
    if (previous == NULL || current == NULL) {
        return false;
    }
    for (size_t i = 0U; i < pixel_count; ++i) {
        if (previous[i] != current[i]) {
            return false;
        }
    }
    return true;
}

/* A video controller data write at the low port. The port carries only the
 * access width, so a byte write sets the whole register to the byte. */
bool pcfx_video_write_vdc(struct pcfx_machine *machine,
                          unsigned chip,
                          uint32_t value)
{
    struct pcfx_vdc *vdc = &machine->vdc[chip];
    uint16_t word = (uint16_t)value;
    /* Lines and transfer work already passed keep the old setting. */
    pcfx_video_advance(machine, machine->clock);
    switch (machine->vdc_select[chip]) {
    case 0x00U:
        vdc->write_address = word;
        return true;
    case 0x02U:
        write_video_memory(machine, chip, word);
        return true;
    case 0x05U:
        if ((word & PCFX_VDC_REFUSED_ENABLES) != 0U) {
            return false;
        }
        vdc->control = word;
        if (machine->video_observation.enabled) {
            pcfx_video_observe_vdc_control(machine, chip, word);
        }
        return true;
    case 0x0cU:
        vdc->vertical_sync = word;
        return true;
    case 0x0dU:
        vdc->display_height = word;
        return true;
    case 0x0fU:
        vdc->transfer_control = word;
        return true;
    case 0x10U:
        vdc->copy_source = word;
        return true;
    case 0x11U:
        vdc->copy_destination = word;
        return true;
    case 0x12U: /* a new length restarts a running copy's timing */
        vdc->copy_length = word;
        if (vdc->copy_running) {
            vdc->copy_due = machine->clock + vdc->copy_step_clocks;
        } else {
            vdc->copy_requested = true;
            start_requested_copy(machine, chip, machine->clock);
        }
        return true;
    case 0x13U:
        vdc->table_source = word;
        vdc->table_requested = true;
        return true;
    case 0x06U: case 0x07U: case 0x08U: /* raster compare and scroll */
    case 0x09U: case 0x0aU: case 0x0bU: case 0x0eU: /* width and timing */
        ++machine->discarded_writes;
        return true;
    default: /* read address, undefined numbers */
        return false;
    }
}

bool pcfx_video_write_encoder(struct pcfx_machine *machine,
                              uint32_t value)
{
    unsigned select = machine->video_select;
    if (select == 0U) {
        pcfx_video_advance(machine, machine->clock);
        machine->video_frame.compositor_control = (uint16_t)value;
        machine->video_raster.mode = (uint8_t)(value & UINT32_C(0x3));
        /* A running transfer keeps the video clock it started with. */
        machine->video_fast_dots = (value & UINT32_C(0x8)) != 0U;
        if (machine->video_observation.enabled) {
            pcfx_video_observe_vce_mode(machine, value);
        }
        return true;
    }
    /* Retention never depends on the frame seam's enabled flag. */
    switch (select) {
    case 0x01U:
        machine->video_frame.palette_write_offset =
            (uint16_t)(value & UINT16_C(0x01ff));
        return true;
    case 0x02U: {
        /* Mask the index before the store and the increment alike. */
        uint16_t offset = (uint16_t)(
            machine->video_frame.palette_write_offset & UINT16_C(0x01ff));
        machine->video_frame.palette[offset] = (uint16_t)value;
        if (offset == 0U) {
            machine->video_frame.palette_entry_zero_written = true;
        }
        machine->video_frame.palette_write_offset =
            (uint16_t)((offset + 1U) & UINT16_C(0x01ff));
        return true;
    }
    case 0x04U: case 0x05U: case 0x06U:
        machine->video_frame.palette_offsets[select - 0x04U] =
            (uint16_t)value;
        return true;
    case 0x07U:
        machine->video_frame.palette_offsets[3] =
            (uint16_t)(value & PCFX_VCE_PALETTE_OFFSET3_MASK);
        return true;
    case 0x08U:
        machine->video_frame.compositor_priority[0] =
            (uint16_t)(value & PCFX_VCE_PRIORITY0_MASK);
        return true;
    case 0x09U:
        machine->video_frame.compositor_priority[1] =
            (uint16_t)(value & PCFX_VCE_PRIORITY1_MASK);
        return true;
    default:
        break;
    }
    if (select == 0x03U || select > 0x15U) {
        return false;
    }
    ++machine->discarded_writes;
    return true;
}

uint32_t pcfx_video_read_vdc_status(struct pcfx_machine *machine,
                                    unsigned chip)
{
    struct pcfx_vdc *vdc = &machine->vdc[chip];
    uint32_t status;
    pcfx_video_advance(machine, machine->clock);
    status = (uint32_t)vdc->status |
             (vdc->write_held ? PCFX_VDC_BUSY_STATUS : 0U);
    vdc->status = 0U;
    return status;
}

bool pcfx_video_interrupt(const struct pcfx_machine *machine, unsigned chip)
{
    return (machine->vdc[chip].status & PCFX_VDC_LATCHED_STATUS) != 0U;
}

uint64_t pcfx_video_next_raster_line(const struct pcfx_machine *machine)
{
    struct pcfx_video_raster raster = machine->video_raster;
    if (!machine->king_raster_enabled) {
        return UINT64_MAX;
    }
    for (uint32_t step = 0U; step < 2U * PCFX_FRAME_LINES; ++step) {
        advance_video(&raster, raster.line_start + PCFX_LINE_CLOCKS);
        if (raster.line == machine->king_raster_line) {
            return raster.line_start;
        }
    }
    return UINT64_MAX;
}

uint64_t pcfx_video_next_event(const struct pcfx_machine *machine,
                               unsigned chip)
{
    const struct pcfx_vdc *vdc = &machine->vdc[chip];
    struct pcfx_video_raster raster = machine->video_raster;
    bool copy =
        (vdc->transfer_control & PCFX_VDC_COPY_ENABLE) != 0U &&
        (vdc->copy_requested || vdc->copy_running);
    /* A copy can need a sprite table transfer to open the gate or to end. */
    bool table =
        copy || (vdc->transfer_control & PCFX_VDC_TABLE_ENABLE) != 0U;
    bool blank = (vdc->control & PCFX_VDC_BLANK_ENABLE) != 0U ||
                 (table && (vdc->table_requested ||
                            (vdc->transfer_control &
                             PCFX_VDC_TABLE_REPEAT) != 0U));
    bool display = copy && vdc->copy_requested &&
                   (vdc->control & PCFX_VDC_DISPLAY_BITS) == 0U;
    uint64_t next =
        table && vdc->table_running ? vdc->table_done : UINT64_MAX;
    if (copy && vdc->copy_running && !vdc->table_running) {
        next = vdc->copy_due +
               (uint64_t)vdc->copy_length * vdc->copy_step_clocks;
    }
    if (!blank && !display) {
        return next;
    }
    /* Each of these lines comes at most once per frame. */
    for (uint32_t step = 0U; step < 2U * PCFX_FRAME_LINES; ++step) {
        advance_video(&raster, raster.line_start + PCFX_LINE_CLOCKS);
        if (raster.line_start >= next) {
            break;
        }
        if ((blank && vdc_blanks_here(vdc, &raster)) ||
            (display && raster.line == vdc_display_line(
                                           vdc, frame_lines_of(&raster)))) {
            return raster.line_start;
        }
    }
    return next;
}
