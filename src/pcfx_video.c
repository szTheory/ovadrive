/* The raster, the two video display controllers and the video encoder
 * registers. Times are master clock ticks. */
#include "pcfx_video.h"

/* Video controller control bit 3 and status bit 5: vertical blank. */
#define PCFX_VDC_BLANK_ENABLE UINT16_C(0x0008)
#define PCFX_VDC_BLANK_STATUS UINT8_C(0x20)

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

/* Whether the raster's current line begins this controller's vertical
 * blank. */
static bool vdc_blanks_here(const struct pcfx_vdc *vdc,
                            const struct pcfx_video_raster *raster)
{
    uint32_t frame_lines =
        PCFX_FRAME_LINES - (uint32_t)(raster->mode & 1U);
    return raster->line == vdc_blank_line(vdc, frame_lines);
}

void pcfx_video_advance(struct pcfx_machine *machine, uint64_t clock)
{
    struct pcfx_video_raster *raster = &machine->video_raster;
    while (clock >= raster->line_start + PCFX_LINE_CLOCKS) {
        advance_video(raster, raster->line_start + PCFX_LINE_CLOCKS);
        for (unsigned chip = 0U; chip < 2U; ++chip) {
            struct pcfx_vdc *vdc = &machine->vdc[chip];
            if ((vdc->control & PCFX_VDC_BLANK_ENABLE) != 0U &&
                vdc_blanks_here(vdc, raster)) {
                vdc->status |= PCFX_VDC_BLANK_STATUS;
            }
        }
    }
}

/* A video controller data write can be discarded only when it merely keeps a
 * value for the display or a later transfer. VRAM reads, the transfer length
 * and sprite table source, unknown numbers, interrupt enables and repeat are
 * refused. */
static bool vdc_write_is_inert(unsigned select, uint32_t value)
{
    switch (select) {
    case 0x00U: /* VRAM write address */
    case 0x02U: /* VRAM data; every way to read it back stops */
    case 0x06U: case 0x07U: case 0x08U: /* raster compare and scroll */
    case 0x09U: case 0x0aU: case 0x0bU: case 0x0cU: case 0x0dU:
    case 0x0eU: /* memory width and display timing */
    case 0x10U: case 0x11U: /* DMA source and destination */
        return true;
    case 0x05U: /* control: only the vertical blank interrupt enable */
        return (value & UINT32_C(0x07)) == 0U;
    case 0x0fU: /* DMA control: interrupt enables and repeat */
        return (value & UINT32_C(0x13)) == 0U;
    default:
        return false;
    }
}

bool pcfx_video_write_vdc(struct pcfx_machine *machine,
                               unsigned chip,
                               uint32_t width,
                               uint32_t value)
{
    struct pcfx_vdc *vdc = &machine->vdc[chip];
    unsigned select = machine->vdc_select[chip];
    uint16_t *kept = select == 0x05U   ? &vdc->control
                     : select == 0x0cU ? &vdc->vertical_sync
                     : select == 0x0dU ? &vdc->display_height
                                       : NULL;
    if (!vdc_write_is_inert(select, value)) {
        return false;
    }
    if (kept != NULL) {
        /* Lines already passed keep the old setting. */
        pcfx_video_advance(machine, machine->clock);
        if (width == 1U) {
            value = (*kept & UINT32_C(0xff00)) | (value & UINT32_C(0xff));
        }
        *kept = (uint16_t)(select == 0x05U ? value & PCFX_VDC_BLANK_ENABLE
                                           : value & UINT32_C(0xffff));
    }
    return true;
}

bool pcfx_video_write_encoder(struct pcfx_machine *machine,
                              uint32_t value)
{
    unsigned select = machine->video_select;
    if (select == 0U) {
        pcfx_video_advance(machine, machine->clock);
        machine->video_raster.mode = (uint8_t)(value & UINT32_C(0x3));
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
    return (machine->vdc[chip].status & PCFX_VDC_BLANK_STATUS) != 0U;
}

uint64_t pcfx_video_next_event(const struct pcfx_machine *machine,
                               unsigned chip)
{
    const struct pcfx_vdc *vdc = &machine->vdc[chip];
    struct pcfx_video_raster raster = machine->video_raster;
    if ((vdc->control & PCFX_VDC_BLANK_ENABLE) == 0U) {
        return UINT64_MAX;
    }
    /* The blank line comes at most once per frame. */
    for (uint32_t step = 0U; step < 2U * PCFX_FRAME_LINES; ++step) {
        advance_video(&raster, raster.line_start + PCFX_LINE_CLOCKS);
        if (vdc_blanks_here(vdc, &raster)) {
            return raster.line_start;
        }
    }
    return UINT64_MAX;
}
