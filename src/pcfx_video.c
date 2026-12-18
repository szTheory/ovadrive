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
 * differ from the first one seen. Bounds are the page's; no allocation. */
static void scan_king_window(const struct pcfx_machine *machine,
                             uint32_t base,
                             uint32_t *nonzero,
                             uint32_t *distinct,
                             uint16_t *first,
                             bool *have_first)
{
    uint32_t end = base + PCFX_OBSERVE_BG_WINDOW;
    if (end > PCFX_KING_PAGE_HALFWORDS || end < base) {
        end = PCFX_KING_PAGE_HALFWORDS;
    }
    for (uint32_t i = base; i < end; ++i) {
        uint16_t halfword = machine->king_memory[0][i];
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
