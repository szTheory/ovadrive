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
/* Every latched status bit: the interrupt line is up while one is set. */
#define PCFX_VDC_LATCHED_STATUS UINT8_C(0x38)
/* Video clocks one sprite table transfer takes. */
#define PCFX_VDC_TABLE_CLOCKS UINT32_C(1024)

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
                                  (machine->video_fast_dots ? 3U : 4U);
}

/* Completes whatever transfer work is due by a clock. */
static void finish_transfers(struct pcfx_machine *machine,
                             unsigned chip,
                             uint64_t clock)
{
    struct pcfx_vdc *vdc = &machine->vdc[chip];
    if (vdc->table_running && vdc->table_done <= clock) {
        vdc->table_running = false;
        if ((vdc->transfer_control & PCFX_VDC_TABLE_ENABLE) != 0U) {
            vdc->status |= PCFX_VDC_TABLE_STATUS;
        }
    }
}

/* The events a controller has at the start of the raster's current line. */
static void start_line(struct pcfx_machine *machine, unsigned chip)
{
    const struct pcfx_video_raster *raster = &machine->video_raster;
    struct pcfx_vdc *vdc = &machine->vdc[chip];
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
        for (unsigned chip = 0U; chip < 2U; ++chip) {
            start_line(machine, chip);
        }
    }
    for (unsigned chip = 0U; chip < 2U; ++chip) {
        finish_transfers(machine, chip, clock);
    }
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
    case 0x02U: { /* video memory data */
        static const uint16_t steps[4] = {1U, 32U, 64U, 128U};
        machine->video_memory[chip][vdc->write_address] = word;
        vdc->write_address = (uint16_t)(
            vdc->write_address + steps[(vdc->control >> 11) & 3U]);
        return true;
    }
    case 0x05U:
        if ((word & PCFX_VDC_REFUSED_ENABLES) != 0U) {
            return false;
        }
        vdc->control = word;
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
    case 0x13U:
        vdc->table_source = word;
        vdc->table_requested = true;
        return true;
    case 0x06U: case 0x07U: case 0x08U: /* raster compare and scroll */
    case 0x09U: case 0x0aU: case 0x0bU: case 0x0eU: /* width and timing */
    case 0x10U: case 0x11U: /* copy source and destination */
        return true;
    default: /* read address, copy length, undefined numbers */
        return false;
    }
}

bool pcfx_video_write_encoder(struct pcfx_machine *machine,
                              uint32_t value)
{
    unsigned select = machine->video_select;
    if (select == 0U) {
        pcfx_video_advance(machine, machine->clock);
        machine->video_raster.mode = (uint8_t)(value & UINT32_C(0x3));
        /* A running transfer keeps the video clock it started with. */
        machine->video_fast_dots = (value & UINT32_C(0x8)) != 0U;
        return true;
    }
    return select != 0x03U && select <= 0x15U;
}

uint32_t pcfx_video_read_vdc_status(struct pcfx_machine *machine,
                                    unsigned chip)
{
    struct pcfx_vdc *vdc = &machine->vdc[chip];
    uint32_t status;
    pcfx_video_advance(machine, machine->clock);
    status = vdc->status;
    vdc->status = 0U;
    return status;
}

bool pcfx_video_interrupt(const struct pcfx_machine *machine, unsigned chip)
{
    return (machine->vdc[chip].status & PCFX_VDC_LATCHED_STATUS) != 0U;
}

uint64_t pcfx_video_next_event(const struct pcfx_machine *machine,
                               unsigned chip)
{
    const struct pcfx_vdc *vdc = &machine->vdc[chip];
    struct pcfx_video_raster raster = machine->video_raster;
    bool table = (vdc->transfer_control & PCFX_VDC_TABLE_ENABLE) != 0U;
    bool blank = (vdc->control & PCFX_VDC_BLANK_ENABLE) != 0U ||
                 (table && (vdc->table_requested ||
                            (vdc->transfer_control &
                             PCFX_VDC_TABLE_REPEAT) != 0U));
    uint64_t next =
        table && vdc->table_running ? vdc->table_done : UINT64_MAX;
    if (!blank) {
        return next;
    }
    /* The blank line comes at most once per frame. */
    for (uint32_t step = 0U; step < 2U * PCFX_FRAME_LINES; ++step) {
        advance_video(&raster, raster.line_start + PCFX_LINE_CLOCKS);
        if (raster.line_start >= next) {
            break;
        }
        if (vdc_blanks_here(vdc, &raster)) {
            return raster.line_start;
        }
    }
    return next;
}
